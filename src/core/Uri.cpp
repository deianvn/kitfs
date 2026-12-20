#include "kitfs/Uri.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <sstream>

namespace kitfs {

    namespace {

        bool isUnreserved(unsigned char c) noexcept {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '.' || c == '_' || c == '~';
        }

        int hexDigit(char c) noexcept {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'f')
                return 10 + (c - 'a');
            if (c >= 'A' && c <= 'F')
                return 10 + (c - 'A');
            return -1;
        }

        std::string toLowerCopy(std::string_view sv) {
            std::string out(sv);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        std::string percentEncodeImpl(std::string_view input, bool preserveSlashes) {
            static constexpr char hex[] = "0123456789ABCDEF";
            std::string out;
            out.reserve(input.size() + 16);
            for (unsigned char c : input) {
                if (isUnreserved(c) || (preserveSlashes && c == '/')) {
                    out.push_back(static_cast<char>(c));
                } else {
                    out.push_back('%');
                    out.push_back(hex[(c >> 4) & 0x0F]);
                    out.push_back(hex[c & 0x0F]);
                }
            }
            return out;
        }

        std::uint16_t defaultPortForProtocol(Protocol proto) noexcept {
            switch (proto) {
                case Protocol::WebDav: return 80;
                case Protocol::WebDavs: return 443;
                case Protocol::Ftp: return 21;
                case Protocol::Ftps: return 990;
                case Protocol::Smb: return 445;
                case Protocol::Smbs: return 445;
                default: return 0;
            }
        }

    } // namespace

    std::string Uri::percentEncodePath(std::string_view decodedPath) {
        return percentEncodeImpl(decodedPath, true);
    }

    std::string Uri::percentEncodeSegment(std::string_view decodedSegment) {
        return percentEncodeImpl(decodedSegment, false);
    }

    std::string Uri::percentDecode(std::string_view encoded) {
        std::string out;
        out.reserve(encoded.size());
        for (std::size_t i = 0; i < encoded.size(); ++i) {
            if (encoded[i] == '%' && i + 2 < encoded.size()) {
                const int hi = hexDigit(encoded[i + 1]);
                const int lo = hexDigit(encoded[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    out.push_back(static_cast<char>((hi << 4) | lo));
                    i += 2;
                    continue;
                }
            }
            out.push_back(encoded[i]);
        }
        return out;
    }

    std::string Uri::normalizePath(std::string_view decodedPath) {
        std::vector<std::string> segments;
        std::size_t start = 0;
        while (start <= decodedPath.size()) {
            const std::size_t slash = decodedPath.find_first_of("/\\", start);
            const std::string_view seg = (slash == std::string_view::npos)
                ? decodedPath.substr(start)
                : decodedPath.substr(start, slash - start);

            if (!seg.empty() && seg != ".") {
                if (seg == "..") {
                    if (!segments.empty())
                        segments.pop_back();
                } else {
                    segments.emplace_back(seg);
                }
            }

            if (slash == std::string_view::npos)
                break;
            start = slash + 1;
        }

        if (segments.empty())
            return "/";

        std::string out;
        for (const auto& seg : segments) {
            out.push_back('/');
            out.append(seg);
        }
        return out;
    }

    Uri Uri::fromLocalPath(const std::filesystem::path& path) {
        std::error_code ec;
        std::filesystem::path abs = path;
        if (!abs.is_absolute()) {
            auto cur = std::filesystem::current_path(ec);
            if (!ec)
                abs = cur / abs;
        }
        abs = abs.lexically_normal();

        Uri uri;
        uri.proto = Protocol::Local;
        uri.schemeStr = "file";
        std::string generic = abs.generic_string();
        if (generic.empty() || generic.front() != '/')
            generic.insert(generic.begin(), '/');
        uri.pathStr = normalizePath(generic);
        return uri;
    }

    Result<Uri> Uri::parse(std::string_view input) {
        // Trim surrounding whitespace
        while (!input.empty() && std::isspace(static_cast<unsigned char>(input.front())))
            input.remove_prefix(1);
        while (!input.empty() && std::isspace(static_cast<unsigned char>(input.back())))
            input.remove_suffix(1);

        if (input.empty())
            return Error::make(ErrorCode::InvalidUri, "Empty URI");

        const std::size_t schemeSep = input.find("://");
        if (schemeSep == std::string_view::npos) {
            // Treat bare filesystem paths as local file URIs
            if (input.front() == '/' || input.front() == '.' ||
                (input.size() >= 2 && std::isalpha(static_cast<unsigned char>(input[0])) && input[1] == ':')) {
                return fromLocalPath(std::filesystem::path(input));
            }
            return Error::make(ErrorCode::InvalidUri, "URI missing scheme (expected scheme://...)");
        }

        Uri uri;
        uri.schemeStr = toLowerCopy(input.substr(0, schemeSep));
        if (uri.schemeStr.empty())
            return Error::make(ErrorCode::InvalidUri, "URI has empty scheme");

        // Validate scheme characters
        for (char c : uri.schemeStr) {
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '+' && c != '-' && c != '.')
                return Error::make(ErrorCode::InvalidUri, "Invalid character in URI scheme");
        }

        uri.proto = protocolFromScheme(uri.schemeStr);
        // Normalize aliases for consistency
        if (uri.schemeStr == "dav")
            uri.schemeStr = "webdav";
        else if (uri.schemeStr == "davs")
            uri.schemeStr = "webdavs";
        else if (uri.schemeStr == "local")
            uri.schemeStr = "file";

        std::string_view rest = input.substr(schemeSep + 3);

        // Strip fragment
        if (const std::size_t hashPos = rest.find('#'); hashPos != std::string_view::npos)
            rest = rest.substr(0, hashPos);

        // Extract query
        if (const std::size_t qPos = rest.find('?'); qPos != std::string_view::npos) {
            uri.queryStr = std::string(rest.substr(qPos + 1));
            rest = rest.substr(0, qPos);
        }

        if (uri.proto == Protocol::Local) {
            // file:///path/to/file or file://localhost/path/to/file
            if (rest.starts_with("localhost/"))
                rest.remove_prefix(9);
            std::string decoded = percentDecode(rest);
            uri.pathStr = normalizePath(decoded);
            return uri;
        }

        // Split authority and path
        std::string_view authority;
        std::string_view rawPath;
        if (const std::size_t slashPos = rest.find('/'); slashPos != std::string_view::npos) {
            authority = rest.substr(0, slashPos);
            rawPath = rest.substr(slashPos);
        } else {
            authority = rest;
            rawPath = "/";
        }

        if (authority.empty())
            return Error::make(ErrorCode::InvalidUri, "Remote URI missing host");

        // Split optional userinfo@hostport (use last '@' in case password/user had unencoded '@')
        std::string_view hostPort = authority;
        if (const std::size_t atPos = authority.rfind('@'); atPos != std::string_view::npos) {
            std::string_view userInfo = authority.substr(0, atPos);
            hostPort = authority.substr(atPos + 1);
            if (const std::size_t colonPos = userInfo.find(':'); colonPos != std::string_view::npos) {
                uri.userStr = percentDecode(userInfo.substr(0, colonPos));
                uri.passStr = percentDecode(userInfo.substr(colonPos + 1));
            } else {
                uri.userStr = percentDecode(userInfo);
            }
        }

        // Parse host and optional port (IPv6 bracket aware)
        if (!hostPort.empty() && hostPort.front() == '[') {
            const std::size_t closeBracket = hostPort.find(']');
            if (closeBracket == std::string_view::npos)
                return Error::make(ErrorCode::InvalidUri, "Unterminated IPv6 literal in URI");
            uri.hostStr = toLowerCopy(hostPort.substr(1, closeBracket - 1));
            std::string_view afterBracket = hostPort.substr(closeBracket + 1);
            if (!afterBracket.empty()) {
                if (afterBracket.front() != ':')
                    return Error::make(ErrorCode::InvalidUri, "Invalid port separator after IPv6 literal");
                std::string_view portSv = afterBracket.substr(1);
                unsigned int parsed = 0;
                auto [ptr, ec] = std::from_chars(portSv.data(), portSv.data() + portSv.size(), parsed);
                if (ec != std::errc() || ptr != portSv.data() + portSv.size() || parsed == 0 || parsed > 65535)
                    return Error::make(ErrorCode::InvalidUri, "Invalid port number in URI");
                uri.portNum = static_cast<std::uint16_t>(parsed);
            }
        } else {
            const std::size_t colonPos = hostPort.rfind(':');
            if (colonPos != std::string_view::npos) {
                uri.hostStr = toLowerCopy(hostPort.substr(0, colonPos));
                std::string_view portSv = hostPort.substr(colonPos + 1);
                unsigned int parsed = 0;
                auto [ptr, ec] = std::from_chars(portSv.data(), portSv.data() + portSv.size(), parsed);
                if (ec != std::errc() || ptr != portSv.data() + portSv.size() || parsed == 0 || parsed > 65535)
                    return Error::make(ErrorCode::InvalidUri, "Invalid port number in URI");
                uri.portNum = static_cast<std::uint16_t>(parsed);
            } else {
                uri.hostStr = toLowerCopy(hostPort);
            }
        }

        if (uri.hostStr.empty())
            return Error::make(ErrorCode::InvalidUri, "Remote URI has empty host");

        uri.pathStr = normalizePath(percentDecode(rawPath));
        return uri;
    }

    std::uint16_t Uri::effectivePort() const noexcept {
        return portNum != 0 ? portNum : defaultPortForProtocol(proto);
    }

    std::string Uri::smbShare() const {
        if (proto != Protocol::Smb && proto != Protocol::Smbs)
            return {};
        if (pathStr.size() <= 1)
            return {};
        const std::size_t nextSlash = pathStr.find('/', 1);
        if (nextSlash == std::string::npos)
            return pathStr.substr(1);
        return pathStr.substr(1, nextSlash - 1);
    }

    std::string Uri::smbSubPath() const {
        if (proto != Protocol::Smb && proto != Protocol::Smbs)
            return pathStr;
        if (pathStr.size() <= 1)
            return "/";
        const std::size_t nextSlash = pathStr.find('/', 1);
        if (nextSlash == std::string::npos)
            return "/";
        return pathStr.substr(nextSlash);
    }

    std::string Uri::hostEndpointKey() const {
        if (proto == Protocol::Local)
            return "file://";
        std::string out = schemeStr + "://";
        if (hostStr.find(':') != std::string::npos)
            out += "[" + hostStr + "]";
        else
            out += hostStr;
        if (const std::uint16_t p = effectivePort(); p != 0)
            out += ":" + std::to_string(p);
        return out;
    }

    std::string Uri::endpointKey() const {
        std::string base = hostEndpointKey();
        if (proto == Protocol::Smb || proto == Protocol::Smbs) {
            const std::string share = smbShare();
            if (!share.empty())
                base += "/" + share;
        }
        return base;
    }

    std::optional<std::filesystem::path> Uri::toLocalPath() const {
        if (proto != Protocol::Local)
            return std::nullopt;
        return std::filesystem::path(pathStr);
    }

    std::string Uri::toString(bool includePassword) const {
        if (!isValid())
            return {};
        if (proto == Protocol::Local)
            return "file://" + percentEncodePath(pathStr);

        std::string out = schemeStr + "://";
        if (!userStr.empty()) {
            out += percentEncodeSegment(userStr);
            if (includePassword && !passStr.empty()) {
                out.push_back(':');
                out += percentEncodeSegment(passStr);
            }
            out.push_back('@');
        }
        if (hostStr.find(':') != std::string::npos)
            out += "[" + hostStr + "]";
        else
            out += hostStr;
        if (portNum != 0 && portNum != defaultPortForProtocol(proto))
            out += ":" + std::to_string(portNum);
        out += percentEncodePath(pathStr);
        if (!queryStr.empty()) {
            out.push_back('?');
            out += queryStr;
        }
        return out;
    }

    std::string Uri::displayString() const {
        if (!isValid())
            return {};
        if (proto == Protocol::Local)
            return pathStr;

        std::string out = schemeStr + "://";
        if (!userStr.empty())
            out += userStr + "@";
        if (hostStr.find(':') != std::string::npos)
            out += "[" + hostStr + "]";
        else
            out += hostStr;
        if (portNum != 0 && portNum != defaultPortForProtocol(proto))
            out += ":" + std::to_string(portNum);
        out += pathStr;
        return out;
    }

    std::string Uri::filename() const {
        if (pathStr.empty() || pathStr == "/")
            return {};
        const std::size_t slash = pathStr.rfind('/');
        if (slash == std::string::npos)
            return pathStr;
        return pathStr.substr(slash + 1);
    }

    Uri Uri::parent() const {
        Uri copy = *this;
        if (copy.pathStr.empty() || copy.pathStr == "/") {
            copy.pathStr = "/";
            return copy;
        }
        const std::size_t slash = copy.pathStr.rfind('/');
        if (slash == std::string::npos || slash == 0)
            copy.pathStr = "/";
        else
            copy.pathStr.resize(slash);
        return copy;
    }

    Uri Uri::child(std::string_view name) const {
        Uri copy = *this;
        if (name.empty())
            return copy;
        std::string combined = copy.pathStr;
        if (combined.empty() || combined.back() != '/')
            combined.push_back('/');
        combined.append(name);
        copy.pathStr = normalizePath(combined);
        return copy;
    }

    Uri Uri::withPath(std::string_view newPath) const {
        Uri copy = *this;
        copy.pathStr = normalizePath(newPath);
        return copy;
    }

    Uri Uri::withoutCredentials() const {
        Uri copy = *this;
        copy.userStr.clear();
        copy.passStr.clear();
        return copy;
    }

    bool Uri::isSameOrAncestorOf(const Uri& candidate) const {
        if (schemeStr != candidate.schemeStr || hostStr != candidate.hostStr ||
            effectivePort() != candidate.effectivePort()) {
            return false;
        }
        if (pathStr == candidate.pathStr)
            return true;
        if (pathStr == "/")
            return true;
        if (candidate.pathStr.size() > pathStr.size() &&
            candidate.pathStr.compare(0, pathStr.size(), pathStr) == 0 &&
            candidate.pathStr[pathStr.size()] == '/') {
            return true;
        }
        return false;
    }

    bool Uri::operator==(const Uri& other) const noexcept {
        return schemeStr == other.schemeStr && hostStr == other.hostStr &&
            effectivePort() == other.effectivePort() && pathStr == other.pathStr &&
            queryStr == other.queryStr;
    }

} // namespace kitfs
