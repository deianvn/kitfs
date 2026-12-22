#include "Names.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace kitfs {

    using namespace discovery;

    namespace {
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

} // namespace kitfs
