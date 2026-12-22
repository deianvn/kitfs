#include "Names.hpp"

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

namespace kitfs {

    using namespace discovery;

    namespace {
        std::string ipv4ToString(std::uint32_t hostOrderIp) {
            return std::to_string((hostOrderIp >> 24) & 0xFFu) + "." +
                std::to_string((hostOrderIp >> 16) & 0xFFu) + "." +
                std::to_string((hostOrderIp >> 8) & 0xFFu) + "." +
                std::to_string(hostOrderIp & 0xFFu);
        }

        bool hasProtocol(const std::vector<Protocol>& protos, Protocol target) {
            return std::find(protos.begin(), protos.end(), target) != protos.end();
        }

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
    }

    std::shared_ptr<DiscoveryProvider> createSubnetScanDiscoveryProvider() {
#if !defined(_WIN32)
        return std::make_shared<SubnetScanDiscoveryProvider>();
#else
        return createMdnsDiscoveryProvider();
#endif
    }

} // namespace kitfs
