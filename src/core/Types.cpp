#include "kitfs/Types.hpp"
#include "kitfs/Backend.hpp"

#include <algorithm>
#include <cctype>

namespace kitfs {

    std::string_view toString(ErrorCode code) noexcept {
        switch (code) {
            case ErrorCode::Ok: return "Ok";
            case ErrorCode::InvalidUri: return "InvalidUri";
            case ErrorCode::InvalidArgument: return "InvalidArgument";
            case ErrorCode::InvalidOperation: return "InvalidOperation";
            case ErrorCode::NotFound: return "NotFound";
            case ErrorCode::AlreadyExists: return "AlreadyExists";
            case ErrorCode::NotADirectory: return "NotADirectory";
            case ErrorCode::IsADirectory: return "IsADirectory";
            case ErrorCode::DirectoryNotEmpty: return "DirectoryNotEmpty";
            case ErrorCode::PermissionDenied: return "PermissionDenied";
            case ErrorCode::AuthRequired: return "AuthRequired";
            case ErrorCode::Disconnected: return "Disconnected";
            case ErrorCode::ConnectionFailed: return "ConnectionFailed";
            case ErrorCode::Timeout: return "Timeout";
            case ErrorCode::IoError: return "IoError";
            case ErrorCode::UnsupportedProtocol: return "UnsupportedProtocol";
            case ErrorCode::UnsupportedOperation: return "UnsupportedOperation";
            case ErrorCode::Cancelled: return "Cancelled";
            case ErrorCode::Unknown: return "Unknown";
        }
        return "Unknown";
    }

    std::string_view protocolName(Protocol protocol) noexcept {
        switch (protocol) {
            case Protocol::Local: return "file";
            case Protocol::WebDav: return "webdav";
            case Protocol::WebDavs: return "webdavs";
            case Protocol::Ftp: return "ftp";
            case Protocol::Ftps: return "ftps";
            case Protocol::Smb: return "smb";
            case Protocol::Smbs: return "smbs";
            case Protocol::Custom: return "custom";
            case Protocol::Unknown: return "unknown";
        }
        return "unknown";
    }

    std::string_view protocolBadge(Protocol protocol) noexcept {
        switch (protocol) {
            case Protocol::Local: return "LOCAL";
            case Protocol::WebDav: return "WEBDAV";
            case Protocol::WebDavs: return "WEBDAVS";
            case Protocol::Ftp: return "FTP";
            case Protocol::Ftps: return "FTPS";
            case Protocol::Smb: return "SMB";
            case Protocol::Smbs: return "SMBS";
            case Protocol::Custom: return "NET";
            case Protocol::Unknown: return "FS";
        }
        return "FS";
    }

    Protocol protocolFromScheme(std::string_view scheme) noexcept {
        std::string lower(scheme);
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (lower == "file" || lower == "local")
            return Protocol::Local;
        if (lower == "webdav" || lower == "dav" || lower == "http")
            return Protocol::WebDav;
        if (lower == "webdavs" || lower == "davs" || lower == "https")
            return Protocol::WebDavs;
        if (lower == "ftp")
            return Protocol::Ftp;
        if (lower == "ftps")
            return Protocol::Ftps;
        if (lower == "smb")
            return Protocol::Smb;
        if (lower == "smbs")
            return Protocol::Smbs;
        if (!lower.empty())
            return Protocol::Custom;
        return Protocol::Unknown;
    }

    bool protocolIsRemote(Protocol protocol) noexcept {
        return protocol != Protocol::Local && protocol != Protocol::Unknown;
    }

    Result<bool> VfsBackend::exists(
        const Uri& target,
        const std::optional<Credentials>& creds
    ) {
        auto st = stat(target, creds);
        if (st.ok())
            return true;
        if (st.error().code == ErrorCode::NotFound)
            return false;
        return st.error();
    }

    Result<void> VfsBackend::writeAllBytes(
        const Uri& target,
        WriteMode mode,
        std::span<const std::uint8_t> data,
        const std::optional<Credentials>& creds
    ) {
        auto streamRes = openWrite(target, mode, creds);
        if (!streamRes)
            return streamRes.error();
        auto writeRes = streamRes.value()->writeAll(data);
        if (!writeRes)
            return writeRes.error();
        return streamRes.value()->close();
    }

} // namespace kitfs
