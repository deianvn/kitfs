#pragma once

#include "kitfs/Discovery.hpp"

#include <algorithm>
#include <cctype>

namespace kitfs::discovery {

    inline std::string toLowerAscii(std::string_view in) {
        std::string out(in);
        for (char& ch : out) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return out;
    }

    inline std::string trimAscii(std::string_view in) {
        std::size_t a = 0;
        while (a < in.size() && std::isspace(static_cast<unsigned char>(in[a]))) ++a;
        std::size_t b = in.size();
        while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) --b;
        return std::string(in.substr(a, b - a));
    }

    inline std::string trimTrailingDot(std::string s) {
        while (!s.empty() && s.back() == '.') {
            s.pop_back();
        }
        return s;
    }

    inline std::string sanitizeId(std::string_view raw) {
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

    inline std::string schemeForProtocol(Protocol proto) {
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

    inline std::uint16_t defaultPortForProtocol(Protocol proto) noexcept {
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

    inline std::string normalizeServerPath(std::string_view raw) {
        if (raw.empty()) return "/";
        std::string p(raw);
        if (p.front() != '/') {
            p.insert(p.begin(), '/');
        }
        return Uri::normalizePath(p);
    }

    inline std::string unescapeDnsSdInstanceName(std::string_view raw) {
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

    std::shared_ptr<DiscoveryProvider> combineProviders(std::vector<std::shared_ptr<DiscoveryProvider>> providers);

} // namespace kitfs::discovery
