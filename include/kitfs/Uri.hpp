#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Types.hpp"

namespace kitfs {

    class Uri {
    public:
        Uri() = default;

        static Result<Uri> parse(std::string_view input);
        static Uri fromLocalPath(const std::filesystem::path& path);

        static std::string percentEncodePath(std::string_view decodedPath);
        static std::string percentEncodeSegment(std::string_view decodedSegment);
        static std::string percentDecode(std::string_view encoded);
        static std::string normalizePath(std::string_view decodedPath);

        Protocol protocol() const noexcept { return proto; }
        const std::string& scheme() const noexcept { return schemeStr; }
        const std::string& username() const noexcept { return userStr; }
        const std::string& password() const noexcept { return passStr; }
        const std::string& host() const noexcept { return hostStr; }
        std::uint16_t port() const noexcept { return portNum; }
        std::uint16_t effectivePort() const noexcept;

        // Always normalized, starts with '/', no trailing '/' except root "/".
        // Stored decoded (UTF-8).
        const std::string& path() const noexcept { return pathStr; }
        const std::string& query() const noexcept { return queryStr; }

        bool isValid() const noexcept { return !schemeStr.empty(); }
        bool isLocal() const noexcept { return proto == Protocol::Local; }
        bool isRemote() const noexcept { return protocolIsRemote(proto); }
        bool isRoot() const noexcept { return pathStr == "/" || pathStr.empty(); }

        // For SMB URIs: smb://host/share/dir/file -> share == "share", subPath == "/dir/file".
        std::string smbShare() const;
        std::string smbSubPath() const;

        // Key identifying the remote server/endpoint for session & credential pooling.
        // For SMB with a share: smb://host:port/share (with host fallback smb://host:port).
        // For FTP/WebDAV/Custom: scheme://host:port.
        // For Local: "file://".
        std::string endpointKey() const;
        std::string hostEndpointKey() const;

        // Returns local filesystem path when protocol() == Protocol::Local.
        std::optional<std::filesystem::path> toLocalPath() const;

        // Canonical URI string. Never includes password unless includePassword == true.
        std::string toString(bool includePassword = false) const;

        // Friendly human-readable string (decoded path, password always redacted).
        std::string displayString() const;

        // Basename of the final path segment (empty if root).
        std::string filename() const;

        // Parent URI (returns itself if already root).
        Uri parent() const;

        // Appends one or more path segments cleanly.
        Uri child(std::string_view name) const;

        // Returns a copy with path replaced by normalized newPath.
        Uri withPath(std::string_view newPath) const;

        // Returns a copy without embedded credentials.
        Uri withoutCredentials() const;

        // True if `candidate` equals this URI or is nested inside it.
        bool isSameOrAncestorOf(const Uri& candidate) const;

        bool operator==(const Uri& other) const noexcept;
        bool operator!=(const Uri& other) const noexcept { return !(*this == other); }

    private:
        Protocol proto { Protocol::Unknown };
        std::string schemeStr;
        std::string userStr;
        std::string passStr;
        std::string hostStr;
        std::uint16_t portNum { 0 };
        std::string pathStr { "/" };
        std::string queryStr;
    };

} // namespace kitfs
