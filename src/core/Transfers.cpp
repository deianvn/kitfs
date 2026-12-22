#include "kitfs/FileSystem.hpp"

#include <algorithm>
#include <array>

namespace kitfs {

    Uri FileSystem::resolvePasteDestination(
        const Uri& currentDirectory,
        const std::optional<Entry>& focusedEntry
    ) {
        if (focusedEntry.has_value() && !focusedEntry->uri.empty()) {
            if (auto parsed = Uri::parse(focusedEntry->uri); parsed.ok()) {
                if (focusedEntry->isDirectory())
                    return *parsed;
                return parsed->parent();
            }
        }
        return currentDirectory;
    }

    Result<std::vector<ConflictInfo>> FileSystem::detectConflicts(
        const std::vector<Uri>& sources,
        const Uri& destinationDirectory
    ) {
        std::vector<ConflictInfo> conflicts;
        for (const auto& src : sources) {
            const std::string name = src.filename();
            if (name.empty())
                continue;
            const Uri dst = destinationDirectory.child(name);
            auto dstStat = stat(dst);
            if (dstStat.ok()) {
                auto srcStat = stat(src);
                ConflictInfo info;
                info.sourceUri = src.toString(false);
                info.destinationUri = dst.toString(false);
                info.name = name;
                info.sourceIsDirectory = srcStat.ok() && srcStat->isDirectory();
                info.destinationIsDirectory = dstStat->isDirectory();
                conflicts.push_back(std::move(info));
            } else if (dstStat.error().code != ErrorCode::NotFound) {
                return dstStat.error();
            }
        }
        return conflicts;
    }

    Result<void> FileSystem::copySingleFile(
        const Uri& source,
        const Uri& destination,
        const TransferOptions& options,
        TransferProgress& progress
    ) {
        auto inRes = openRead(source);
        if (!inRes)
            return inRes.error();
        auto& in = *inRes;

        auto outRes = openWrite(destination, WriteMode::Truncate);
        if (!outRes)
            return outRes.error();
        auto& out = *outRes;

        progress.currentSourceUri = source.toString(false);
        progress.currentDestinationUri = destination.toString(false);
        progress.currentFileBytes = 0;
        progress.currentFileTotal = in->size().value_or(0);
        if (options.onProgress && !options.onProgress(progress))
            return Error::make(ErrorCode::Cancelled, "Transfer cancelled");

        const std::size_t bufSize = std::max<std::size_t>(4096, options.chunkSize);
        std::vector<std::uint8_t> buffer(bufSize);

        while (true) {
            auto r = in->read(buffer.data(), buffer.size());
            if (!r)
                return r.error();
            const std::size_t n = r.value();
            if (n == 0)
                break;

            auto w = out->writeAll(std::span<const std::uint8_t>(buffer.data(), n));
            if (!w)
                return w.error();

            progress.currentFileBytes += n;
            progress.bytesCompleted += n;

            if (options.onProgress && !options.onProgress(progress))
                return Error::make(ErrorCode::Cancelled, "Transfer cancelled");
        }

        if (auto closeRes = out->close(); !closeRes)
            return closeRes.error();

        ++progress.filesCompleted;
        if (options.onProgress && !options.onProgress(progress))
            return Error::make(ErrorCode::Cancelled, "Transfer cancelled");

        return Result<void>::success();
    }

    Result<void> FileSystem::copyNodeRecursive(
        const Uri& source,
        const Uri& destination,
        const TransferOptions& options,
        TransferProgress& progress,
        bool& fullyTransferred
    ) {
        fullyTransferred = true;

        if (source == destination) {
            return Error::make(
                ErrorCode::InvalidOperation,
                "Source and destination refer to the same path: " + source.displayString()
            );
        }
        if (source.isSameOrAncestorOf(destination)) {
            return Error::make(
                ErrorCode::InvalidOperation,
                "Cannot copy or move a directory into itself or a subdirectory"
            );
        }

        auto srcStat = stat(source);
        if (!srcStat)
            return srcStat.error();

        auto dstStat = stat(destination);
        const bool dstExists = dstStat.ok();
        if (!dstExists && dstStat.error().code != ErrorCode::NotFound)
            return dstStat.error();

        const bool sourceDir = srcStat->isDirectory();
        const bool destDir = dstExists && dstStat->isDirectory();
        const bool mergeFolders = sourceDir && destDir && options.conflictPolicy != ConflictPolicy::Overwrite;
        if (dstExists && options.conflictPolicy == ConflictPolicy::Fail) {
            const char* message = sourceDir
                ? (destDir ? "Destination directory already exists: " : "Destination exists as a file: ")
                : (destDir ? "Destination exists as a directory: " : "Destination file already exists: ");
            return Error::make(ErrorCode::AlreadyExists, message + destination.displayString());
        }
        if (dstExists && !mergeFolders && options.conflictPolicy == ConflictPolicy::MergeKeepExisting) {
            fullyTransferred = false;
            return Result<void>::success();
        }
        // Files replace files in place. Only incompatible types and replaced directories
        // need to be removed before the copy.
        if (dstExists && !mergeFolders && (sourceDir || destDir)) {
            if (auto removed = remove(destination, destDir); !removed) return removed.error();
        }
        if (!sourceDir) return copySingleFile(source, destination, options, progress);
        if (!mergeFolders) {
            if (auto created = mkdir(destination, true); !created) return created.error();
        }
        auto children = list(source);
        if (!children) return children.error();
        for (const auto& entry : *children) {
            auto child = Uri::parse(entry.uri);
            if (!child) return child.error();
            bool copied = false;
            auto result = copyNodeRecursive(*child, destination.child(entry.name), options, progress, copied);
            if (!result) return result.error();
            fullyTransferred &= copied;
        }
        return Result<void>::success();
    }

    Result<void> FileSystem::tallyTransferTotals(
        const Uri& source,
        TransferProgress& progress,
        const TransferOptions& options
    ) {
        if (options.onProgress && !options.onProgress(progress))
            return Error::make(ErrorCode::Cancelled, "Transfer cancelled");

        auto st = stat(source);
        if (!st)
            return st.error();

        if (st->isDirectory()) {
            auto children = list(source);
            if (!children)
                return children.error();
            for (const auto& entry : *children) {
                auto childUri = Uri::parse(entry.uri);
                if (!childUri) continue;
                if (entry.isDirectory()) {
                    if (auto r = tallyTransferTotals(*childUri, progress, options); !r)
                        return r.error();
                } else {
                    ++progress.totalFiles;
                    progress.totalBytes += entry.size;
                }
            }
        } else {
            ++progress.totalFiles;
            progress.totalBytes += st->size;
        }
        return Result<void>::success();
    }

    Result<void> FileSystem::copyItemWithProgress(
        const Uri& source,
        const Uri& destinationDirectory,
        const TransferOptions& options,
        TransferProgress& progress
    ) {
        if (isMountReadOnly(destinationDirectory))
            return Error::make(ErrorCode::PermissionDenied, "Destination mount is read-only");
        const std::string name = source.filename();
        if (name.empty())
            return Error::make(ErrorCode::InvalidOperation, "Cannot copy root directory directly");

        const Uri destination = destinationDirectory.child(name);
        bool fullyTransferred = true;
        return copyNodeRecursive(source, destination, options, progress, fullyTransferred);
    }

    Result<void> FileSystem::moveItemWithProgress(
        const Uri& source,
        const Uri& destinationDirectory,
        const TransferOptions& options,
        TransferProgress& progress
    ) {
        if (isMountReadOnly(source) || isMountReadOnly(destinationDirectory))
            return Error::make(ErrorCode::PermissionDenied, "Mount is read-only");

        const std::string name = source.filename();
        if (name.empty())
            return Error::make(ErrorCode::InvalidOperation, "Cannot move root directory directly");

        const Uri destination = destinationDirectory.child(name);
        if (source == destination)
            return Result<void>::success();

        if (source.isSameOrAncestorOf(destination)) {
            return Error::make(
                ErrorCode::InvalidOperation,
                "Cannot move a directory into itself or a subdirectory"
            );
        }

        // Fast path: same endpoint rename when destination doesn't exist or policy is Overwrite
        if (source.endpointKey() == destination.endpointKey()) {
            auto dstStat = stat(destination);
            const bool dstExists = dstStat.ok();
            if (!dstExists && dstStat.error().code != ErrorCode::NotFound)
                return dstStat.error();

            if (!dstExists) {
                auto rn = rename(source, destination);
                if (rn.ok()) {
                    ++progress.filesCompleted;
                    if (options.onProgress) (void)options.onProgress(progress);
                    return Result<void>::success();
                }
            } else if (options.conflictPolicy == ConflictPolicy::Fail) {
                return Error::make(
                    ErrorCode::AlreadyExists,
                    "Destination already exists: " + destination.displayString()
                );
            } else if (options.conflictPolicy == ConflictPolicy::Overwrite) {
                if (auto rm = remove(destination, dstStat->isDirectory()); !rm)
                    return rm.error();
                auto rn = rename(source, destination);
                if (rn.ok()) {
                    ++progress.filesCompleted;
                    if (options.onProgress) (void)options.onProgress(progress);
                    return Result<void>::success();
                }
            }
        }

        // Cross-protocol move or directory Merge move: copy recursively then clean up source
        bool fullyTransferred = true;
        auto cp = copyNodeRecursive(source, destination, options, progress, fullyTransferred);
        if (!cp)
            return cp.error();

        if (fullyTransferred) {
            return remove(source, true);
        }

        return Result<void>::success();
    }

    Result<void> FileSystem::copyItem(
        const Uri& source,
        const Uri& destinationDirectory,
        const TransferOptions& options
    ) {
        TransferProgress progress;
        if (options.onProgress) {
            if (auto t = tallyTransferTotals(source, progress, options); !t)
                return t.error();
            if (!options.onProgress(progress))
                return Error::make(ErrorCode::Cancelled, "Transfer cancelled");
        }
        return copyItemWithProgress(source, destinationDirectory, options, progress);
    }

    Result<void> FileSystem::moveItem(
        const Uri& source,
        const Uri& destinationDirectory,
        const TransferOptions& options
    ) {
        TransferProgress progress;
        if (options.onProgress) {
            if (auto t = tallyTransferTotals(source, progress, options); !t)
                return t.error();
            if (!options.onProgress(progress))
                return Error::make(ErrorCode::Cancelled, "Transfer cancelled");
        }
        return moveItemWithProgress(source, destinationDirectory, options, progress);
    }

    Result<void> FileSystem::copyItems(
        const std::vector<Uri>& sources,
        const Uri& destinationDirectory,
        const TransferOptions& options
    ) {
        TransferProgress progress;
        if (options.onProgress) {
            for (const auto& src : sources) {
                if (auto t = tallyTransferTotals(src, progress, options); !t)
                    return t.error();
            }
            if (!options.onProgress(progress))
                return Error::make(ErrorCode::Cancelled, "Transfer cancelled");
        }
        for (const auto& src : sources) {
            if (auto r = copyItemWithProgress(src, destinationDirectory, options, progress); !r)
                return r.error();
        }
        return Result<void>::success();
    }

    Result<void> FileSystem::moveItems(
        const std::vector<Uri>& sources,
        const Uri& destinationDirectory,
        const TransferOptions& options
    ) {
        TransferProgress progress;
        if (options.onProgress) {
            for (const auto& src : sources) {
                if (auto t = tallyTransferTotals(src, progress, options); !t)
                    return t.error();
            }
            if (!options.onProgress(progress))
                return Error::make(ErrorCode::Cancelled, "Transfer cancelled");
        }
        for (const auto& src : sources) {
            if (auto r = moveItemWithProgress(src, destinationDirectory, options, progress); !r)
                return r.error();
        }
        return Result<void>::success();
    }

} // namespace kitfs
