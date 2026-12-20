#pragma once

#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Types.hpp"
#include "Uri.hpp"

namespace kitfs {

    struct FavouriteFolder {
        std::string id;
        std::string label;
        std::string uri;
        Protocol protocol { Protocol::Local };
    };

    // Thread-safe favourite folders registry owned by kitfs::FileSystem.
    // Supports optional on-disk persistence (atomic write) so all adopting apps
    // share the same favourites mechanism and Page 1 listing in KitFS UI.
    class FavouriteStore {
    public:
        Result<void> enablePersistence(std::filesystem::path storageFile);
        void disablePersistence();
        bool isPersistenceEnabled() const;
        std::optional<std::filesystem::path> storagePath() const;

        Result<void> load();
        Result<void> save() const;

        // Adds a folder URI to favourites (credentials stripped). Returns true if added,
        // false if already present.
        Result<bool> add(const Uri& folderUri, std::string label = {});
        bool removeByUri(const Uri& folderUri);
        bool removeById(std::string_view id);
        bool isFavourite(const Uri& folderUri) const;

        // Toggles a folder in favourites. Returns true if now favourited, false if removed.
        Result<bool> toggle(const Uri& folderUri, std::string label = {});

        std::vector<FavouriteFolder> list() const;
        void clear();

    private:
        static std::string deriveLabel(const Uri& uri);
        static std::string makeId(std::string_view canonicalUri);
        Result<void> saveLocked() const;

        mutable std::mutex mutex;
        std::vector<FavouriteFolder> items;
        std::optional<std::filesystem::path> persistPath;
    };

} // namespace kitfs
