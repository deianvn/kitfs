#pragma once

#include "kitfs/Backend.hpp"

#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace kitfs {

    class SmbBackend final : public VfsBackend {
    public:
        SmbBackend();
        ~SmbBackend() override;

        std::string name() const override { return "smb"; }
        BackendCapabilities capabilities() const noexcept override;
        bool buffersWritesUntilClose() const noexcept override;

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

    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };

} // namespace kitfs
