#pragma once

#include "Types.hpp"
#include <filesystem>
#include <memory>

namespace kitfs {

    struct RecycleBinCapabilities {
        bool canRecycle{false};
        // Full system listing, restore and permanent deletion, not a KitFS-only index.
        bool canManageItems{false};
    };

    struct RecycledItem {
        std::string id; // Opaque native identifier. Never pass to the VFS.
        std::string name;
        std::string originalPath;
        bool isDirectory{false};
    };

    // Native filesystem service, independent of UI. Operations may block.
    // Restore must fail on conflicts; recycling must never fall back to deletion.
    class RecycleBin {
    public:
        virtual ~RecycleBin() = default;
        virtual RecycleBinCapabilities capabilities() const noexcept;
        virtual Result<void> recycle(const std::filesystem::path &path);
        virtual Result<std::vector<RecycledItem>> list();
        virtual Result<void> restore(const std::string &id);
        virtual Result<void> deletePermanently(const std::string &id);
    };

    std::shared_ptr<RecycleBin> createNativeRecycleBin();

} // namespace kitfs
