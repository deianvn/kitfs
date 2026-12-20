#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Stream.hpp"
#include "Types.hpp"
#include "Uri.hpp"

namespace kitfs {

    struct BackendCapabilities {
        bool canList { true };
        bool canRead { true };
        bool canWrite { true };
        bool canMkdir { true };
        bool canDelete { true };
        bool canRename { true };
        bool canServerSideCopy { false };
        bool requiresConnection { false };
    };

    class VfsBackend {
    public:
        virtual ~VfsBackend() = default;

        virtual std::string name() const = 0;
        virtual BackendCapabilities capabilities() const noexcept = 0;

        // Session lifecycle for remote backends. Local backend can no-op.
        virtual Result<void> connect(const Uri& endpoint, const std::optional<Credentials>& creds) = 0;
        virtual void disconnect(const std::string& endpointKey) = 0;
        virtual bool isConnected(const std::string& endpointKey) const = 0;

        virtual Result<std::vector<Entry>> list(
            const Uri& directory,
            const std::optional<Credentials>& creds
        ) = 0;

        virtual Result<Entry> stat(
            const Uri& target,
            const std::optional<Credentials>& creds
        ) = 0;

        virtual Result<bool> exists(
            const Uri& target,
            const std::optional<Credentials>& creds
        );

        virtual Result<std::unique_ptr<InputStream>> openRead(
            const Uri& target,
            const std::optional<Credentials>& creds
        ) = 0;

        virtual Result<std::unique_ptr<OutputStream>> openWrite(
            const Uri& target,
            WriteMode mode,
            const std::optional<Credentials>& creds
        ) = 0;

        // Backends that upload on close (e.g. HTTP/WebDAV PUT, FTP STOR) can return true
        // and implement writeAllBytes so FileSystem::openWrite runs commits through reconnect.
        virtual bool buffersWritesUntilClose() const noexcept { return false; }

        virtual Result<void> writeAllBytes(
            const Uri& target,
            WriteMode mode,
            std::span<const std::uint8_t> data,
            const std::optional<Credentials>& creds
        );

        virtual Result<void> mkdir(
            const Uri& directory,
            const std::optional<Credentials>& creds
        ) = 0;

        // Non-recursive remove of a single file or empty directory.
        // Recursive removal is orchestrated by FileSystem.
        virtual Result<void> remove(
            const Uri& target,
            bool isDirectory,
            const std::optional<Credentials>& creds
        ) = 0;

        virtual Result<void> rename(
            const Uri& source,
            const Uri& destination,
            const std::optional<Credentials>& creds
        ) = 0;

        virtual Result<void> serverSideCopy(
            const Uri& source,
            const Uri& destination,
            bool overwrite,
            const std::optional<Credentials>& creds
        ) {
            (void)source;
            (void)destination;
            (void)overwrite;
            (void)creds;
            return Error::make(ErrorCode::UnsupportedOperation, "Server-side copy not supported");
        }

        // Optional: return direct local path if backed by local filesystem.
        virtual std::optional<std::filesystem::path> nativeLocalPath(const Uri& target) const {
            (void)target;
            return std::nullopt;
        }
    };

} // namespace kitfs
