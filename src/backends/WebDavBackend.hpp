#pragma once

#if KITFS_HAS_CURL

#include "kitfs/Backend.hpp"

#include <mutex>
#include <unordered_set>

namespace kitfs {

    class WebDavBackend final : public VfsBackend {
    public:
        std::string name() const override { return "webdav"; }
        BackendCapabilities capabilities() const noexcept override;
        bool buffersWritesUntilClose() const noexcept override { return true; }

        Result<void> connect(const Uri& endpoint, const std::optional<Credentials>& creds) override;
        void disconnect(const std::string& endpointKey) override;
        bool isConnected(const std::string& endpointKey) const override;

        Result<std::vector<Entry>> list(
            const Uri& directory,
            const std::optional<Credentials>& creds
        ) override;

        Result<Entry> stat(
            const Uri& target,
            const std::optional<Credentials>& creds
        ) override;

        Result<std::unique_ptr<InputStream>> openRead(
            const Uri& target,
            const std::optional<Credentials>& creds
        ) override;

        Result<std::unique_ptr<OutputStream>> openWrite(
            const Uri& target,
            WriteMode mode,
            const std::optional<Credentials>& creds
        ) override;

        Result<void> writeAllBytes(
            const Uri& target,
            WriteMode mode,
            std::span<const std::uint8_t> data,
            const std::optional<Credentials>& creds
        ) override;

        Result<void> mkdir(
            const Uri& directory,
            const std::optional<Credentials>& creds
        ) override;

        Result<void> remove(
            const Uri& target,
            bool isDirectory,
            const std::optional<Credentials>& creds
        ) override;

        Result<void> rename(
            const Uri& source,
            const Uri& destination,
            const std::optional<Credentials>& creds
        ) override;

        Result<void> serverSideCopy(
            const Uri& source,
            const Uri& destination,
            bool overwrite,
            const std::optional<Credentials>& creds
        ) override;

    private:
        static std::string toHttpUrl(const Uri& uri, bool trailingSlash);
        Result<std::vector<Entry>> propfind(
            const Uri& target,
            int depth,
            const std::optional<Credentials>& creds
        );

        mutable std::mutex stateMutex;
        std::unordered_set<std::string> connectedEndpoints;
    };

} // namespace kitfs

#endif // KITFS_HAS_CURL
