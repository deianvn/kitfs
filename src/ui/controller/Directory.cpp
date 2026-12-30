#include "AsyncJob.hpp"

#include <algorithm>

namespace kitfs::ui {

    bool BrowserController::openPath(std::string_view uriOrPath) {
        auto parsed = Uri::parse(uriOrPath);
        if (!parsed) {
            setToast(StatusToast::Severity::Error, parsed.error().message);
            return false;
        }
        return openUri(*parsed);
    }

    bool BrowserController::openUri(const Uri& uri) {
        return openUriInternal(uri, std::nullopt);
    }

    bool BrowserController::openUriInternal(
        const Uri& uri,
        std::optional<DiscoveredServer> discoveredSrv
    ) {
        if (!uri.isValid()) {
            setToast(StatusToast::Severity::Error, "Invalid URI");
            return false;
        }
        if (isBusy()) {
            return false;
        }

        if (!asyncOpsEnabled) {
            auto listRes = fs.list(uri);
            return applyDirectoryListing(uri, listRes, discoveredSrv);
        }

        joinFinishedWorker();
        if (asyncWorker.joinable()) {
            // An abandoned slow network list is still unwinding in background; wait briefly or inform user
            setToast(StatusToast::Severity::Warning, "Previous network request still closing - try again in a moment");
            return false;
        }

        auto job = std::make_shared<AsyncJob>();
        job->kind = BusyOperationKind::OpeningFolder;
        job->targetUri = uri;
        job->discoveredServer = std::move(discoveredSrv);
        activeJob = job;

        BusyDialogState dlg;
        dlg.kind = BusyOperationKind::OpeningFolder;
        dlg.title = uri.isRemote() ? "OPENING REMOTE FOLDER..." : "OPENING FOLDER...";
        dlg.targetLabel = fs.displayPathForUri(uri);
        dlg.currentItem = uri.isRemote() ? "Connecting and listing files..." : "Reading directory...";
        dlg.determinate = false;
        dlg.cancellable = true;
        busyModal = std::move(dlg);
        pane = FocusPane::BusyModal;

        asyncWorker = std::thread([this, job]() {
            job->listResult.emplace(fs.list(job->targetUri));
            job->finished.store(true, std::memory_order_release);
        });
        return true;
    }

    bool BrowserController::applyDirectoryListing(
        const Uri& uri,
        const Result<std::vector<Entry>>& listRes,
        const std::optional<DiscoveredServer>& discoveredSrv
    ) {
        if (!listRes) {
            if (listRes.error().isAuthError()) {
                PendingOperation pending;
                pending.kind = PendingKind::Browse;
                pending.targetUri = uri;
                openCredentialsPrompt(uri, listRes.error(), std::move(pending));
                return false;
            }
            pane = FocusPane::FileList;
            setToast(StatusToast::Severity::Error, listRes.error().message);
            return false;
        }

        const bool sameDir = (!atSourcesRoot && currentDir == uri);
        const std::string previousFocusedUri = (sameDir && focusedRow()) ? focusedRow()->uri : std::string {};

        atSourcesRoot = false;
        atRecycleBin = false;
        currentDir = uri.withoutCredentials();
        if (!sameDir) {
            selectMode = false;
            selectedUris.clear();
        }
        pane = FocusPane::FileList;
        conflictModal.reset();
        deleteModal.reset();
        pendingDeletion.reset();

        unfilteredEntries = *listRes;
        filterRefreshPending = false;
        rebuildDirectoryRows(previousFocusedUri);
        if (callbacks.onDirectoryChanged)
            callbacks.onDirectoryChanged(currentDir);
        if (discoveredSrv.has_value() && callbacks.onDiscoveredServerOpened)
            callbacks.onDiscoveredServerOpened(*discoveredSrv);
        return true;
    }

    void BrowserController::appendNavigationRows() {
        if (browserMode == BrowserMode::SelectDirectory) {
            BrowserRow pickRow;
            pickRow.kind = BrowserRow::Kind::SelectCurrentDirectory;
            const std::string dirName = currentDir.filename().empty()
                ? currentDir.displayString()
                : currentDir.filename();
            pickRow.label = selectDirLabel + " (" + dirName + ")";
            pickRow.subtitle = currentDir.displayString();
            pickRow.uri = currentDir.toString(false);
            pickRow.protocol = currentDir.protocol();
            pickRow.selectable = false;
            rowList.push_back(std::move(pickRow));
        }

        // Add parent navigation row ("..") whenever we can go up to parent dir or back to Sources root
        const auto mount = fs.findMountForUri(currentDir);
        bool atMountRoot = false;
        if (mount.has_value()) {
            if (auto mountUri = Uri::parse(mount->rootUri); mountUri.ok())
                atMountRoot = (*mountUri == currentDir);
        }

        const bool hasMounts = !fs.mounts().empty() || autoDiscoveryEnabled;
        if (!currentDir.isRoot() || (atMountRoot && hasMounts) || (currentDir.isRoot() && hasMounts)) {
            BrowserRow upRow;
            upRow.kind = BrowserRow::Kind::ParentLink;
            upRow.label = "..";
            upRow.protocol = currentDir.protocol();
            upRow.selectable = false;
            if ((atMountRoot || currentDir.isRoot()) && hasMounts) {
                upRow.subtitle = "Back to Sources";
                upRow.uri = "";
            } else {
                const Uri parentUri = currentDir.parent();
                upRow.subtitle = parentUri.displayString();
                upRow.uri = parentUri.toString(false);
                upRow.entry.name = "..";
                upRow.entry.uri = upRow.uri;
                upRow.entry.type = EntryType::Directory;
            }
            rowList.push_back(std::move(upRow));
        }
    }

    void BrowserController::refreshVisibleRows() {
        closeContextMenu();
        filterRefreshPending = isBusy() || credsModal || conflictModal || deleteModal;
        if (filterRefreshPending || atSourcesRoot || !currentDir.isValid()) return;
        const std::string previous = focusedRow() ? focusedRow()->uri : std::string {};
        pane = FocusPane::FileList;
        rebuildDirectoryRows(previous);
    }

    void BrowserController::rebuildDirectoryRows(const std::string& previousFocusedUri) {
        rowList.clear();
        appendNavigationRows();
        for (const auto& entry : unfilteredEntries) {
            if (!entry.isDirectory() && (options.directoriesOnly || !options.filter.matches(entry.name))) continue;
            const bool isHiddenEntry = entry.hidden ||
                (!entry.name.empty() && entry.name.front() == '.') ||
                entry.name == "Thumbs.db" ||
                entry.name == "desktop.ini" ||
                entry.name == "$RECYCLE.BIN" ||
                entry.name == "System Volume Information";
            if (!showHidden && isHiddenEntry) {
                continue;
            }
            BrowserRow row;
            row.kind = BrowserRow::Kind::Entry;
            row.label = entry.name;
            row.uri = entry.uri;
            row.protocol = currentDir.protocol();
            row.entry = entry;
            if (entry.isDirectory()) {
                if (auto parsedEntry = Uri::parse(entry.uri); parsedEntry.ok()) {
                    row.isFavourite = fs.favourites().isFavourite(*parsedEntry);
                }
            }
            row.selectable = true;
            rowList.push_back(std::move(row));
        }

        if (!previousFocusedUri.empty()) {
            int restored = rowIndex;
            for (int i = 0; i < static_cast<int>(rowList.size()); ++i) {
                if (rowList[static_cast<std::size_t>(i)].uri == previousFocusedUri) {
                    restored = i;
                    break;
                }
            }
            rowIndex = restored;
        } else {
            rowIndex = 0;
            listScroll = 0;
        }

        clampScroll();
    }

    bool BrowserController::refresh() {
        if (atRecycleBin) return openRecycleBin();
        if (atSourcesRoot) {
            openSourcesRoot();
            return true;
        }
        return openUri(currentDir);
    }

    bool BrowserController::navigateUpOneLevel() {
        if (atRecycleBin) {
            openSourcesRoot();
            return true;
        }
        if (atSourcesRoot) {
            if (callbacks.onRequestClose)
                callbacks.onRequestClose();
            return false;
        }

        const auto mount = fs.findMountForUri(currentDir);
        if (mount.has_value()) {
            if (auto mountUri = Uri::parse(mount->rootUri); mountUri.ok() && *mountUri == currentDir) {
                if (!fs.mounts().empty()) {
                    openSourcesRoot();
                    return true;
                }
            }
        }

        if (currentDir.isRoot()) {
            if (!fs.mounts().empty() || autoDiscoveryEnabled) {
                openSourcesRoot();
                return true;
            }
            if (callbacks.onRequestClose)
                callbacks.onRequestClose();
            return false;
        }

        return openUri(currentDir.parent());
    }

    bool BrowserController::selectDirectoryUri(const Uri& dirUri) {
        if (!dirUri.isValid()) {
            setToast(StatusToast::Severity::Warning, "No valid folder selected");
            return false;
        }
        auto conn = fs.ensureConnected(dirUri);
        if (!conn) {
            if (conn.error().isAuthError()) {
                PendingOperation pending;
                pending.kind = PendingKind::SelectDirectory;
                pending.targetUri = dirUri;
                openCredentialsPrompt(dirUri, conn.error(), std::move(pending));
                return false;
            }
            setToast(StatusToast::Severity::Error, conn.error().message);
            return false;
        }
        if (callbacks.onSelectDirectory) {
            callbacks.onSelectDirectory(fs.resource(dirUri));
        } else {
            setToast(StatusToast::Severity::Success, "Selected folder: " + dirUri.displayString());
        }
        return true;
    }

    bool BrowserController::selectTargetDirectory() {
        if (atSourcesRoot) {
            const auto* row = focusedRow();
            if (row && (row->kind == BrowserRow::Kind::FavouriteFolder ||
                        row->kind == BrowserRow::Kind::MountRoot ||
                        row->kind == BrowserRow::Kind::DiscoveredServer)) {
                if (auto parsed = Uri::parse(row->uri); parsed.ok())
                    return selectDirectoryUri(*parsed);
            }
            setToast(StatusToast::Severity::Warning, "Open a source or directory first");
            return false;
        }

        const auto* row = focusedRow();
        if (row && row->kind == BrowserRow::Kind::SelectCurrentDirectory) {
            return selectDirectoryUri(currentDir);
        }
        if (auto target = previewPasteDestination(); target.has_value()) {
            return selectDirectoryUri(*target);
        }
        return selectDirectoryUri(currentDir);
    }

    bool BrowserController::requestOpenFile(const Uri& fileUri) {
        if (!options.filter.matches(fileUri.filename())) return false;
        if (!fileUri.isValid()) {
            setToast(StatusToast::Severity::Error, "Invalid file URI");
            return false;
        }
        auto conn = fs.ensureConnected(fileUri);
        if (!conn) {
            if (conn.error().isAuthError()) {
                PendingOperation pending;
                pending.kind = PendingKind::OpenFile;
                pending.targetUri = fileUri;
                openCredentialsPrompt(fileUri, conn.error(), std::move(pending));
                return false;
            }
            setToast(StatusToast::Severity::Error, conn.error().message);
            return false;
        }
        if (callbacks.onOpenFile) {
            callbacks.onOpenFile(fs.resource(fileUri));
        } else {
            setToast(StatusToast::Severity::Info, "Opened: " + fs.resource(fileUri).displayName() + " (" +
                     std::string(protocolBadge(fileUri.protocol())) + ")");
        }
        return true;
    }

} // namespace kitfs::ui
