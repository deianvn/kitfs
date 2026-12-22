#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Backend.hpp"
#include "Credentials.hpp"
#include "Discovery.hpp"
#include "Encoding.hpp"
#include "Favourites.hpp"
#include "Resource.hpp"
#include "RecycleBin.hpp"
#include "Stream.hpp"
#include "Types.hpp"
#include "Uri.hpp"

namespace kitfs {

    struct ReconnectPolicy {
        int maxReconnectAttempts { 2 };
        int maxAuthAttempts { 3 };
        bool autoReconnectOnAccess { true };
    };

    enum class ConnectionState {
        Disconnected,
        Connected,
        Reconnecting,
        AuthRequired
    };

    class FileSystem {
    public:
        explicit FileSystem(TextEncoding defaultFilenameEncoding = TextEncoding::Auto,
                            std::shared_ptr<RecycleBin> recycleBin = createNativeRecycleBin());
        ~FileSystem();

        FileSystem(const FileSystem&) = delete;
        FileSystem& operator=(const FileSystem&) = delete;

        // Backend registration (Local, WebDAV, FTP, SMB are registered automatically).
        void registerBackend(std::string scheme, std::shared_ptr<VfsBackend> backend);
        std::shared_ptr<VfsBackend> backendForScheme(std::string_view scheme) const;

        // Mount / source management for UI and app bookmarks.
        Result<void> addMount(MountConfig mount);
        bool removeMount(std::string_view id);
        std::vector<MountConfig> mounts() const;
        std::optional<MountConfig> findMount(std::string_view id) const;
        std::optional<MountConfig> findMountForUri(const Uri& uri) const;

        // Credentials and automatic reconnect configuration.
        CredentialStore& credentials() noexcept { return credentialStore; }
        const CredentialStore& credentials() const noexcept { return credentialStore; }
        void setCredentialProvider(CredentialProvider provider);
        void setReconnectPolicy(ReconnectPolicy policy);
        ReconnectPolicy reconnectPolicy() const;

        // LAN server auto-discovery (mDNS / Bonjour DNS-SD for SMB, WebDAV/S, FTP/S).
        ServerDiscovery& discovery() noexcept { return serverDiscovery; }
        const ServerDiscovery& discovery() const noexcept { return serverDiscovery; }

        // User-pinned favourite folders (listed on Page 1 in KitFS UI across all apps).
        FavouriteStore& favourites() noexcept { return favouriteStore; }
        const FavouriteStore& favourites() const noexcept { return favouriteStore; }

        // Fallback filename encoding for legacy non-UTF-8 servers (e.g. CP1251 FTP).
        // Valid UTF-8 is always preserved untouched; per-mount MountConfig::filenameEncoding
        // overrides this default when set.
        void setFallbackFilenameEncoding(TextEncoding encoding) noexcept;
        TextEncoding fallbackFilenameEncoding() const noexcept;
        TextEncoding effectiveFilenameEncodingForUri(const Uri& uri) const;
        std::string displayPathForUri(const Uri& uri) const;

        ConnectionState connectionState(const Uri& uri) const;
        Result<void> ensureConnected(const Uri& uri);
        void disconnect(const Uri& uri);
        void disconnectAll();

        // Protocol-agnostic Resource resolution (accepts URIs or plain local filesystem paths).
        Result<Resource> resolve(std::string_view uriOrPath);
        Resource resource(const Uri& uri);
        Resource localResource(const std::filesystem::path& path);

        // Core VFS operations (every operation runs through automatic reconnect & re-auth).
        Result<std::vector<Entry>> list(const Uri& directory);
        Result<Entry> stat(const Uri& target);
        Result<bool> exists(const Uri& target);
        Result<std::unique_ptr<InputStream>> openRead(const Uri& target);
        Result<std::unique_ptr<OutputStream>> openWrite(
            const Uri& target,
            WriteMode mode = WriteMode::Truncate
        );
        Result<void> mkdir(const Uri& directory, bool recursive = true);
        Result<void> remove(const Uri& target, bool recursive = false);
        bool canRemove(const Uri& target) const;
        bool canMoveToRecycleBin(const Uri& target) const;
        Result<void> moveToRecycleBin(const Uri& target);
        RecycleBin& recycleBin() noexcept { return *recycleService; }
        const RecycleBin& recycleBin() const noexcept { return *recycleService; }
        Result<void> rename(const Uri& source, const Uri& destination);

        // Paste destination rule:
        // - Pasting over a directory pastes inside that directory.
        // - Pasting over a file pastes inside the directory containing that file.
        // - With no focused entry, pastes into currentDirectory.
        static Uri resolvePasteDestination(
            const Uri& currentDirectory,
            const std::optional<Entry>& focusedEntry
        );

        // Conflict pre-flight detection for one or more source URIs being pasted into destDir.
        Result<std::vector<ConflictInfo>> detectConflicts(
            const std::vector<Uri>& sources,
            const Uri& destinationDirectory
        );

        // Copy / Move single or multiple items into destinationDirectory (supports local,
        // remote, and cross-protocol transfers with MergeKeepExisting, MergeOverwrite, Overwrite).
        Result<void> copyItem(
            const Uri& source,
            const Uri& destinationDirectory,
            const TransferOptions& options = {}
        );
        Result<void> moveItem(
            const Uri& source,
            const Uri& destinationDirectory,
            const TransferOptions& options = {}
        );
        Result<void> copyItems(
            const std::vector<Uri>& sources,
            const Uri& destinationDirectory,
            const TransferOptions& options = {}
        );
        Result<void> moveItems(
            const std::vector<Uri>& sources,
            const Uri& destinationDirectory,
            const TransferOptions& options = {}
        );

        Result<MaterializedFile> materializeToLocalFile(const Uri& target, const std::filesystem::path& cacheDirectory = {});

    private:
        struct Operation;
        struct EndpointSession {
            std::mutex mutex;
            ConnectionState state { ConnectionState::Disconnected };
            std::optional<Credentials> activeCredentials;
            std::string realm;
        };

        std::shared_ptr<EndpointSession> sessionFor(const std::string& endpointKey) const;
        std::optional<Credentials> resolveInitialCredentials(const Uri& uri) const;
        bool endpointRequiresCredentials(const Uri& uri) const;
        bool isMountReadOnly(const Uri& uri) const;

        template <typename T, typename Fn>
        Result<T> executeWithReconnect(const Uri& uri, Fn&& fn);

        Result<void> tallyTransferTotals(
            const Uri& source,
            TransferProgress& progress,
            const TransferOptions& options
        );
        Result<void> copyItemWithProgress(
            const Uri& source,
            const Uri& destinationDirectory,
            const TransferOptions& options,
            TransferProgress& progress
        );
        Result<void> moveItemWithProgress(
            const Uri& source,
            const Uri& destinationDirectory,
            const TransferOptions& options,
            TransferProgress& progress
        );
        Result<void> copyNodeRecursive(
            const Uri& source,
            const Uri& destination,
            const TransferOptions& options,
            TransferProgress& progress,
            bool& fullyTransferred
        );
        Result<void> copySingleFile(
            const Uri& source,
            const Uri& destination,
            const TransferOptions& options,
            TransferProgress& progress
        );
        Result<void> removeRecursiveInternal(const Uri& target, bool knownDir);

        mutable std::mutex registryMutex;
        std::unordered_map<std::string, std::shared_ptr<VfsBackend>> backends;
        std::vector<MountConfig> mountList;
        CredentialProvider credProvider;
        ReconnectPolicy policy;

        mutable std::mutex sessionsMutex;
        mutable std::unordered_map<std::string, std::shared_ptr<EndpointSession>> sessions;

        CredentialStore credentialStore;
        ServerDiscovery serverDiscovery;
        FavouriteStore favouriteStore;
        std::shared_ptr<RecycleBin> recycleService;
        std::atomic<TextEncoding> defaultFilenameEnc { TextEncoding::Auto };
    };

} // namespace kitfs
