#pragma once

#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Types.hpp"
#include "Uri.hpp"

namespace kitfs {

    // Synchronous callback invoked when a remote endpoint requires credentials
    // or cached credentials were rejected. Return std::nullopt to cancel.
    using CredentialProvider = std::function<std::optional<Credentials>(const AuthChallenge&)>;

    class CredentialStore {
    public:
        // Enables encrypted, owner-only (0600) on-disk persistence for credentials marked
        // with persist=true, and loads any previously saved credentials immediately.
        Result<void> enablePersistence(std::filesystem::path storageFile);
        void disablePersistence();
        bool isPersistenceEnabled() const;
        std::optional<std::filesystem::path> storagePath() const;

        Result<void> load();
        Result<void> save() const;

        void set(const std::string& endpointKey, Credentials creds, bool persist = false);
        void setForUri(const Uri& uri, Credentials creds, bool persist = false);

        std::optional<Credentials> get(const std::string& endpointKey) const;
        std::optional<Credentials> findForUri(const Uri& uri) const;

        bool isPersisted(const std::string& endpointKey) const;
        bool hasSavedCredentialsForUri(const Uri& uri) const;
        std::vector<std::string> persistedEndpointKeys() const;

        void remove(const std::string& endpointKey);
        void removeForUri(const Uri& uri);
        void clear(bool clearPersisted = true);

    private:
        struct StoredEntry {
            Credentials credentials;
            bool persistent { false };
        };

        Result<void> saveLocked() const;

        mutable std::mutex mutex;
        std::unordered_map<std::string, StoredEntry> entries;
        std::optional<std::filesystem::path> persistPath;
    };

} // namespace kitfs
