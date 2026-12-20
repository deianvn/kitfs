#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "Encoding.hpp"

namespace kitfs {

    enum class ErrorCode {
        Ok = 0,
        InvalidUri,
        InvalidArgument,
        InvalidOperation,
        NotFound,
        AlreadyExists,
        NotADirectory,
        IsADirectory,
        DirectoryNotEmpty,
        PermissionDenied,
        AuthRequired,
        Disconnected,
        ConnectionFailed,
        Timeout,
        IoError,
        UnsupportedProtocol,
        UnsupportedOperation,
        Cancelled,
        Unknown
    };

    std::string_view toString(ErrorCode code) noexcept;

    struct Error {
        ErrorCode code { ErrorCode::Unknown };
        std::string message;
        int nativeCode { 0 };

        static Error ok() { return { ErrorCode::Ok, {}, 0 }; }

        static Error make(ErrorCode code, std::string message, int nativeCode = 0) {
            return { code, std::move(message), nativeCode };
        }

        bool isOk() const noexcept { return code == ErrorCode::Ok; }
        bool isAuthError() const noexcept { return code == ErrorCode::AuthRequired; }
        bool isConnectionError() const noexcept {
            return code == ErrorCode::Disconnected || code == ErrorCode::ConnectionFailed ||
                code == ErrorCode::Timeout;
        }

        explicit operator bool() const noexcept { return !isOk(); }
    };

    template <typename T>
    class Result {
    public:
        Result(T value) : storage(std::move(value)) {}
        Result(Error err) : storage(std::move(err)) {}

        bool ok() const noexcept { return std::holds_alternative<T>(storage); }
        explicit operator bool() const noexcept { return ok(); }

        const T& value() const& {
            if (!ok())
                throw std::runtime_error(error().message);
            return std::get<T>(storage);
        }

        T& value() & {
            if (!ok())
                throw std::runtime_error(error().message);
            return std::get<T>(storage);
        }

        T&& value() && {
            if (!ok())
                throw std::runtime_error(error().message);
            return std::get<T>(std::move(storage));
        }

        const T* operator->() const { return &value(); }
        T* operator->() { return &value(); }
        const T& operator*() const& { return value(); }
        T& operator*() & { return value(); }
        T&& operator*() && { return std::move(value()); }

        const Error& error() const {
            static const Error okErr = Error::ok();
            return ok() ? okErr : std::get<Error>(storage);
        }

    private:
        std::variant<T, Error> storage;
    };

    template <>
    class Result<void> {
    public:
        Result() : err(Error::ok()) {}
        Result(Error error) : err(std::move(error)) {}

        static Result success() { return Result(); }

        bool ok() const noexcept { return err.isOk(); }
        explicit operator bool() const noexcept { return ok(); }
        const Error& error() const noexcept { return err; }

    private:
        Error err;
    };

    enum class Protocol {
        Unknown,
        Local,
        WebDav,
        WebDavs,
        Ftp,
        Ftps,
        Smb,
        Smbs,
        Custom
    };

    std::string_view protocolName(Protocol protocol) noexcept;
    std::string_view protocolBadge(Protocol protocol) noexcept;
    Protocol protocolFromScheme(std::string_view scheme) noexcept;
    bool protocolIsRemote(Protocol protocol) noexcept;

    enum class EntryType {
        Unknown,
        File,
        Directory,
        Symlink
    };

    struct Entry {
        std::string name;
        std::string uri;
        EntryType type { EntryType::Unknown };
        std::uint64_t size { 0 };
        std::optional<std::int64_t> modifiedTimeUnix;
        std::string mimeType;
        bool readable { true };
        bool writable { true };
        bool hidden { false };

        bool isDirectory() const noexcept { return type == EntryType::Directory; }
        bool isFile() const noexcept { return type == EntryType::File; }
    };

    struct Credentials {
        std::string username;
        std::string password;
        std::string domain; // Used by SMB/NTLM if needed
        bool anonymous { false };

        bool empty() const noexcept {
            return !anonymous && username.empty() && password.empty() && domain.empty();
        }
    };

    enum class AuthReason {
        MissingCredentials,
        AuthFailed,
        SessionExpired
    };

    struct AuthChallenge {
        std::string endpointKey;
        std::string displayUri;
        std::string scheme;
        std::string host;
        std::uint16_t port { 0 };
        std::string realm;
        std::string previousUsername;
        std::string previousDomain;
        std::string message;
        AuthReason reason { AuthReason::MissingCredentials };
        int attempt { 1 };
    };

    enum class WriteMode {
        Truncate,
        CreateExclusive
    };

    enum class ConflictPolicy {
        // Fail with ErrorCode::AlreadyExists if any target exists.
        Fail,
        // Merge directories recursively without removing unrelated files;
        // keep existing conflicting files untouched.
        MergeKeepExisting,
        // Merge directories recursively without removing unrelated files;
        // overwrite colliding files.
        MergeOverwrite,
        // Replace colliding files and replace colliding directories completely
        // (removes existing destination directory before copying).
        Overwrite
    };

    struct TransferProgress {
        std::string currentSourceUri;
        std::string currentDestinationUri;
        std::uint64_t filesCompleted { 0 };
        std::uint64_t totalFiles { 0 };
        std::uint64_t bytesCompleted { 0 };
        std::uint64_t totalBytes { 0 };
        std::uint64_t currentFileBytes { 0 };
        std::uint64_t currentFileTotal { 0 };
    };

    using ProgressCallback = std::function<bool(const TransferProgress&)>;

    struct TransferOptions {
        ConflictPolicy conflictPolicy { ConflictPolicy::Fail };
        ProgressCallback onProgress;
        std::size_t chunkSize { 64 * 1024 };
    };

    struct ConflictInfo {
        std::string sourceUri;
        std::string destinationUri;
        std::string name;
        bool sourceIsDirectory { false };
        bool destinationIsDirectory { false };
    };

    struct MountConfig {
        std::string id;
        std::string label;
        std::string rootUri;
        bool requiresCredentials { false };
        std::optional<Credentials> defaultCredentials;
        bool readOnly { false };
        std::optional<TextEncoding> filenameEncoding; // Optional per-mount legacy codepage fallback
    };

} // namespace kitfs
