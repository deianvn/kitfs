#pragma once

#include "kitfs/Backend.hpp"

namespace kitfs {

    class LocalBackend final : public VfsBackend {
    public:
        std::string name() const override { return "local"; }
        BackendCapabilities capabilities() const noexcept override;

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

        std::optional<std::filesystem::path> nativeLocalPath(const Uri& target) const override;
    };

} // namespace kitfs
