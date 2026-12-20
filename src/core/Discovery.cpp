#include "kitfs/Discovery.hpp"

#if KITFS_HAS_CURL
#include <curl/curl.h>
#endif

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

    namespace {

        std::string toLowerAscii(std::string_view in) {
            std::string out(in);
            for (char& ch : out) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            return out;
        }

        std::string trimAscii(std::string_view in) {
            std::size_t a = 0;
            while (a < in.size() && std::isspace(static_cast<unsigned char>(in[a]))) ++a;
            std::size_t b = in.size();
            while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) --b;
            return std::string(in.substr(a, b - a));
        }

        std::string trimTrailingDot(std::string s) {
            while (!s.empty() && s.back() == '.') {
                s.pop_back();
            }
            return s;
        }

        std::string sanitizeId(std::string_view raw) {
            std::string out;
            out.reserve(raw.size());
            for (char ch : raw) {
                const unsigned char u = static_cast<unsigned char>(ch);
                if (std::isalnum(u)) {
                    out.push_back(static_cast<char>(std::tolower(u)));
                } else if (!out.empty() && out.back() != '_') {
                    out.push_back('_');
                }
            }
            while (!out.empty() && out.back() == '_') {
                out.pop_back();
            }
            return out.empty() ? "server" : out;
        }

        std::string schemeForProtocol(Protocol proto) {
            switch (proto) {
                case Protocol::Smb: return "smb";
                case Protocol::Smbs: return "smbs";
                case Protocol::WebDav: return "webdav";
                case Protocol::WebDavs: return "webdavs";
                case Protocol::Ftp: return "ftp";
                case Protocol::Ftps: return "ftps";
                case Protocol::Local: return "file";
                default: return "smb";
            }
        }

        std::uint16_t defaultPortForProtocol(Protocol proto) noexcept {
            switch (proto) {
                case Protocol::Smb:
                case Protocol::Smbs: return 445;
                case Protocol::WebDav: return 80;
                case Protocol::WebDavs: return 443;
                case Protocol::Ftp: return 21;
                case Protocol::Ftps: return 990;
                default: return 0;
            }
        }

        std::string normalizeServerPath(std::string_view raw) {
            if (raw.empty()) return "/";
            std::string p(raw);
            if (p.front() != '/') {
                p.insert(p.begin(), '/');
            }
            return Uri::normalizePath(p);
        }

        std::string unescapeDnsSdInstanceName(std::string_view raw) {
            std::string out;
            out.reserve(raw.size());
            for (std::size_t i = 0; i < raw.size(); ++i) {
                if (raw[i] == '\\' && i + 1 < raw.size()) {
                    if (i + 3 < raw.size() &&
                        std::isdigit(static_cast<unsigned char>(raw[i + 1])) &&
                        std::isdigit(static_cast<unsigned char>(raw[i + 2])) &&
                        std::isdigit(static_cast<unsigned char>(raw[i + 3]))) {
                        const int val = (raw[i + 1] - '0') * 100 +
                                        (raw[i + 2] - '0') * 10 +
                                        (raw[i + 3] - '0');
                        if (val > 0 && val <= 255) {
                            out.push_back(static_cast<char>(val));
                            i += 3;
                            continue;
                        }
                    }
                    out.push_back(raw[++i]);
                } else {
                    out.push_back(raw[i]);
                }
            }
            return out;
        }

        bool isGenericServerName(std::string_view name, std::string_view host) {
            if (name.empty() || name == host) return true;
            const std::string lower = toLowerAscii(name);
            return lower.rfind("smb server", 0) == 0 ||
                lower.rfind("ftp server", 0) == 0 ||
                lower.rfind("ftps server", 0) == 0 ||
                lower.rfind("webdav server", 0) == 0 ||
                lower.rfind("webdavs server", 0) == 0;
        }

        void encodeDnsName(std::vector<std::uint8_t>& packet, std::string_view fqdn) {
            std::size_t start = 0;
            while (start < fqdn.size()) {
                std::size_t dot = fqdn.find('.', start);
                if (dot == std::string_view::npos) dot = fqdn.size();
                const std::size_t len = dot - start;
                if (len > 0 && len <= 63) {
                    packet.push_back(static_cast<std::uint8_t>(len));
                    for (std::size_t i = start; i < dot; ++i) {
                        packet.push_back(static_cast<std::uint8_t>(fqdn[i]));
                    }
                }
                start = dot + 1;
            }
            packet.push_back(0);
        }

        std::uint16_t readBe16(const std::uint8_t* p) {
            return static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(p[0]) << 8) | static_cast<std::uint16_t>(p[1])
            );
        }

        bool decodeDnsName(
            const std::uint8_t* pkt,
            std::size_t pktSize,
            std::size_t& offset,
            std::string& outName
        ) {
            outName.clear();
            std::size_t pos = offset;
            bool jumped = false;
            std::size_t jumps = 0;

            while (pos < pktSize) {
                const std::uint8_t len = pkt[pos];
                if (len == 0) {
                    if (!jumped) offset = pos + 1;
                    return true;
                }
                if ((len & 0xC0u) == 0xC0u) {
                    if (pos + 1 >= pktSize) return false;
                    const std::size_t ptr =
                        ((static_cast<std::size_t>(len & 0x3Fu)) << 8) | pkt[pos + 1];
                    if (ptr >= pktSize || ++jumps > 16) return false;
                    if (!jumped) {
                        offset = pos + 2;
                        jumped = true;
                    }
                    pos = ptr;
                    continue;
                }
                if ((len & 0xC0u) != 0) {
                    return false;
                }
                ++pos;
                if (pos + len > pktSize) return false;
                if (!outName.empty()) outName.push_back('.');
                for (std::size_t i = 0; i < len; ++i) {
                    const char ch = static_cast<char>(pkt[pos + i]);
                    if (ch == '.') outName.push_back('\\');
                    outName.push_back(ch);
                }
                pos += len;
            }
            return false;
        }

        std::string extractFriendlyNameFromInstance(
            std::string_view fullInstance,
            std::string_view serviceType
        ) {
            std::string lowerFull = toLowerAscii(fullInstance);
            std::string lowerSvc = toLowerAscii(trimTrailingDot(std::string(serviceType)));
            if (!lowerSvc.empty()) {
                const std::string needle = "." + lowerSvc;
                const auto pos = lowerFull.find(needle);
                if (pos != std::string::npos && pos > 0) {
                    return unescapeDnsSdInstanceName(fullInstance.substr(0, pos));
                }
            }
            const auto dot = fullInstance.find('.');
            if (dot != std::string_view::npos && dot > 0) {
                return unescapeDnsSdInstanceName(fullInstance.substr(0, dot));
            }
            return unescapeDnsSdInstanceName(fullInstance);
        }

        std::string extractPathFromTxtPairs(
            const std::vector<std::pair<std::string, std::string>>& pairs
        ) {
            for (const auto& [k, v] : pairs) {
                if (toLowerAscii(k) == "path" && !v.empty()) {
                    return normalizeServerPath(v);
                }
            }
            return "/";
        }

        std::string ipv4ToString(std::uint32_t hostOrderIp) {
            return std::to_string((hostOrderIp >> 24) & 0xFFu) + "." +
                std::to_string((hostOrderIp >> 16) & 0xFFu) + "." +
                std::to_string((hostOrderIp >> 8) & 0xFFu) + "." +
                std::to_string(hostOrderIp & 0xFFu);
        }

        bool hasProtocol(const std::vector<Protocol>& protos, Protocol target) {
            return std::find(protos.begin(), protos.end(), target) != protos.end();
        }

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

#if !defined(_WIN32)
        // Sends a unicast RFC 1002 NetBIOS NBSTAT query (UDP 137) to retrieve a Windows/Samba/NAS computer name.
        std::optional<std::string> queryNetBiosName(const std::string& ipv4, int timeoutMs) {
            const int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
            if (sock < 0) return std::nullopt;

            sockaddr_in dst {};
            dst.sin_family = AF_INET;
            dst.sin_port = htons(137);
            if (::inet_pton(AF_INET, ipv4.c_str(), &dst.sin_addr) != 1) {
                ::close(sock);
                return std::nullopt;
            }

            const auto query = buildNetBiosNbstatQueryPacket(0x4B46);
            ::sendto(
                sock,
                query.data(),
                query.size(),
                0,
                reinterpret_cast<const sockaddr*>(&dst),
                sizeof(dst)
            );

            std::optional<std::string> foundName;
            pollfd pfd { sock, POLLIN, 0 };
            if (::poll(&pfd, 1, timeoutMs) > 0 && (pfd.revents & POLLIN) != 0) {
                std::array<std::uint8_t, 1024> buf {};
                sockaddr_in from {};
                socklen_t fromLen = sizeof(from);
                const ssize_t n = ::recvfrom(
                    sock,
                    buf.data(),
                    buf.size(),
                    0,
                    reinterpret_cast<sockaddr*>(&from),
                    &fromLen
                );
                if (n > 56) {
                    foundName = parseNetBiosNbstatResponse(buf.data(), static_cast<std::size_t>(n));
                }
            }
            ::close(sock);
            return foundName;
        }

        std::string resolveLanHostName(
            const std::string& ipv4,
            std::string& outHostname,
            bool tryNetBios
        ) {
            if (tryNetBios) {
                if (auto nb = queryNetBiosName(ipv4, 160); nb.has_value() && !nb->empty()) {
                    outHostname = *nb;
                    return *nb;
                }
            }
            sockaddr_in sin {};
            sin.sin_family = AF_INET;
            if (::inet_pton(AF_INET, ipv4.c_str(), &sin.sin_addr) == 1) {
                char hostBuf[NI_MAXHOST] {};
                if (::getnameinfo(
                        reinterpret_cast<const sockaddr*>(&sin),
                        sizeof(sin),
                        hostBuf,
                        sizeof(hostBuf),
                        nullptr,
                        0,
                        NI_NAMEREQD
                    ) == 0 && hostBuf[0] != '\0') {
                    std::string fqdn = trimTrailingDot(hostBuf);
                    if (fqdn != ipv4) {
                        outHostname = fqdn;
                        // Strip ".local" / ".lan" suffix for cleaner TV label
                        std::string friendly = fqdn;
                        const std::string lower = toLowerAscii(friendly);
                        if (lower.size() > 6 && lower.substr(lower.size() - 6) == ".local") {
                            friendly.resize(friendly.size() - 6);
                        } else if (lower.size() > 4 && lower.substr(lower.size() - 4) == ".lan") {
                            friendly.resize(friendly.size() - 4);
                        }
                        if (!friendly.empty()) return friendly;
                    }
                }
            }
            return {};
        }

        // Verifies plain HTTP WebDAV via RFC 4918 OPTIONS / probe (checks DAV: or PROPFIND header).
        bool probeHttpWebDav(const std::string& ipv4, std::uint16_t port, std::string& outPath) {
            for (const char* candidatePath : { "/", "/webdav/", "/dav/" }) {
                const int sock = ::socket(AF_INET, SOCK_STREAM, 0);
                if (sock < 0) return false;
#if defined(SO_NOSIGPIPE)
                int one = 1;
                ::setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
                ::fcntl(sock, F_SETFL, ::fcntl(sock, F_GETFL, 0) | O_NONBLOCK);

                sockaddr_in dst {};
                dst.sin_family = AF_INET;
                dst.sin_port = htons(port);
                ::inet_pton(AF_INET, ipv4.c_str(), &dst.sin_addr);

                int rc = ::connect(sock, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
                if (rc < 0 && errno == EINPROGRESS) {
                    pollfd pfd { sock, POLLOUT, 0 };
                    if (::poll(&pfd, 1, 220) <= 0) {
                        ::close(sock);
                        continue;
                    }
                    int soErr = 0;
                    socklen_t sl = sizeof(soErr);
                    if (::getsockopt(sock, SOL_SOCKET, SO_ERROR, &soErr, &sl) != 0 || soErr != 0) {
                        ::close(sock);
                        continue;
                    }
                } else if (rc < 0) {
                    ::close(sock);
                    continue;
                }

                const std::string req =
                    std::string("OPTIONS ") + candidatePath + " HTTP/1.1\r\n" +
                    "Host: " + ipv4 + ":" + std::to_string(port) + "\r\n" +
                    "User-Agent: KitFS\r\n" +
                    "Connection: close\r\n\r\n";
                ::send(sock, req.data(), req.size(), 0);

                std::string headers;
                char buf[1024];
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(260);
                while (headers.size() < 4096 && headers.find("\r\n\r\n") == std::string::npos) {
                    const auto now = std::chrono::steady_clock::now();
                    if (now >= deadline) break;
                    pollfd pfd { sock, POLLIN, 0 };
                    if (::poll(&pfd, 1, 60) <= 0) break;
                    const ssize_t n = ::recv(sock, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    headers.append(buf, static_cast<std::size_t>(n));
                }
                ::close(sock);

                if (httpResponseHasWebDavHeader(headers)) {
                    outPath = normalizeServerPath(candidatePath);
                    return true;
                }
            }
            return false;
        }

#if KITFS_HAS_CURL
        std::size_t curlHeaderAccumCb(char* buffer, std::size_t size, std::size_t nitems, void* userdata) {
            const std::size_t total = size * nitems;
            if (userdata && buffer && total > 0) {
                auto* out = static_cast<std::string*>(userdata);
                if (out->size() < 8192) {
                    out->append(buffer, total);
                }
            }
            return total;
        }

        std::size_t curlDiscardBodyCb(char*, std::size_t size, std::size_t nitems, void*) {
            return size * nitems;
        }

        bool probeHttpsWebDavs(const std::string& ipv4, std::uint16_t port, std::string& outPath) {
            CURL* curl = curl_easy_init();
            if (!curl) return false;

            bool matched = false;
            for (const char* candidatePath : { "/", "/webdav/", "/dav/" }) {
                std::string hdrs;
                const std::string url = "https://" + ipv4 + ":" + std::to_string(port) + candidatePath;
                curl_easy_reset(curl);
                curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
                curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "OPTIONS");
                curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
                curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 250L);
                curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 450L);
                curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
                curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
                curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curlHeaderAccumCb);
                curl_easy_setopt(curl, CURLOPT_HEADERDATA, &hdrs);
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlDiscardBodyCb);

                const CURLcode rc = curl_easy_perform(curl);
                if (rc == CURLE_OK && httpResponseHasWebDavHeader(hdrs)) {
                    outPath = normalizeServerPath(candidatePath);
                    matched = true;
                    break;
                }
            }
            curl_easy_cleanup(curl);
            return matched;
        }
#endif

        // Active parallel non-blocking local /24 subnet scanner for SMB (445), FTP (21), FTPS (990),
        // WebDAV (5005 + verified 80/8080), and WebDAVS (5006 + verified 443/8443).
        class SubnetScanDiscoveryProvider final : public DiscoveryProvider {
        public:
            std::string name() const override { return "LAN Scan"; }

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
                struct SubnetRange {
                    std::uint32_t firstIp { 0 };
                    std::uint32_t lastIp { 0 };
                    std::uint32_t selfIp { 0 };
                };

                std::vector<SubnetRange> subnets;
                std::unordered_set<std::uint32_t> seenPrefixes;

                ifaddrs* iflist = nullptr;
                if (::getifaddrs(&iflist) == 0 && iflist) {
                    auto collectPass = [&](bool allowPointToPoint) {
                        for (ifaddrs* ifa = iflist; ifa != nullptr; ifa = ifa->ifa_next) {
                            if (!ifa->ifa_addr || !ifa->ifa_netmask) continue;
                            if (ifa->ifa_addr->sa_family != AF_INET) continue;
                            const unsigned flags = ifa->ifa_flags;
                            if ((flags & IFF_UP) == 0 || (flags & IFF_RUNNING) == 0) continue;
                            if ((flags & IFF_LOOPBACK) != 0) continue;
                            if (!allowPointToPoint && (flags & IFF_POINTOPOINT) != 0) continue;

                            const auto* sin = reinterpret_cast<const sockaddr_in*>(ifa->ifa_addr);
                            const auto* maskSin = reinterpret_cast<const sockaddr_in*>(ifa->ifa_netmask);
                            const std::uint32_t ip = ntohl(sin->sin_addr.s_addr);
                            const std::uint32_t rawMask = ntohl(maskSin->sin_addr.s_addr);

                            // Skip loopback (127.x) and link-local (169.254.x)
                            if ((ip >> 24) == 127u || (ip >> 16) == 0xA9FEu) continue;
                            // Clamp scan window safely to local /24 (max 254 host IPs)
                            const std::uint32_t effMask = rawMask | 0xFFFFFF00u;
                            const std::uint32_t net = ip & effMask;
                            const std::uint32_t bcast = net | (~effMask);
                            if (bcast <= net + 1) continue;
                            if (!seenPrefixes.insert(net).second) continue;

                            subnets.push_back(SubnetRange { net + 1, bcast - 1, ip });
                        }
                    };
                    collectPass(false);
                    if (subnets.empty()) {
                        collectPass(true);
                    }
                    ::freeifaddrs(iflist);
                }

                if (subnets.empty()) return {};

                struct ProbeTarget {
                    std::uint32_t ip { 0 };
                    std::uint16_t port { 0 };
                    Protocol protocol { Protocol::Unknown };
                    bool needsWebDavVerify { false };
                };

                std::vector<ProbeTarget> queue;
                const bool wantSmb = hasProtocol(protocols, Protocol::Smb);
                const bool wantFtp = hasProtocol(protocols, Protocol::Ftp);
                const bool wantFtps = hasProtocol(protocols, Protocol::Ftps);
                const bool wantDav = hasProtocol(protocols, Protocol::WebDav);
                const bool wantDavs = hasProtocol(protocols, Protocol::WebDavs);

                // Phase 1: High-signal direct service ports (SMB 445, NAS WebDAV 5005/5006, FTP 21, FTPS 990)
                // Phase 2: Standard HTTP/HTTPS ports verified via RFC 4918 OPTIONS DAV: header
                for (const auto& sn : subnets) {
                    auto addPortWave = [&](std::uint16_t port, Protocol proto, bool verifyDav) {
                        for (std::uint32_t ip = sn.firstIp; ip <= sn.lastIp; ++ip) {
                            queue.push_back(ProbeTarget { ip, port, proto, verifyDav });
                        }
                    };
                    if (wantSmb) addPortWave(445, Protocol::Smb, false);
                    if (wantDavs) addPortWave(5006, Protocol::WebDavs, false);
                    if (wantDav) addPortWave(5005, Protocol::WebDav, false);
                    if (wantFtp) addPortWave(21, Protocol::Ftp, false);
                    if (wantFtps) addPortWave(990, Protocol::Ftps, false);
                    if (wantDav) {
                        addPortWave(80, Protocol::WebDav, true);
                        addPortWave(8080, Protocol::WebDav, true);
                    }
                    if (wantDavs) {
#if KITFS_HAS_CURL
                        addPortWave(443, Protocol::WebDavs, true);
                        addPortWave(8443, Protocol::WebDavs, true);
#endif
                    }
                }

                if (queue.empty()) return {};

                struct ActiveSocket {
                    int fd { -1 };
                    ProbeTarget target;
                    std::chrono::steady_clock::time_point deadline;
                };

                std::size_t maxConcurrent = 256;
                rlimit rl {};
                if (::getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur > 128 &&
                    rl.rlim_cur != RLIM_INFINITY) {
                    maxConcurrent = std::clamp<std::size_t>(
                        static_cast<std::size_t>(rl.rlim_cur / 4),
                        64,
                        256
                    );
                }
                constexpr auto kPerSocketTimeout = std::chrono::milliseconds(220);
                const auto overallDeadline = std::chrono::steady_clock::now() +
                    std::max(timeout, std::chrono::milliseconds(600));

                std::vector<ActiveSocket> active;
                active.reserve(maxConcurrent);
                std::size_t nextIdx = 0;

                std::unordered_map<std::uint32_t, std::pair<std::string, std::string>> hostNameCache;
                std::vector<DiscoveredServer> results;

                auto handleOpenPort = [&](const ProbeTarget& tgt) {
                    const std::string ipStr = ipv4ToString(tgt.ip);
                    std::string path = "/";

                    if (tgt.needsWebDavVerify) {
                        bool okDav = false;
                        if (tgt.protocol == Protocol::WebDav) {
                            okDav = probeHttpWebDav(ipStr, tgt.port, path);
                        }
#if KITFS_HAS_CURL
                        else if (tgt.protocol == Protocol::WebDavs) {
                            okDav = probeHttpsWebDavs(ipStr, tgt.port, path);
                        }
#endif
                        if (!okDav) return;
                    }

                    std::string friendlyName;
                    std::string resolvedHostname;
                    if (const auto it = hostNameCache.find(tgt.ip); it != hostNameCache.end()) {
                        friendlyName = it->second.first;
                        resolvedHostname = it->second.second;
                    } else {
                        friendlyName = resolveLanHostName(
                            ipStr,
                            resolvedHostname,
                            tgt.protocol == Protocol::Smb
                        );
                        hostNameCache[tgt.ip] = { friendlyName, resolvedHostname };
                    }

                    DiscoveredServer srv;
                    srv.protocol = tgt.protocol;
                    srv.host = ipStr;
                    srv.hostname = resolvedHostname;
                    srv.port = tgt.port;
                    srv.path = path;
                    srv.source = "LAN Scan";
                    if (!friendlyName.empty()) {
                        srv.name = friendlyName;
                    } else {
                        srv.name = std::string(protocolName(tgt.protocol)) + " Server (" + ipStr + ")";
                    }
                    srv.id = "disc_" + schemeForProtocol(srv.protocol) + "_" +
                        sanitizeId(srv.host) + "_" + std::to_string(srv.port);

                    if (onFound) onFound(srv);
                    results.push_back(std::move(srv));
                };

                while (!cancelFlag.load(std::memory_order_acquire) &&
                       (nextIdx < queue.size() || !active.empty())) {
                    const auto now = std::chrono::steady_clock::now();
                    if (now >= overallDeadline) break;

                    // Refill concurrent non-blocking socket window
                    while (active.size() < maxConcurrent &&
                           nextIdx < queue.size() &&
                           !cancelFlag.load(std::memory_order_acquire)) {
                        const ProbeTarget tgt = queue[nextIdx++];
                        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
                        if (fd < 0) break;

#if defined(SO_NOSIGPIPE)
                        int one = 1;
                        ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
                        const int fl = ::fcntl(fd, F_GETFL, 0);
                        if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);

                        sockaddr_in dst {};
                        dst.sin_family = AF_INET;
                        dst.sin_port = htons(tgt.port);
                        dst.sin_addr.s_addr = htonl(tgt.ip);

                        const int rc = ::connect(fd, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
                        if (rc == 0) {
                            ::close(fd);
                            handleOpenPort(tgt);
                        } else if (errno == EINPROGRESS) {
                            active.push_back(ActiveSocket { fd, tgt, now + kPerSocketTimeout });
                        } else {
                            ::close(fd);
                        }
                    }

                    if (active.empty()) continue;

                    std::vector<pollfd> pfds;
                    pfds.reserve(active.size());
                    for (const auto& s : active) {
                        pfds.push_back(pollfd { s.fd, POLLOUT, 0 });
                    }

                    const int pRc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 25);
                    const auto afterPoll = std::chrono::steady_clock::now();

                    std::vector<ActiveSocket> remaining;
                    remaining.reserve(active.size());
                    for (std::size_t i = 0; i < active.size(); ++i) {
                        const short rev = (pRc > 0) ? pfds[i].revents : 0;
                        if (rev != 0) {
                            int soErr = 0;
                            socklen_t sl = sizeof(soErr);
                            const bool connected = (rev & POLLOUT) != 0 &&
                                (rev & (POLLERR | POLLHUP | POLLNVAL)) == 0 &&
                                ::getsockopt(active[i].fd, SOL_SOCKET, SO_ERROR, &soErr, &sl) == 0 &&
                                soErr == 0;
                            ::close(active[i].fd);
                            if (connected) {
                                handleOpenPort(active[i].target);
                            }
                        } else if (afterPoll >= active[i].deadline) {
                            ::close(active[i].fd);
                        } else {
                            remaining.push_back(active[i]);
                        }
                    }
                    active = std::move(remaining);
                }

                for (const auto& s : active) {
                    if (s.fd >= 0) ::close(s.fd);
                }
                return results;
            }
        };
#endif

        // Runs multiple discovery strategies concurrently (e.g. Bonjour/mDNS + Active LAN Subnet Scan)
        // and streams discovered servers live as soon as any strategy finds them.
        class CompositeDiscoveryProvider final : public DiscoveryProvider {
        public:
            explicit CompositeDiscoveryProvider(std::vector<std::shared_ptr<DiscoveryProvider>> children)
                : providers_(std::move(children)) {}

            std::string name() const override { return "AutoLAN"; }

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
                std::mutex outMutex;
                std::vector<DiscoveredServer> combined;
                std::vector<std::thread> workers;
                workers.reserve(providers_.size());

                for (const auto& prov : providers_) {
                    if (!prov) continue;
                    workers.emplace_back([&, prov]() {
                        auto found = prov->discoverStreaming(
                            protocols,
                            timeout,
                            cancelFlag,
                            [&](DiscoveredServer srv) {
                                if (onFound) onFound(srv);
                            }
                        );
                        std::lock_guard<std::mutex> lock(outMutex);
                        for (auto& s : found) {
                            combined.push_back(std::move(s));
                        }
                    });
                }

                for (auto& t : workers) {
                    if (t.joinable()) t.join();
                }
                return combined;
            }

        private:
            std::vector<std::shared_ptr<DiscoveryProvider>> providers_;
        };

    } // namespace

    std::string DiscoveredServer::rootUri() const {
        const std::string connectHost = !host.empty() ? host : hostname;
        if (connectHost.empty()) return {};

        std::string out = schemeForProtocol(protocol) + "://" + connectHost;
        const std::uint16_t defPort = defaultPortForProtocol(protocol);
        if (port > 0 && port != defPort) {
            out += ":" + std::to_string(port);
        }
        out += normalizeServerPath(path);
        return out;
    }

    std::string DiscoveredServer::displayAddress() const {
        const std::string target = !host.empty() ? host : hostname;
        if (target.empty()) return {};
        std::string out = target;
        const std::uint16_t defPort = defaultPortForProtocol(protocol);
        if (port > 0 && port != defPort) {
            out += ":" + std::to_string(port);
        }
        if (!path.empty() && path != "/") {
            out += normalizeServerPath(path);
        }
        return out;
    }

    std::string_view dnsSdServiceTypeForProtocol(Protocol protocol) noexcept {
        switch (protocol) {
            case Protocol::Smb: return "_smb._tcp.local";
            case Protocol::WebDav: return "_webdav._tcp.local";
            case Protocol::WebDavs: return "_webdavs._tcp.local";
            case Protocol::Ftp: return "_ftp._tcp.local";
            case Protocol::Ftps: return "_ftps._tcp.local";
            default: return {};
        }
    }

    Protocol protocolForDnsSdServiceType(std::string_view serviceType) noexcept {
        std::string s = toLowerAscii(trimTrailingDot(std::string(serviceType)));
        if (s == "_smb._tcp.local" || s == "_smb._tcp" || s == "_adisk._tcp.local" || s == "_adisk._tcp") {
            return Protocol::Smb;
        }
        if (s == "_webdav._tcp.local" || s == "_webdav._tcp") return Protocol::WebDav;
        if (s == "_webdavs._tcp.local" || s == "_webdavs._tcp") return Protocol::WebDavs;
        if (s == "_ftp._tcp.local" || s == "_ftp._tcp") return Protocol::Ftp;
        if (s == "_ftps._tcp.local" || s == "_ftps._tcp") return Protocol::Ftps;
        return Protocol::Unknown;
    }

    std::vector<std::uint8_t> buildDnsSdPtrQueryPacket(
        const std::vector<std::string>& serviceTypes
    ) {
        if (serviceTypes.empty()) return {};
        std::vector<std::uint8_t> pkt;
        pkt.reserve(64 + serviceTypes.size() * 32);

        const std::uint16_t qdCount = static_cast<std::uint16_t>(serviceTypes.size());
        pkt.push_back(0); pkt.push_back(0);
        pkt.push_back(0); pkt.push_back(0);
        pkt.push_back(static_cast<std::uint8_t>((qdCount >> 8) & 0xFFu));
        pkt.push_back(static_cast<std::uint8_t>(qdCount & 0xFFu));
        for (int i = 0; i < 6; ++i) pkt.push_back(0);

        for (const auto& svc : serviceTypes) {
            encodeDnsName(pkt, svc);
            pkt.push_back(0x00); pkt.push_back(0x0C); // PTR
            pkt.push_back(0x80); pkt.push_back(0x01); // IN + QU
        }
        return pkt;
    }

    bool parseDnsSdResponsePacket(
        const std::uint8_t* data,
        std::size_t size,
        MdnsParsedRecords& accum
    ) {
        if (!data || size < 12) return false;

        const std::uint16_t qdCount = readBe16(data + 4);
        const std::uint16_t anCount = readBe16(data + 6);
        const std::uint16_t nsCount = readBe16(data + 8);
        const std::uint16_t arCount = readBe16(data + 10);

        std::size_t offset = 12;
        std::string tmpName;
        for (std::uint16_t i = 0; i < qdCount; ++i) {
            if (!decodeDnsName(data, size, offset, tmpName)) return false;
            if (offset + 4 > size) return false;
            offset += 4;
        }

        const std::uint32_t totalRRs = static_cast<std::uint32_t>(anCount) + nsCount + arCount;
        for (std::uint32_t i = 0; i < totalRRs; ++i) {
            std::string rrName;
            if (!decodeDnsName(data, size, offset, rrName)) return false;
            if (offset + 10 > size) return false;

            const std::uint16_t rrType = readBe16(data + offset + 0);
            const std::uint16_t rdLen = readBe16(data + offset + 8);
            offset += 10;
            if (offset + rdLen > size) return false;

            const std::size_t rdataStart = offset;
            const std::size_t rdataEnd = offset + rdLen;

            if (rrType == 12u) { // PTR
                std::size_t rpos = rdataStart;
                std::string target;
                if (decodeDnsName(data, size, rpos, target)) {
                    accum.ptrs.push_back({ trimTrailingDot(rrName), trimTrailingDot(target) });
                }
            } else if (rrType == 33u && rdLen >= 6) { // SRV
                const std::uint16_t port = readBe16(data + rdataStart + 4);
                std::size_t rpos = rdataStart + 6;
                std::string targetHost;
                if (decodeDnsName(data, size, rpos, targetHost)) {
                    accum.srvs.push_back({
                        trimTrailingDot(rrName),
                        port,
                        trimTrailingDot(targetHost)
                    });
                }
            } else if (rrType == 16u) { // TXT
                MdnsParsedRecords::TxtRecord txt;
                txt.instanceFullName = trimTrailingDot(rrName);
                std::size_t rpos = rdataStart;
                while (rpos < rdataEnd) {
                    const std::uint8_t slen = data[rpos++];
                    if (rpos + slen > rdataEnd) break;
                    if (slen > 0) {
                        std::string_view item(
                            reinterpret_cast<const char*>(data + rpos),
                            slen
                        );
                        const auto eq = item.find('=');
                        if (eq != std::string_view::npos) {
                            txt.pairs.emplace_back(
                                std::string(item.substr(0, eq)),
                                std::string(item.substr(eq + 1))
                            );
                        } else {
                            txt.pairs.emplace_back(std::string(item), std::string {});
                        }
                    }
                    rpos += slen;
                }
                accum.txts.push_back(std::move(txt));
            } else if (rrType == 1u && rdLen == 4) { // A
                const std::string ipv4 =
                    std::to_string(data[rdataStart + 0]) + "." +
                    std::to_string(data[rdataStart + 1]) + "." +
                    std::to_string(data[rdataStart + 2]) + "." +
                    std::to_string(data[rdataStart + 3]);
                accum.addresses.push_back({ trimTrailingDot(rrName), ipv4 });
            }

            offset = rdataEnd;
        }
        return true;
    }

    std::vector<DiscoveredServer> assembleDiscoveredServers(
        const MdnsParsedRecords& records,
        std::string_view sourceLabel
    ) {
        std::unordered_map<std::string, std::string> hostToIp;
        for (const auto& a : records.addresses) {
            hostToIp[toLowerAscii(a.hostname)] = a.ipv4;
        }

        std::unordered_map<std::string, MdnsParsedRecords::SrvRecord> instanceToSrv;
        for (const auto& s : records.srvs) {
            instanceToSrv[toLowerAscii(s.instanceFullName)] = s;
        }

        std::unordered_map<std::string, std::string> instanceToPath;
        for (const auto& t : records.txts) {
            const std::string p = extractPathFromTxtPairs(t.pairs);
            if (!p.empty()) {
                instanceToPath[toLowerAscii(t.instanceFullName)] = p;
            }
        }

        std::vector<DiscoveredServer> out;
        for (const auto& ptr : records.ptrs) {
            const Protocol proto = protocolForDnsSdServiceType(ptr.serviceType);
            if (proto == Protocol::Unknown) continue;

            const std::string instKey = toLowerAscii(ptr.instanceFullName);
            const auto srvIt = instanceToSrv.find(instKey);
            if (srvIt == instanceToSrv.end()) continue;

            DiscoveredServer srv;
            srv.protocol = proto;
            srv.name = extractFriendlyNameFromInstance(ptr.instanceFullName, ptr.serviceType);
            srv.hostname = srvIt->second.targetHost;
            if (const auto ipIt = hostToIp.find(toLowerAscii(srv.hostname)); ipIt != hostToIp.end()) {
                srv.host = ipIt->second;
            } else {
                srv.host = srv.hostname;
            }
            srv.port = srvIt->second.port > 0 ? srvIt->second.port : defaultPortForProtocol(proto);
            if (const auto pIt = instanceToPath.find(instKey); pIt != instanceToPath.end()) {
                srv.path = pIt->second;
            } else {
                srv.path = "/";
            }
            srv.source = std::string(sourceLabel);
            srv.id = "disc_" + schemeForProtocol(srv.protocol) + "_" +
                sanitizeId(srv.host) + "_" + std::to_string(srv.port);
            out.push_back(std::move(srv));
        }

        for (const auto& s : records.srvs) {
            const std::string lowerInst = toLowerAscii(s.instanceFullName);
            Protocol proto = Protocol::Unknown;
            std::string matchedSvc;
            for (Protocol candidate : { Protocol::Smb, Protocol::WebDavs, Protocol::WebDav, Protocol::Ftp, Protocol::Ftps }) {
                const std::string svc(dnsSdServiceTypeForProtocol(candidate));
                if (lowerInst.find("." + svc) != std::string::npos) {
                    proto = candidate;
                    matchedSvc = svc;
                    break;
                }
            }
            if (proto == Protocol::Unknown) continue;

            DiscoveredServer srv;
            srv.protocol = proto;
            srv.name = extractFriendlyNameFromInstance(s.instanceFullName, matchedSvc);
            srv.hostname = s.targetHost;
            if (const auto ipIt = hostToIp.find(toLowerAscii(srv.hostname)); ipIt != hostToIp.end()) {
                srv.host = ipIt->second;
            } else {
                srv.host = srv.hostname;
            }
            srv.port = s.port > 0 ? s.port : defaultPortForProtocol(proto);
            if (const auto pIt = instanceToPath.find(lowerInst); pIt != instanceToPath.end()) {
                srv.path = pIt->second;
            } else {
                srv.path = "/";
            }
            srv.source = std::string(sourceLabel);
            srv.id = "disc_" + schemeForProtocol(srv.protocol) + "_" +
                sanitizeId(srv.host) + "_" + std::to_string(srv.port);
            out.push_back(std::move(srv));
        }

        return out;
    }

    std::vector<std::uint8_t> buildNetBiosNbstatQueryPacket(std::uint16_t txId) {
        // RFC 1002 Node Status Request (NBSTAT = 0x0021, IN = 0x0001) for wildcard name "*"
        std::vector<std::uint8_t> pkt(50, 0);
        pkt[0] = static_cast<std::uint8_t>((txId >> 8) & 0xFFu);
        pkt[1] = static_cast<std::uint8_t>(txId & 0xFFu);
        pkt[4] = 0x00; pkt[5] = 0x01; // QDCOUNT = 1
        pkt[12] = 0x20;               // Encoded NetBIOS name length = 32
        pkt[13] = 'C'; pkt[14] = 'K'; // '*' (0x2A -> 'C','K')
        for (std::size_t i = 15; i < 45; ++i) {
            pkt[i] = 'A';             // 15 trailing 0x00 bytes -> 'A','A'
        }
        pkt[45] = 0x00;               // Name terminator
        pkt[46] = 0x00; pkt[47] = 0x21; // QTYPE = NBSTAT (33)
        pkt[48] = 0x00; pkt[49] = 0x01; // QCLASS = IN (1)
        return pkt;
    }

    std::optional<std::string> parseNetBiosNbstatResponse(
        const std::uint8_t* data,
        std::size_t size
    ) {
        if (!data || size < 57) return std::nullopt;
        // Must be a response (QR bit set) with ANCOUNT >= 1
        if ((data[2] & 0x80u) == 0) return std::nullopt;
        if (readBe16(data + 6) == 0) return std::nullopt;

        // Skip DNS header (12 bytes) + answer name
        std::size_t pos = 12;
        while (pos < size) {
            const std::uint8_t len = data[pos];
            if (len == 0) {
                ++pos;
                break;
            }
            if ((len & 0xC0u) == 0xC0u) {
                pos += 2;
                break;
            }
            pos += 1u + len;
        }
        // Skip TYPE(2), CLASS(2), TTL(4), RDLENGTH(2)
        if (pos + 11 > size) return std::nullopt;
        pos += 10;

        const std::uint8_t numNames = data[pos++];
        if (numNames == 0 || pos + static_cast<std::size_t>(numNames) * 18u > size) {
            return std::nullopt;
        }

        std::string workstationName;
        std::string fileServerName;
        for (std::uint8_t i = 0; i < numNames; ++i) {
            const std::uint8_t* rec = data + pos + static_cast<std::size_t>(i) * 18u;
            const std::uint8_t suffix = rec[15];
            const std::uint16_t flags = readBe16(rec + 16);
            const bool isGroup = (flags & 0x8000u) != 0;
            if (isGroup) continue;

            std::string candidate = trimAscii(std::string_view(reinterpret_cast<const char*>(rec), 15));
            bool validPrintable = !candidate.empty();
            for (unsigned char ch : candidate) {
                if (ch < 32 || ch > 126) {
                    validPrintable = false;
                    break;
                }
            }
            if (!validPrintable) continue;

            if (suffix == 0x20u && fileServerName.empty()) {
                fileServerName = candidate;
            } else if (suffix == 0x00u && workstationName.empty()) {
                workstationName = candidate;
            }
        }

        if (!fileServerName.empty()) return fileServerName;
        if (!workstationName.empty()) return workstationName;
        return std::nullopt;
    }

    bool httpResponseHasWebDavHeader(std::string_view rawHeaders) noexcept {
        if (rawHeaders.empty()) return false;
        const std::string lower = toLowerAscii(rawHeaders);
        // RFC 4918 WebDAV servers advertise "DAV: 1,2" (or "DAV: 1") or PROPFIND in Allow/Public
        std::size_t lineStart = 0;
        while (lineStart < lower.size()) {
            std::size_t lineEnd = lower.find('\n', lineStart);
            if (lineEnd == std::string::npos) lineEnd = lower.size();
            std::string_view line(lower.data() + lineStart, lineEnd - lineStart);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);

            if (line.rfind("dav:", 0) == 0) {
                return true;
            }
            if ((line.rfind("allow:", 0) == 0 || line.rfind("public:", 0) == 0) &&
                line.find("propfind") != std::string_view::npos) {
                return true;
            }
            lineStart = lineEnd + 1;
        }
        return false;
    }

    std::shared_ptr<DiscoveryProvider> createMdnsDiscoveryProvider() {
        return std::make_shared<MdnsDiscoveryProvider>();
    }

    std::shared_ptr<DiscoveryProvider> createSubnetScanDiscoveryProvider() {
#if !defined(_WIN32)
        return std::make_shared<SubnetScanDiscoveryProvider>();
#else
        return std::make_shared<MdnsDiscoveryProvider>();
#endif
    }

    std::shared_ptr<DiscoveryProvider> createDefaultDiscoveryProvider() {
        std::vector<std::shared_ptr<DiscoveryProvider>> providers;
#if defined(__APPLE__)
        providers.push_back(std::make_shared<AppleDnsSdProvider>());
#else
        providers.push_back(std::make_shared<MdnsDiscoveryProvider>());
#endif
#if !defined(_WIN32)
        providers.push_back(std::make_shared<SubnetScanDiscoveryProvider>());
#endif
        return std::make_shared<CompositeDiscoveryProvider>(std::move(providers));
    }

    ServerDiscovery::ServerDiscovery()
        : provider_(createDefaultDiscoveryProvider()) {}

    ServerDiscovery::~ServerDiscovery() {
        stop();
    }

    void ServerDiscovery::setProvider(std::shared_ptr<DiscoveryProvider> provider) {
        std::lock_guard<std::mutex> lock(mutex_);
        provider_ = provider ? std::move(provider) : createDefaultDiscoveryProvider();
    }

    std::shared_ptr<DiscoveryProvider> ServerDiscovery::provider() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return provider_;
    }

    void ServerDiscovery::setProtocols(std::vector<Protocol> protocols) {
        std::lock_guard<std::mutex> lock(mutex_);
        protocols_ = std::move(protocols);
    }

    std::vector<Protocol> ServerDiscovery::protocols() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return protocols_;
    }

    std::vector<DiscoveredServer> ServerDiscovery::deduplicateAndSort(std::vector<DiscoveredServer> raw) {
        std::unordered_map<std::string, DiscoveredServer> byKey;
        for (auto& s : raw) {
            if (s.host.empty() && s.hostname.empty()) continue;
            const std::string uriKey = toLowerAscii(s.rootUri());
            if (uriKey.empty()) continue;
            auto it = byKey.find(uriKey);
            if (it == byKey.end()) {
                byKey.emplace(uriKey, std::move(s));
            } else {
                // Prefer friendly Bonjour/mDNS/NetBIOS names over generic "SMB Server (ip)" labels
                const bool curGeneric = isGenericServerName(it->second.name, it->second.host);
                const bool newGeneric = isGenericServerName(s.name, s.host);
                if (curGeneric && !newGeneric) {
                    it->second.name = s.name;
                    it->second.source = s.source;
                }
                if (it->second.hostname.empty() && !s.hostname.empty()) {
                    it->second.hostname = s.hostname;
                }
            }
        }

        std::vector<DiscoveredServer> out;
        out.reserve(byKey.size());
        for (auto& [_, s] : byKey) {
            if (s.name.empty()) {
                s.name = !s.hostname.empty() ? s.hostname : s.host;
            }
            out.push_back(std::move(s));
        }

        auto protoRank = [](Protocol p) -> int {
            switch (p) {
                case Protocol::Smb: return 0;
                case Protocol::Smbs: return 1;
                case Protocol::WebDavs: return 2;
                case Protocol::WebDav: return 3;
                case Protocol::Ftp: return 4;
                case Protocol::Ftps: return 5;
                default: return 6;
            }
        };

        std::sort(out.begin(), out.end(), [&](const DiscoveredServer& a, const DiscoveredServer& b) {
            const int ra = protoRank(a.protocol);
            const int rb = protoRank(b.protocol);
            if (ra != rb) return ra < rb;
            const std::string la = toLowerAscii(a.name);
            const std::string lb = toLowerAscii(b.name);
            if (la != lb) return la < lb;
            return a.rootUri() < b.rootUri();
        });
        return out;
    }

    void ServerDiscovery::mergeDiscoveredLive(DiscoveredServer server) {
        if (cancelRequested_.load(std::memory_order_acquire)) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            servers_.push_back(std::move(server));
            servers_ = deduplicateAndSort(std::move(servers_));
        }
        revision_.fetch_add(1, std::memory_order_acq_rel);
    }

    bool ServerDiscovery::startScanAsync(std::chrono::milliseconds timeout) {
        if (scanning_.exchange(true, std::memory_order_acq_rel)) {
            return false;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        cancelRequested_.store(false, std::memory_order_release);
        revision_.fetch_add(1, std::memory_order_acq_rel);

        std::shared_ptr<DiscoveryProvider> prov;
        std::vector<Protocol> protos;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            prov = provider_;
            protos = protocols_;
        }

        worker_ = std::thread([this, prov = std::move(prov), protos = std::move(protos), timeout]() {
            std::vector<DiscoveredServer> found;
            if (prov && !cancelRequested_.load(std::memory_order_acquire)) {
                found = prov->discoverStreaming(
                    protos,
                    timeout,
                    cancelRequested_,
                    [this](DiscoveredServer srv) {
                        mergeDiscoveredLive(std::move(srv));
                    }
                );
            }
            if (!cancelRequested_.load(std::memory_order_acquire)) {
                auto clean = deduplicateAndSort(std::move(found));
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    servers_ = std::move(clean);
                }
                completedOnce_.store(true, std::memory_order_release);
            }
            scanning_.store(false, std::memory_order_release);
            revision_.fetch_add(1, std::memory_order_acq_rel);
        });
        return true;
    }

    std::vector<DiscoveredServer> ServerDiscovery::scanSync(std::chrono::milliseconds timeout) {
        stop();
        cancelRequested_.store(false, std::memory_order_release);
        scanning_.store(true, std::memory_order_release);

        std::shared_ptr<DiscoveryProvider> prov;
        std::vector<Protocol> protos;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            prov = provider_;
            protos = protocols_;
        }

        std::vector<DiscoveredServer> found;
        if (prov) {
            found = prov->discoverStreaming(
                protos,
                timeout,
                cancelRequested_,
                [this](DiscoveredServer srv) {
                    mergeDiscoveredLive(std::move(srv));
                }
            );
        }
        auto clean = deduplicateAndSort(std::move(found));
        {
            std::lock_guard<std::mutex> lock(mutex_);
            servers_ = clean;
        }
        completedOnce_.store(true, std::memory_order_release);
        scanning_.store(false, std::memory_order_release);
        revision_.fetch_add(1, std::memory_order_acq_rel);
        return clean;
    }

    void ServerDiscovery::stop() {
        cancelRequested_.store(true, std::memory_order_release);
        if (worker_.joinable()) {
            worker_.join();
        }
        scanning_.store(false, std::memory_order_release);
    }

    std::vector<DiscoveredServer> ServerDiscovery::servers() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return servers_;
    }

    void ServerDiscovery::clear() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            servers_.clear();
        }
        completedOnce_.store(false, std::memory_order_release);
        revision_.fetch_add(1, std::memory_order_acq_rel);
    }

} // namespace kitfs
