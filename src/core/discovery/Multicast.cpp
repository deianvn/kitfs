#include "Names.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <dns_sd.h>
#endif

namespace kitfs {

    using namespace discovery;

    namespace {
        // Portable RFC 6762 / RFC 6763 UDP multicast DNS-SD provider
        class MdnsDiscoveryProvider final : public DiscoveryProvider {
        public:
            std::string name() const override { return "mDNS"; }

            std::vector<DiscoveredServer> discover(
                const std::vector<Protocol>& protocols,
                std::chrono::milliseconds timeout,
                const std::atomic<bool>& cancelFlag
            ) override {
                return discoverStreaming(protocols, timeout, cancelFlag, {});
            }

            std::vector<DiscoveredServer> discoverStreaming(
                const std::vector<Protocol>& protocols,
                std::chrono::milliseconds timeout,
                const std::atomic<bool>& cancelFlag,
                const DiscoveredServerCallback& onFound
            ) override {
                std::vector<std::string> serviceTypes;
                for (Protocol p : protocols) {
                    const auto sv = dnsSdServiceTypeForProtocol(p);
                    if (!sv.empty()) {
                        serviceTypes.emplace_back(sv);
                    }
                }
                if (serviceTypes.empty()) return {};

                const auto query = buildDnsSdPtrQueryPacket(serviceTypes);
                if (query.empty()) return {};

#if defined(_WIN32)
                SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                if (sock == INVALID_SOCKET) return {};
#else
                int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
                if (sock < 0) return {};
#endif
                auto closeSock = [&]() {
#if defined(_WIN32)
                    ::closesocket(sock);
#else
                    ::close(sock);
#endif
                };

                int reuse = 1;
                ::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#if defined(SO_REUSEPORT) && !defined(_WIN32)
                ::setsockopt(sock, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse));
#endif

                unsigned char ttl = 255;
                ::setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof(ttl));

                sockaddr_in mcast {};
                mcast.sin_family = AF_INET;
                mcast.sin_port = htons(5353);
                ::inet_pton(AF_INET, "224.0.0.251", &mcast.sin_addr);

                const auto sendQuery = [&]() {
                    ::sendto(
                        sock,
                        reinterpret_cast<const char*>(query.data()),
                        static_cast<int>(query.size()),
                        0,
                        reinterpret_cast<const sockaddr*>(&mcast),
                        sizeof(mcast)
                    );
                };
                sendQuery();

                MdnsParsedRecords records;
                std::unordered_set<std::string> emittedUris;
                const auto start = std::chrono::steady_clock::now();
                const auto deadline = start + std::max(timeout, std::chrono::milliseconds(200));
                bool resent = false;
                std::array<std::uint8_t, 4096> rxBuf {};

                while (!cancelFlag.load(std::memory_order_acquire)) {
                    const auto now = std::chrono::steady_clock::now();
                    if (now >= deadline) break;

                    if (!resent && now - start >= std::chrono::milliseconds(400)) {
                        sendQuery();
                        resent = true;
                    }

                    const auto remainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - now
                    ).count();
                    const long waitMs = std::min<long>(remainingMs, 50);

                    fd_set readSet;
                    FD_ZERO(&readSet);
                    FD_SET(sock, &readSet);
                    timeval tv {};
                    tv.tv_sec = static_cast<long>(waitMs / 1000);
                    tv.tv_usec = static_cast<int>((waitMs % 1000) * 1000);

                    const int ready = ::select(static_cast<int>(sock) + 1, &readSet, nullptr, nullptr, &tv);
                    if (ready < 0) break;
                    if (ready == 0) continue;

                    sockaddr_in from {};
                    socklen_t fromLen = sizeof(from);
                    const auto n = ::recvfrom(
                        sock,
                        reinterpret_cast<char*>(rxBuf.data()),
                        static_cast<int>(rxBuf.size()),
                        0,
                        reinterpret_cast<sockaddr*>(&from),
                        &fromLen
                    );
                    if (n > 12) {
                        if (parseDnsSdResponsePacket(rxBuf.data(), static_cast<std::size_t>(n), records) && onFound) {
                            for (const auto& srv : assembleDiscoveredServers(records, "mDNS")) {
                                const std::string key = toLowerAscii(srv.rootUri());
                                if (!key.empty() && emittedUris.insert(key).second) {
                                    onFound(srv);
                                }
                            }
                        }
                    }
                }

                closeSock();
                auto finalServers = assembleDiscoveredServers(records, "mDNS");
                if (onFound) {
                    for (const auto& srv : finalServers) {
                        const std::string key = toLowerAscii(srv.rootUri());
                        if (!key.empty() && emittedUris.insert(key).second) {
                            onFound(srv);
                        }
                    }
                }
                return finalServers;
            }
        };

#if defined(__APPLE__)
        // Native macOS / iOS / tvOS Bonjour discovery via <dns_sd.h> (mDNSResponder daemon).
        class AppleDnsSdProvider final : public DiscoveryProvider {
        public:
            std::string name() const override { return "Bonjour"; }

            std::vector<DiscoveredServer> discover(
                const std::vector<Protocol>& protocols,
                std::chrono::milliseconds timeout,
                const std::atomic<bool>& cancelFlag
            ) override {
                return discoverStreaming(protocols, timeout, cancelFlag, {});
            }

            std::vector<DiscoveredServer> discoverStreaming(
                const std::vector<Protocol>& protocols,
                std::chrono::milliseconds timeout,
                const std::atomic<bool>& cancelFlag,
                const DiscoveredServerCallback& onFound
            ) override {
                struct BrowseHit {
                    Protocol protocol { Protocol::Unknown };
                    std::string serviceName;
                    std::string regtype;
                    std::string domain;
                    uint32_t interfaceIndex { 0 };
                    bool forceDefaultPort { false };
                };

                struct BrowseCtx {
                    Protocol protocol { Protocol::Unknown };
                    bool forceDefaultPort { false };
                    std::vector<BrowseHit>* hits { nullptr };
                    bool moreComing { false };
                };

                auto browseCb = [](
                    DNSServiceRef,
                    DNSServiceFlags flags,
                    uint32_t interfaceIndex,
                    DNSServiceErrorType errorCode,
                    const char* serviceName,
                    const char* regtype,
                    const char* replyDomain,
                    void* context
                ) {
                    if (errorCode != kDNSServiceErr_NoError || !context || !serviceName || !regtype || !replyDomain) {
                        return;
                    }
                    auto* ctx = static_cast<BrowseCtx*>(context);
                    ctx->moreComing = (flags & kDNSServiceFlagsMoreComing) != 0;
                    if ((flags & kDNSServiceFlagsAdd) == 0) {
                        return;
                    }
                    ctx->hits->push_back(BrowseHit {
                        ctx->protocol,
                        serviceName,
                        regtype,
                        replyDomain,
                        interfaceIndex,
                        ctx->forceDefaultPort
                    });
                };

                std::vector<BrowseHit> hits;
                std::vector<std::unique_ptr<BrowseCtx>> ctxs;
                std::vector<DNSServiceRef> refs;

                auto addBrowse = [&](Protocol p, const char* regType, bool forceDefPort = false) {
                    auto ctx = std::make_unique<BrowseCtx>();
                    ctx->protocol = p;
                    ctx->forceDefaultPort = forceDefPort;
                    ctx->hits = &hits;

                    DNSServiceRef ref = nullptr;
                    const DNSServiceErrorType err = DNSServiceBrowse(
                        &ref,
                        0,
                        kDNSServiceInterfaceIndexAny,
                        regType,
                        nullptr,
                        browseCb,
                        ctx.get()
                    );
                    if (err == kDNSServiceErr_NoError && ref) {
                        refs.push_back(ref);
                        ctxs.push_back(std::move(ctx));
                    }
                };

                for (Protocol p : protocols) {
                    switch (p) {
                        case Protocol::Smb:
                            addBrowse(Protocol::Smb, "_smb._tcp");
                            addBrowse(Protocol::Smb, "_adisk._tcp", true);
                            break;
                        case Protocol::WebDav:
                            addBrowse(Protocol::WebDav, "_webdav._tcp");
                            break;
                        case Protocol::WebDavs:
                            addBrowse(Protocol::WebDavs, "_webdavs._tcp");
                            break;
                        case Protocol::Ftp:
                            addBrowse(Protocol::Ftp, "_ftp._tcp");
                            break;
                        case Protocol::Ftps:
                            addBrowse(Protocol::Ftps, "_ftps._tcp");
                            break;
                        default:
                            break;
                    }
                }

                if (refs.empty()) {
                    MdnsDiscoveryProvider fallback;
                    return fallback.discoverStreaming(protocols, timeout, cancelFlag, onFound);
                }

                const auto browseBudget = std::clamp(
                    (timeout * 3) / 5,
                    std::chrono::milliseconds(400),
                    std::chrono::milliseconds(2200)
                );
                const auto start = std::chrono::steady_clock::now();
                const auto deadline = start + browseBudget;
                auto lastHitTime = start;

                while (!cancelFlag.load(std::memory_order_acquire)) {
                    const auto now = std::chrono::steady_clock::now();
                    if (now >= deadline) break;

                    bool anyMoreComing = false;
                    for (const auto& c : ctxs) {
                        if (c->moreComing) anyMoreComing = true;
                    }
                    if (!hits.empty() && !anyMoreComing &&
                        now - lastHitTime >= std::chrono::milliseconds(450)) {
                        break;
                    }

                    std::vector<pollfd> pfds;
                    pfds.reserve(refs.size());
                    for (DNSServiceRef r : refs) {
                        const int fd = DNSServiceRefSockFD(r);
                        if (fd >= 0) {
                            pfds.push_back(pollfd { fd, POLLIN, 0 });
                        }
                    }
                    if (pfds.empty()) break;

                    const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - now
                    ).count();
                    const int waitMs = static_cast<int>(std::min<long long>(remMs, 50));

                    const int ready = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), waitMs);
                    if (ready < 0) {
                        if (errno == EINTR) continue;
                        break;
                    }
                    if (ready == 0) continue;

                    const std::size_t beforeCount = hits.size();
                    for (std::size_t i = 0; i < pfds.size(); ++i) {
                        if ((pfds[i].revents & POLLIN) != 0) {
                            for (DNSServiceRef r : refs) {
                                if (DNSServiceRefSockFD(r) == pfds[i].fd) {
                                    DNSServiceProcessResult(r);
                                    break;
                                }
                            }
                        }
                    }
                    if (hits.size() != beforeCount) {
                        lastHitTime = std::chrono::steady_clock::now();
                    }
                }

                for (DNSServiceRef r : refs) {
                    DNSServiceRefDeallocate(r);
                }

                std::vector<DiscoveredServer> results;
                std::unordered_set<std::string> seenHits;

                for (const auto& hit : hits) {
                    if (cancelFlag.load(std::memory_order_acquire)) break;
                    const std::string hitKey = schemeForProtocol(hit.protocol) + "|" +
                        toLowerAscii(hit.serviceName);
                    if (!seenHits.insert(hitKey).second) continue;

                    struct ResolveState {
                        bool done { false };
                        std::string hostname;
                        std::uint16_t port { 0 };
                        std::string path { "/" };
                    } resState;

                    auto resolveCb = [](
                        DNSServiceRef,
                        DNSServiceFlags,
                        uint32_t,
                        DNSServiceErrorType errorCode,
                        const char*,
                        const char* hosttarget,
                        uint16_t portBe,
                        uint16_t txtLen,
                        const unsigned char* txtRecord,
                        void* context
                    ) {
                        auto* st = static_cast<ResolveState*>(context);
                        if (!st) return;
                        st->done = true;
                        if (errorCode != kDNSServiceErr_NoError || !hosttarget) return;
                        st->hostname = trimTrailingDot(hosttarget);
                        st->port = ntohs(portBe);

                        if (txtRecord && txtLen > 0) {
                            uint8_t valLen = 0;
                            const void* val = TXTRecordGetValuePtr(txtLen, txtRecord, "path", &valLen);
                            if (val && valLen > 0) {
                                st->path = normalizeServerPath(
                                    std::string_view(static_cast<const char*>(val), valLen)
                                );
                            }
                        }
                    };

                    DNSServiceRef resolveRef = nullptr;
                    if (DNSServiceResolve(
                            &resolveRef,
                            0,
                            hit.interfaceIndex,
                            hit.serviceName.c_str(),
                            hit.regtype.c_str(),
                            hit.domain.c_str(),
                            resolveCb,
                            &resState
                        ) == kDNSServiceErr_NoError && resolveRef) {
                        const auto resDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(800);
                        const int fd = DNSServiceRefSockFD(resolveRef);
                        while (!resState.done && !cancelFlag.load(std::memory_order_acquire)) {
                            const auto now = std::chrono::steady_clock::now();
                            if (now >= resDeadline || fd < 0) break;
                            pollfd pfd { fd, POLLIN, 0 };
                            if (::poll(&pfd, 1, 40) > 0 && (pfd.revents & POLLIN) != 0) {
                                DNSServiceProcessResult(resolveRef);
                            }
                        }
                        DNSServiceRefDeallocate(resolveRef);
                    }

                    if (resState.hostname.empty()) continue;

                    std::string resolvedIpv4;
                    struct AddrState {
                        bool done { false };
                        std::string ipv4;
                    } addrState;

                    auto addrCb = [](
                        DNSServiceRef,
                        DNSServiceFlags flags,
                        uint32_t,
                        DNSServiceErrorType errorCode,
                        const char*,
                        const struct sockaddr* address,
                        uint32_t,
                        void* context
                    ) {
                        auto* st = static_cast<AddrState*>(context);
                        if (!st) return;
                        if (errorCode == kDNSServiceErr_NoError &&
                            (flags & kDNSServiceFlagsAdd) != 0 &&
                            address && address->sa_family == AF_INET) {
                            char ipBuf[INET_ADDRSTRLEN] {};
                            const auto* sin = reinterpret_cast<const sockaddr_in*>(address);
                            if (::inet_ntop(AF_INET, &sin->sin_addr, ipBuf, sizeof(ipBuf))) {
                                st->ipv4 = ipBuf;
                                st->done = true;
                            }
                        }
                    };

                    DNSServiceRef addrRef = nullptr;
                    if (DNSServiceGetAddrInfo(
                            &addrRef,
                            0,
                            hit.interfaceIndex,
                            kDNSServiceProtocol_IPv4,
                            resState.hostname.c_str(),
                            addrCb,
                            &addrState
                        ) == kDNSServiceErr_NoError && addrRef) {
                        const auto addrDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
                        const int fd = DNSServiceRefSockFD(addrRef);
                        while (!addrState.done && !cancelFlag.load(std::memory_order_acquire)) {
                            const auto now = std::chrono::steady_clock::now();
                            if (now >= addrDeadline || fd < 0) break;
                            pollfd pfd { fd, POLLIN, 0 };
                            if (::poll(&pfd, 1, 35) > 0 && (pfd.revents & POLLIN) != 0) {
                                DNSServiceProcessResult(addrRef);
                            }
                        }
                        DNSServiceRefDeallocate(addrRef);
                    }
                    resolvedIpv4 = addrState.ipv4;

                    // Fallback to POSIX getaddrinfo if Bonjour addr lookup timed out
                    if (resolvedIpv4.empty() && !cancelFlag.load(std::memory_order_acquire)) {
                        addrinfo hints {};
                        hints.ai_family = AF_INET;
                        hints.ai_socktype = SOCK_STREAM;
                        addrinfo* res = nullptr;
                        if (::getaddrinfo(resState.hostname.c_str(), nullptr, &hints, &res) == 0 && res) {
                            char ipBuf[INET_ADDRSTRLEN] {};
                            const auto* sin = reinterpret_cast<const sockaddr_in*>(res->ai_addr);
                            if (::inet_ntop(AF_INET, &sin->sin_addr, ipBuf, sizeof(ipBuf))) {
                                resolvedIpv4 = ipBuf;
                            }
                            ::freeaddrinfo(res);
                        }
                    }

                    DiscoveredServer srv;
                    srv.name = unescapeDnsSdInstanceName(hit.serviceName);
                    srv.protocol = hit.protocol;
                    srv.hostname = resState.hostname;
                    srv.host = !resolvedIpv4.empty() ? resolvedIpv4 : resState.hostname;
                    srv.port = (hit.forceDefaultPort || resState.port == 0)
                        ? defaultPortForProtocol(hit.protocol)
                        : resState.port;
                    srv.path = normalizeServerPath(resState.path);
                    srv.source = "Bonjour";
                    srv.id = "disc_" + schemeForProtocol(srv.protocol) + "_" +
                        sanitizeId(srv.host) + "_" + std::to_string(srv.port);

                    if (onFound) onFound(srv);
                    results.push_back(std::move(srv));
                }

                return results;
            }
        };
#endif
    }

    std::shared_ptr<DiscoveryProvider> createMdnsDiscoveryProvider() {
        return std::make_shared<MdnsDiscoveryProvider>();
    }

    std::shared_ptr<DiscoveryProvider> createDefaultDiscoveryProvider() {
        std::vector<std::shared_ptr<DiscoveryProvider>> providers;
#if defined(__APPLE__)
        providers.push_back(std::make_shared<AppleDnsSdProvider>());
#else
        providers.push_back(std::make_shared<MdnsDiscoveryProvider>());
#endif
#if !defined(_WIN32)
        providers.push_back(createSubnetScanDiscoveryProvider());
#endif
        return combineProviders(std::move(providers));
    }

} // namespace kitfs
