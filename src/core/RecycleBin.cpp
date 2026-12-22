#include "kitfs/RecycleBin.hpp"
#include "kitfs/FileSystem.hpp"

namespace kitfs {
    namespace {
        Error unsupported() {
            return Error::make(ErrorCode::UnsupportedOperation,
                               "This platform does not provide the requested recycle-bin operation");
        }
    } // namespace

    RecycleBinCapabilities RecycleBin::capabilities() const noexcept {
        return {};
    }
    Result<void> RecycleBin::recycle(const std::filesystem::path &) {
        return unsupported();
    }
    Result<std::vector<RecycledItem>> RecycleBin::list() {
        return unsupported();
    }
    Result<void> RecycleBin::restore(const std::string &) {
        return unsupported();
    }
    Result<void> RecycleBin::deletePermanently(const std::string &) {
        return unsupported();
    }

#if !KITFS_NATIVE_RECYCLE_BIN
    std::shared_ptr<RecycleBin> createNativeRecycleBin() {
        return std::make_shared<RecycleBin>();
    }
#endif

    bool FileSystem::canRemove(const Uri &target) const {
        if (!target.isValid() || target.isRoot() || isMountReadOnly(target))
            return false;
        const auto backend = backendForScheme(target.scheme());
        return backend && backend->capabilities().canDelete;
    }

    bool FileSystem::canMoveToRecycleBin(const Uri &target) const {
        if (!recycleService->capabilities().canRecycle || target.protocol() != Protocol::Local ||
            !canRemove(target))
            return false;
        const auto backend = backendForScheme(target.scheme());
        return backend->nativeLocalPath(target).has_value();
    }

    Result<void> FileSystem::moveToRecycleBin(const Uri &target) {
        if (!canMoveToRecycleBin(target))
            return Error::make(ErrorCode::UnsupportedOperation,
                               "This item cannot be moved to the OS recycle bin");
        const auto path = backendForScheme(target.scheme())->nativeLocalPath(target);
        if (!path || path->empty() || path->lexically_normal() == path->root_path())
            return Error::make(ErrorCode::InvalidArgument, "Cannot recycle an empty path or filesystem root");
        return recycleService->recycle(*path);
    }
} // namespace kitfs
