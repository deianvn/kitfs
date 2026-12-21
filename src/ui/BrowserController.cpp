#include "kitfs/ui/BrowserController.hpp"

#include <algorithm>
#include <cctype>

namespace kitfs::ui {

    namespace {

        Result<ArchiveCreateResult> createNamedZip(FileSystem& fs, const std::vector<Uri>& sources,
            const Uri& directory, const ArchiveCreateOptions& options) {
            const std::string base = sources.size() == 1 ? sources.front().filename() : "Archive";
            for (int suffix = 0; suffix < 10000; ++suffix) {
                const std::string name = base + (suffix ? " (" + std::to_string(suffix) + ")" : "") + ".zip";
                const auto output = fs.resource(directory).child(name);
                auto result = createZipArchive(fs, sources, output.uri(), options);
                if (!result && result.error().code == ErrorCode::AlreadyExists) continue;
                return result;
            }
            return Error::make(ErrorCode::AlreadyExists, "No available ZIP filename");
        }

        const std::vector<std::string>& lowerOsk() {
            static const std::vector<std::string> rows {
                "1234567890-_",
                "qwertyuiop@.",
                "asdfghjkl:/!",
                "zxcvbnm#$%^&"
            };
            return rows;
        }

        const std::vector<std::string>& upperOsk() {
            static const std::vector<std::string> rows {
                "1234567890+=",
                "QWERTYUIOP@.",
                "ASDFGHJKL:?*",
                "ZXCVBNM~()[]"
            };
            return rows;
        }

    } // namespace

    struct BrowserController::AsyncJob {
        BusyOperationKind kind { BusyOperationKind::OpeningFolder };
        Uri targetUri;
        Uri pasteDestDir;
        std::vector<Uri> pasteSources;
        bool pasteIsCut { false };
        ConflictPolicy pastePolicy { ConflictPolicy::Fail };
        std::optional<DiscoveredServer> discoveredServer;

        std::atomic<bool> cancelRequested { false };
        std::atomic<bool> finished { false };
        std::atomic<bool> abandoned { false };

        mutable std::mutex progressMutex;
        TransferProgress progress;
        ExtractMode extractMode { ExtractMode::Here };
        ArchiveExtractProgress extractProgress;

        std::optional<Result<std::vector<Entry>>> listResult;
        std::optional<Result<std::vector<ConflictInfo>>> conflictResult;
        std::optional<Result<void>> transferResult;
        std::optional<Result<ArchiveExtractResult>> extractResult;
        std::optional<Result<ArchiveCreateResult>> createResult;
    };

    BrowserController::BrowserController(FileSystem& fileSystem, BrowserOptions browserOptions)
        : fs(fileSystem), options(std::move(browserOptions)) {
        auto custom = std::move(options.customActions);
        setCustomActions(std::move(custom));
        rebuildSourcesRows(false);
    }

    BrowserController::~BrowserController() {
        if (activeJob) {
            activeJob->cancelRequested.store(true, std::memory_order_release);
            activeJob->abandoned.store(true, std::memory_order_release);
        }
        if (asyncWorker.joinable()) {
            asyncWorker.join();
        }
    }

    void BrowserController::setCallbacks(BrowserCallbacks cb) {
        callbacks = std::move(cb);
        if (atSourcesRoot) {
            openSourcesRoot();
        }
    }

    void BrowserController::setMode(BrowserMode mode) {
        if (browserMode == mode)
            return;
        browserMode = mode;
        if (!atSourcesRoot && currentDir.isValid()) {
            refresh();
        }
    }

    void BrowserController::setHeaderTitle(std::string title) {
        titleText = title.empty() ? "KITFS" : std::move(title);
    }

    void BrowserController::setSelectDirectoryLabel(std::string label) {
        selectDirLabel = label.empty() ? "Select This Folder" : std::move(label);
        if (browserMode == BrowserMode::SelectDirectory && !atSourcesRoot && currentDir.isValid()) {
            refresh();
        }
    }

    void BrowserController::setAddSourceLabel(std::string label) {
        addSourceLabelText = label.empty()
            ? "Add Network / Storage Source (SMB / FTP / WebDAV)"
            : std::move(label);
        if (atSourcesRoot && callbacks.onRequestAddSource) {
            rebuildSourcesRows(true);
        }
    }

    void BrowserController::setAutoDiscoveryEnabled(bool enabled) {
        if (autoDiscoveryEnabled == enabled)
            return;
        autoDiscoveryEnabled = enabled;
        if (atSourcesRoot) {
            if (autoDiscoveryEnabled && !fs.discovery().hasCompletedScan() && !fs.discovery().isScanning()) {
                fs.discovery().startScanAsync();
            }
            rebuildSourcesRows(true);
        }
    }

    void BrowserController::setShowHiddenFiles(bool show) {
        if (showHidden == show)
            return;
        showHidden = show;
        if (!atSourcesRoot && currentDir.isValid()) {
            refresh();
        }
    }

    void BrowserController::setAsyncOperationsEnabled(bool enabled) {
        asyncOpsEnabled = enabled;
    }

    void BrowserController::joinFinishedWorker() {
        if (asyncWorker.joinable()) {
            if (!activeJob || activeJob->finished.load(std::memory_order_acquire)) {
                asyncWorker.join();
                activeJob.reset();
            }
        }
    }

    void BrowserController::cancelBusyOperation() {
        if (!busyModal || !activeJob) {
            busyModal.reset();
            if (pane == FocusPane::BusyModal) pane = FocusPane::FileList;
            return;
        }
        activeJob->cancelRequested.store(true, std::memory_order_release);
        busyModal->cancelRequested = true;
        busyModal->currentItem = "Cancelling...";

        // For folder open / conflict check (which may block inside a slow remote socket call),
        // let the user immediately regain control by detaching the stale read result cleanly.
        if (activeJob->kind == BusyOperationKind::OpeningFolder ||
            activeJob->kind == BusyOperationKind::CheckingConflicts) {
            activeJob->abandoned.store(true, std::memory_order_release);
            busyModal.reset();
            pane = FocusPane::FileList;
            setToast(StatusToast::Severity::Info, "Operation cancelled");
        }
    }

    void BrowserController::triggerNetworkScan() {
        if (!autoDiscoveryEnabled)
            autoDiscoveryEnabled = true;
        if (fs.discovery().startScanAsync()) {
            setToast(StatusToast::Severity::Info, "Scanning local network for SMB, WebDAV, and FTP servers...", 2.5f);
        } else {
            setToast(StatusToast::Severity::Info, "Network scan already in progress...", 2.0f);
        }
        if (atSourcesRoot) {
            rebuildSourcesRows(true);
        }
    }

    bool BrowserController::forgetSavedCredentialsForFocused() {
        const auto* row = focusedRow();
        if (!row || row->uri.empty())
            return false;
        auto parsed = Uri::parse(row->uri);
        if (!parsed || !parsed->isRemote())
            return false;
        if (!fs.credentials().hasSavedCredentialsForUri(*parsed))
            return false;
        fs.credentials().removeForUri(*parsed);
        fs.disconnect(*parsed);
        setToast(StatusToast::Severity::Info, "Cleared saved credentials for " + row->label);
        if (atSourcesRoot) {
            rebuildSourcesRows(true);
        }
        return true;
    }

    void BrowserController::setVisibleRowCount(int count) {
        visibleRows = std::max(1, count);
        clampScroll();
    }

    const std::vector<std::string>& BrowserController::oskRows(bool upper) {
        return upper ? upperOsk() : lowerOsk();
    }

    std::string_view BrowserController::actionLabel(ActionKind action) noexcept {
        switch (action) {
            case ActionKind::Copy: return "Copy";
            case ActionKind::Cut: return "Cut";
            case ActionKind::Paste: return "Paste";
            case ActionKind::Select: return "Select";
            case ActionKind::Favourite: return "Favourite";
            case ActionKind::CopyPath: return "Copy Path";
            case ActionKind::Extract: return "Extract";
            case ActionKind::ExtractAutoSubfolder: return "Extract (Auto)";
            case ActionKind::OpenWith: return "Open With";
            case ActionKind::Run: return "Run / Install";
            case ActionKind::CreateZip: return "Compress to ZIP";
            default: return "";
        }
    }

    bool BrowserController::isFocusedRowFile() const noexcept {
        if (atSourcesRoot)
            return false;
        const auto* row = focusedRow();
        return row != nullptr &&
            row->kind == BrowserRow::Kind::Entry &&
            !row->entry.isDirectory();
    }

    bool BrowserController::isFocusedRowArchive() const noexcept {
        if (!isFocusedRowFile())
            return false;
        const auto* row = focusedRow();
        return isSupportedArchiveName(row->entry.name.empty() ? row->label : row->entry.name);
    }

    std::vector<ActionKind> BrowserController::visibleActions() const {
        std::vector<ActionKind> actions;
        actions.reserve(9);
        for (std::size_t i = 0; i < options.customActions.size(); ++i)
            if (customActionVisible(options.customActions[i]))
                actions.push_back(static_cast<ActionKind>(static_cast<int>(ActionKind::Custom) + static_cast<int>(i)));
        if (hasAction(options.actions, Actions::ARCHIVE) && isFocusedRowArchive()) {
            actions.push_back(ActionKind::Extract);
            actions.push_back(ActionKind::ExtractAutoSubfolder);
        }
        if (hasAction(options.actions, Actions::OPEN_WITH) && callbacks.onOpenWith && isFocusedRowFile()) {
            actions.push_back(ActionKind::OpenWith);
        }
        if (isActionEnabled(ActionKind::Run)) actions.push_back(ActionKind::Run);
        for (const auto action : {ActionKind::Copy, ActionKind::Cut, ActionKind::Paste, ActionKind::Select,
                                  ActionKind::Favourite, ActionKind::CopyPath})
            if (allowsAction(action)) actions.push_back(action);
        if (isActionEnabled(ActionKind::CreateZip)) actions.push_back(ActionKind::CreateZip);
        return actions;
    }

    std::string BrowserController::currentMountLabel() const {
        if (atSourcesRoot)
            return "Sources";
        if (auto m = fs.findMountForUri(currentDir); m.has_value())
            return m->label;
        return std::string(protocolBadge(currentDir.protocol()));
    }

    const BrowserRow* BrowserController::focusedRow() const noexcept {
        if (rowList.empty() || rowIndex < 0 || rowIndex >= static_cast<int>(rowList.size()))
            return nullptr;
        return &rowList[static_cast<std::size_t>(rowIndex)];
    }

    bool BrowserController::isUriSelected(const std::string& uri) const {
        return selectedUris.find(uri) != selectedUris.end();
    }

    bool BrowserController::isUriInCutClipboard(const std::string& uri) const {
        if (clip.mode != ClipboardMode::Cut)
            return false;
        for (const auto& item : clip.items) {
            if (item.toString(false) == uri)
                return true;
        }
        return false;
    }

    void BrowserController::setToast(StatusToast::Severity severity, std::string message, float seconds) {
        statusToast = StatusToast { severity, std::move(message), seconds };
    }

    void BrowserController::clampScroll() {
        const int total = static_cast<int>(rowList.size());
        if (total == 0) {
            rowIndex = 0;
            listScroll = 0;
            return;
        }
        rowIndex = std::clamp(rowIndex, 0, total - 1);
        if (rowIndex < listScroll)
            listScroll = rowIndex;
        if (rowIndex >= listScroll + visibleRows)
            listScroll = rowIndex - visibleRows + 1;
        const int maxScroll = std::max(0, total - visibleRows);
        listScroll = std::clamp(listScroll, 0, maxScroll);
    }

    void BrowserController::rebuildSourcesRows(bool preserveFocus) {
        std::string previousKey;
        BrowserRow::Kind previousKind = BrowserRow::Kind::MountRoot;
        if (preserveFocus && focusedRow()) {
            previousKind = focusedRow()->kind;
            previousKey = !focusedRow()->uri.empty() ? focusedRow()->uri : focusedRow()->label;
        }

        rowList.clear();
        std::unordered_set<std::string> mountedUris;

        // 1. User-pinned Favourite Folders right at the top of Page 1!
        for (const auto& fav : fs.favourites().list()) {
            BrowserRow row;
            row.kind = BrowserRow::Kind::FavouriteFolder;
            row.label = fav.label;
            row.uri = fav.uri;
            row.mountId = fav.id;
            row.protocol = fav.protocol;
            row.isFavourite = true;
            if (auto parsed = Uri::parse(fav.uri); parsed.ok()) {
                row.protocol = parsed->protocol();
                row.subtitle = fs.displayPathForUri(*parsed);
                if (parsed->isRemote()) {
                    row.hasSavedCredentials = fs.credentials().hasSavedCredentialsForUri(*parsed);
                    if (row.hasSavedCredentials) {
                        row.subtitle += "  [Saved Login]";
                    }
                }
            } else {
                row.subtitle = fav.uri;
            }
            row.selectable = false;
            rowList.push_back(std::move(row));
        }

        // 2. Configured Storage Mounts
        for (const auto& mount : fs.mounts()) {
            BrowserRow row;
            row.kind = BrowserRow::Kind::MountRoot;
            row.label = mount.label;
            row.uri = mount.rootUri;
            row.mountId = mount.id;
            if (auto parsed = Uri::parse(mount.rootUri); parsed.ok()) {
                row.protocol = parsed->protocol();
                row.subtitle = fs.displayPathForUri(*parsed);
                if (parsed->isRemote()) {
                    row.hasSavedCredentials = fs.credentials().hasSavedCredentialsForUri(*parsed);
                    if (row.hasSavedCredentials) {
                        row.subtitle += "  [Saved Login]";
                    }
                }
                mountedUris.insert(parsed->toString(false));
            } else {
                row.subtitle = mount.rootUri;
                mountedUris.insert(mount.rootUri);
            }
            row.selectable = false;
            rowList.push_back(std::move(row));
        }

        if (autoDiscoveryEnabled) {
            const auto discovered = fs.discovery().servers();
            for (const auto& srv : discovered) {
                const std::string srvUri = srv.rootUri();
                if (srvUri.empty()) continue;
                auto parsed = Uri::parse(srvUri);
                if (!parsed) continue;
                const std::string canonical = parsed->toString(false);
                if (mountedUris.count(canonical) > 0) continue;

                BrowserRow row;
                row.kind = BrowserRow::Kind::DiscoveredServer;
                row.label = srv.name;
                row.uri = canonical;
                row.protocol = srv.protocol;
                row.discoveredServer = srv;
                row.hasSavedCredentials = fs.credentials().hasSavedCredentialsForUri(*parsed);
                row.subtitle = "Auto-discovered (" + srv.source + ") - " + srv.displayAddress();
                if (row.hasSavedCredentials) {
                    row.subtitle += "  [Saved Login]";
                }
                row.selectable = false;
                rowList.push_back(std::move(row));
            }

            BrowserRow scanRow;
            scanRow.kind = BrowserRow::Kind::ScanNetworkAction;
            const bool scanning = fs.discovery().isScanning();
            if (scanning) {
                scanRow.label = discovered.empty()
                    ? "Scanning Local Network..."
                    : ("Scanning Local Network... (" + std::to_string(discovered.size()) + " found)");
            } else {
                scanRow.label = "Scan Local Network (Auto-List Servers)";
            }
            if (scanning) {
                scanRow.subtitle = "Checking Bonjour/mDNS and LAN subnet for SMB, WebDAV, and FTP...";
            } else if (!discovered.empty()) {
                scanRow.subtitle = std::to_string(discovered.size()) +
                    " server(s) found automatically - press OK to refresh";
            } else if (fs.discovery().hasCompletedScan()) {
                scanRow.subtitle = "0 LAN servers found - press OK to rescan or use + Add Source";
            } else {
                scanRow.subtitle = "Discover SMB, WebDAV, and FTP servers without typing IP/port";
            }
            scanRow.protocol = Protocol::Unknown;
            scanRow.selectable = false;
            rowList.push_back(std::move(scanRow));
        }

        if (callbacks.onRequestAddSource) {
            BrowserRow addRow;
            addRow.kind = BrowserRow::Kind::AddSourceAction;
            addRow.label = addSourceLabelText;
            addRow.subtitle = "Register SMB, FTP, WebDAV, or Local mount manually";
            addRow.protocol = Protocol::Unknown;
            addRow.selectable = false;
            rowList.push_back(std::move(addRow));
        }

        lastDiscoveryRevision = fs.discovery().revision();
        lastDiscoveryScanning = fs.discovery().isScanning();

        if (preserveFocus && !previousKey.empty()) {
            int restored = rowIndex;
            for (int i = 0; i < static_cast<int>(rowList.size()); ++i) {
                const auto& r = rowList[static_cast<std::size_t>(i)];
                const std::string key = !r.uri.empty() ? r.uri : r.label;
                if (r.kind == previousKind && key == previousKey) {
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

    void BrowserController::openSourcesRoot() {
        atSourcesRoot = true;
        currentDir = Uri {};
        selectMode = false;
        selectedUris.clear();
        pane = FocusPane::FileList;
        contextMenuModal.reset();
        conflictModal.reset();

        if (autoDiscoveryEnabled && !fs.discovery().hasCompletedScan() && !fs.discovery().isScanning()) {
            fs.discovery().startScanAsync();
        }
        rebuildSourcesRows(false);
    }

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
        currentDir = uri.withoutCredentials();
        if (!sameDir) {
            selectMode = false;
            selectedUris.clear();
        }
        pane = FocusPane::FileList;
        conflictModal.reset();

        rowList.clear();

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

        unfilteredEntries = *listRes;
        filterRefreshPending = false;
        for (const auto& entry : *listRes) {
            if (!entry.isDirectory() && !options.filter.matches(entry.name)) continue;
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

        if (sameDir && !previousFocusedUri.empty()) {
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
        if (callbacks.onDirectoryChanged)
            callbacks.onDirectoryChanged(currentDir);
        if (discoveredSrv.has_value() && callbacks.onDiscoveredServerOpened)
            callbacks.onDiscoveredServerOpened(*discoveredSrv);
        return true;
    }

    bool BrowserController::refresh() {
        if (atSourcesRoot) {
            openSourcesRoot();
            return true;
        }
        return openUri(currentDir);
    }

    bool BrowserController::isActionEnabled(ActionKind action) const {
        if (!allowsAction(action)) return false;
        if (const auto* custom = customAction(action)) {
            if (!customActionVisible(*custom)) return false;
            return !custom->isEnabled || custom->isEnabled(fs.resource(*Uri::parse(focusedRow()->uri)));
        }
        if (atSourcesRoot) {
            if (action == ActionKind::Favourite)
                return previewFavouriteTarget().has_value();
            if (action == ActionKind::CopyPath)
                return previewCopyPathTarget().has_value();
            return false;
        }

        switch (action) {
            case ActionKind::Copy:
            case ActionKind::Cut: {
                if (!selectedUris.empty())
                    return true;
                const auto* row = focusedRow();
                return row != nullptr && row->selectable;
            }
            case ActionKind::Paste:
                return !clip.empty() && previewPasteDestination().has_value();
            case ActionKind::Select: {
                if (selectMode)
                    return true;
                // Enabled whenever directory has at least one selectable entry
                for (const auto& r : rowList) {
                    if (r.selectable)
                        return true;
                }
                return false;
            }
            case ActionKind::Favourite:
                return previewFavouriteTarget().has_value();
            case ActionKind::CopyPath:
                return previewCopyPathTarget().has_value();
            case ActionKind::Extract:
            case ActionKind::ExtractAutoSubfolder:
                return currentDir.isValid() && isFocusedRowArchive();
            case ActionKind::OpenWith:
                return static_cast<bool>(callbacks.onOpenWith) && isFocusedRowFile();
            case ActionKind::Run: {
                if (!callbacks.onRun || !callbacks.canRun || !isFocusedRowFile()) return false;
                const auto uri = Uri::parse(focusedRow()->uri);
                return uri && callbacks.canRun(fs.resource(*uri));
            }
            case ActionKind::CreateZip:
                return !gatherActionTargets().empty();
            default:
                return false;
        }
    }

    std::optional<std::string> BrowserController::previewCopyPathTarget() const {
        auto formatUriPath = [](const Uri& u) -> std::string {
            if (auto local = u.toLocalPath(); local.has_value()) {
                return local->string();
            }
            return u.withoutCredentials().toString(false);
        };

        if (atSourcesRoot) {
            const auto* row = focusedRow();
            if (row && !row->uri.empty()) {
                if (auto parsed = Uri::parse(row->uri); parsed.ok()) {
                    return formatUriPath(*parsed);
                }
            }
            return std::nullopt;
        }

        if (!currentDir.isValid())
            return std::nullopt;

        const auto* row = focusedRow();
        if (row && row->kind == BrowserRow::Kind::Entry && !row->uri.empty()) {
            if (auto parsed = Uri::parse(row->uri); parsed.ok()) {
                return formatUriPath(*parsed);
            }
        }
        return formatUriPath(currentDir);
    }

    bool BrowserController::copyFocusedPath() {
        if (!allowsAction(ActionKind::CopyPath)) return false;
        auto target = previewCopyPathTarget();
        if (!target.has_value() || target->empty()) {
            setToast(StatusToast::Severity::Warning, "No path available to copy");
            return false;
        }
        lastCopiedPathText = *target;
        if (callbacks.onCopyPathToClipboard) {
            (void)callbacks.onCopyPathToClipboard(lastCopiedPathText);
        }
        setToast(StatusToast::Severity::Success, "Copied path: " + lastCopiedPathText);
        return true;
    }

    std::optional<Uri> BrowserController::previewFavouriteTarget() const {
        if (atSourcesRoot) {
            const auto* row = focusedRow();
            if (row && (row->kind == BrowserRow::Kind::FavouriteFolder ||
                        row->kind == BrowserRow::Kind::MountRoot ||
                        row->kind == BrowserRow::Kind::DiscoveredServer)) {
                if (auto parsed = Uri::parse(row->uri); parsed.ok()) {
                    return parsed->withoutCredentials();
                }
            }
            return std::nullopt;
        }
        if (!currentDir.isValid())
            return std::nullopt;
        const auto* row = focusedRow();
        if (row && row->kind == BrowserRow::Kind::Entry && row->entry.isDirectory()) {
            if (auto parsed = Uri::parse(row->uri); parsed.ok()) {
                return parsed->withoutCredentials();
            }
        }
        return currentDir.withoutCredentials();
    }

    bool BrowserController::isFavouriteTargetSaved() const {
        auto target = previewFavouriteTarget();
        return target.has_value() && fs.favourites().isFavourite(*target);
    }

    bool BrowserController::toggleFavouriteTarget() {
        if (!allowsAction(ActionKind::Favourite)) return false;
        auto target = previewFavouriteTarget();
        if (!target.has_value()) {
            setToast(StatusToast::Severity::Warning, "No folder available to favourite");
            return false;
        }

        std::string label = decodeFilenameToUtf8(
            target->filename(),
            fs.effectiveFilenameEncodingForUri(*target)
        );
        if (label.empty() && target->isRemote() && !target->host().empty()) {
            label = target->host();
        }
        auto res = fs.favourites().toggle(*target, label);
        if (!res) {
            setToast(StatusToast::Severity::Error, res.error().message);
            return false;
        }

        const bool nowFav = *res;
        const std::string displayName = label.empty() ? fs.displayPathForUri(*target) : label;
        if (nowFav) {
            setToast(StatusToast::Severity::Success, "Added to Favourites (Page 1): " + displayName);
        } else {
            setToast(StatusToast::Severity::Info, "Removed from Favourites: " + displayName);
        }

        if (atSourcesRoot) {
            rebuildSourcesRows(true);
        } else {
            const std::string canonical = target->toString(false);
            for (auto& r : rowList) {
                if (r.kind == BrowserRow::Kind::Entry && r.entry.isDirectory() && r.uri == canonical) {
                    r.isFavourite = nowFav;
                }
            }
        }
        return nowFav;
    }

    std::optional<Uri> BrowserController::previewPasteDestination() const {
        if (atSourcesRoot || !currentDir.isValid())
            return std::nullopt;

        const auto* row = focusedRow();
        if (!row)
            return currentDir;

        if (row->kind == BrowserRow::Kind::Entry) {
            return FileSystem::resolvePasteDestination(currentDir, row->entry);
        }
        return currentDir;
    }

    std::vector<Uri> BrowserController::gatherActionTargets() const {
        std::vector<Uri> targets;
        if (!selectedUris.empty()) {
            // Preserve deterministic row order for multi-selected items
            for (const auto& row : rowList) {
                if (row.selectable && selectedUris.find(row.uri) != selectedUris.end()) {
                    if (auto parsed = Uri::parse(row.uri); parsed.ok())
                        targets.push_back(std::move(*parsed));
                }
            }
            // Also include any selected URI from outside current filter if present
            for (const auto& uriStr : selectedUris) {
                bool alreadyAdded = false;
                for (const auto& t : targets) {
                    if (t.toString(false) == uriStr) {
                        alreadyAdded = true;
                        break;
                    }
                }
                if (!alreadyAdded) {
                    if (auto parsed = Uri::parse(uriStr); parsed.ok())
                        targets.push_back(std::move(*parsed));
                }
            }
            return targets;
        }

        if (const auto* row = focusedRow(); row && row->selectable) {
            if (auto parsed = Uri::parse(row->uri); parsed.ok())
                targets.push_back(std::move(*parsed));
        }
        return targets;
    }

    void BrowserController::enterActionsRail() {
        if (atSourcesRoot)
            return;
        const auto actions = visibleActions();
        if (actions.empty()) return;
        pane = FocusPane::ActionsRail;
        actionFocus = actions.front();
        for (const auto action : actions)
            if (isActionEnabled(action)) { actionFocus = action; break; }
    }

    bool BrowserController::navigateUpOneLevel() {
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
        }
        return true;
    }

    void BrowserController::handleCommand(NavCommand cmd) {
        if (pane == FocusPane::BusyModal) {
            // While opening a slow folder or copying/moving files, block all other UI actions;
            // only Back / Confirm cancels cleanly.
            if (cmd == NavCommand::Back || cmd == NavCommand::Confirm) {
                cancelBusyOperation();
            }
            return;
        }
        if (pane == FocusPane::CredentialsModal) {
            handleCredentialsCommand(cmd);
            return;
        }
        if (pane == FocusPane::ConflictModal) {
            handleConflictCommand(cmd);
            return;
        }
        if (pane == FocusPane::ContextMenu) {
            handleContextMenuCommand(cmd);
            return;
        }

        if (pane == FocusPane::FileList) {
            switch (cmd) {
                case NavCommand::Up:
                    if (!rowList.empty()) {
                        rowIndex = std::max(0, rowIndex - 1);
                        clampScroll();
                    }
                    break;
                case NavCommand::Down:
                    if (!rowList.empty()) {
                        rowIndex = std::min(static_cast<int>(rowList.size()) - 1, rowIndex + 1);
                        clampScroll();
                    }
                    break;
                case NavCommand::Right:
                    // Navigation always goes Right for Actions!
                    enterActionsRail();
                    break;
                case NavCommand::Left:
                    // File list navigation is strictly Up/Down; Left stays safely in FileList.
                    break;
                case NavCommand::Confirm: {
                    const auto* row = focusedRow();
                    if (!row)
                        break;

                    if (selectMode) {
                        if (row->selectable) {
                            if (selectedUris.find(row->uri) != selectedUris.end())
                                selectedUris.erase(row->uri);
                            else
                                selectedUris.insert(row->uri);
                        }
                        break;
                    }

                    if (row->kind == BrowserRow::Kind::FavouriteFolder ||
                        row->kind == BrowserRow::Kind::MountRoot) {
                        openPath(row->uri);
                    } else if (row->kind == BrowserRow::Kind::DiscoveredServer) {
                        if (auto parsed = Uri::parse(row->uri); parsed.ok()) {
                            (void)openUriInternal(*parsed, row->discoveredServer);
                        }
                    } else if (row->kind == BrowserRow::Kind::ScanNetworkAction) {
                        triggerNetworkScan();
                    } else if (row->kind == BrowserRow::Kind::AddSourceAction) {
                        if (callbacks.onRequestAddSource) {
                            callbacks.onRequestAddSource();
                        }
                    } else if (row->kind == BrowserRow::Kind::SelectCurrentDirectory) {
                        selectDirectoryUri(currentDir);
                    } else if (row->kind == BrowserRow::Kind::ParentLink) {
                        if (row->uri.empty())
                            openSourcesRoot();
                        else
                            openPath(row->uri);
                    } else if (row->kind == BrowserRow::Kind::Entry) {
                        if (row->entry.isDirectory()) {
                            openPath(row->uri);
                        } else if (browserMode == BrowserMode::SelectDirectory) {
                            setToast(
                                StatusToast::Severity::Info,
                                "Choose '" + selectDirLabel + "' at top or open a subfolder"
                            );
                        } else {
                            auto parsed = Uri::parse(row->uri);
                            if (parsed) {
                                // Ensure connection/credentials are valid before handing Resource to host app
                                auto conn = fs.ensureConnected(*parsed);
                                if (!conn && conn.error().isAuthError()) {
                                    PendingOperation pending;
                                    pending.kind = PendingKind::OpenFile;
                                    pending.targetUri = *parsed;
                                    openCredentialsPrompt(*parsed, conn.error(), std::move(pending));
                                    break;
                                }
                                if (callbacks.onOpenFile) {
                                    callbacks.onOpenFile(fs.resource(*parsed));
                                } else {
                                    setToast(
                                        StatusToast::Severity::Info,
                                        "Opened: " + row->label + " (" +
                                            std::string(protocolBadge(parsed->protocol())) + ")"
                                    );
                                }
                            }
                        }
                    }
                    break;
                }
                case NavCommand::Back:
                    if (selectMode) {
                        selectMode = false;
                        selectedUris.clear();
                        setToast(StatusToast::Severity::Info, "Selection cleared");
                    } else {
                        navigateUpOneLevel();
                    }
                    break;
            }
            return;
        }

        // ActionsRail
        const auto actions = visibleActions();
        auto currentActionIdx = [&]() -> int {
            for (int i = 0; i < static_cast<int>(actions.size()); ++i) {
                if (actions[static_cast<std::size_t>(i)] == actionFocus)
                    return i;
            }
            return 0;
        };
        switch (cmd) {
            case NavCommand::Up: {
                if (!actions.empty()) {
                    const int n = static_cast<int>(actions.size());
                    const int idx = (currentActionIdx() + n - 1) % n;
                    actionFocus = actions[static_cast<std::size_t>(idx)];
                }
                break;
            }
            case NavCommand::Down:
            case NavCommand::Right: {
                // Both Down and Right cycle smoothly through the visible actions
                if (!actions.empty()) {
                    const int n = static_cast<int>(actions.size());
                    const int idx = (currentActionIdx() + 1) % n;
                    actionFocus = actions[static_cast<std::size_t>(idx)];
                }
                break;
            }
            case NavCommand::Left:
            case NavCommand::Back:
                pane = FocusPane::FileList;
                break;
            case NavCommand::Confirm:
                executeFocusedAction();
                break;
        }
    }

    void BrowserController::executeFocusedAction() {
        if (!isActionEnabled(actionFocus)) return;
        if (const auto* custom = customAction(actionFocus)) {
            (void)activateCustomAction(custom->id);
            return;
        }
        switch (actionFocus) {
            case ActionKind::Copy:
                executeCopyOrCut(false);
                break;
            case ActionKind::Cut:
                executeCopyOrCut(true);
                break;
            case ActionKind::Paste:
                beginPaste();
                break;
            case ActionKind::Select:
                if (!isActionEnabled(ActionKind::Select)) {
                    setToast(StatusToast::Severity::Warning, "No files to select in this directory");
                    break;
                }
                if (selectMode) {
                    selectMode = false;
                    selectedUris.clear();
                    setToast(StatusToast::Severity::Info, "Multi-select mode OFF");
                } else {
                    selectMode = true;
                    selectedUris.clear();
                    setToast(StatusToast::Severity::Info, "Select mode: click items to toggle selection");
                }
                pane = FocusPane::FileList;
                break;
            case ActionKind::Favourite:
                toggleFavouriteTarget();
                pane = FocusPane::FileList;
                break;
            case ActionKind::CopyPath:
                copyFocusedPath();
                pane = FocusPane::FileList;
                break;
            case ActionKind::Extract:
                (void)extractFocusedArchive(ExtractMode::Here);
                break;
            case ActionKind::ExtractAutoSubfolder:
                (void)extractFocusedArchive(ExtractMode::AutoSubfolder);
                break;
            case ActionKind::OpenWith:
                (void)openWithFocusedFile();
                break;
            case ActionKind::Run:
                if (auto uri = Uri::parse(focusedRow()->uri); uri) (void)invokeFileAction(PendingKind::Run, *uri);
                break;
            case ActionKind::CreateZip:
                beginCreateZip(gatherActionTargets(), currentDir);
                break;
            default:
                break;
        }
    }

    void BrowserController::executeCopyOrCut(bool isCut) {
        auto targets = gatherActionTargets();
        if (targets.empty()) {
            setToast(StatusToast::Severity::Warning, "Nothing selectable focused");
            return;
        }

        clip.mode = isCut ? ClipboardMode::Cut : ClipboardMode::Copy;
        clip.items = std::move(targets);
        selectMode = false;
        selectedUris.clear();
        pane = FocusPane::FileList;

        const std::string verb = isCut ? "Cut " : "Copied ";
        if (clip.items.size() == 1) {
            setToast(StatusToast::Severity::Success, verb + clip.items.front().filename());
        } else {
            setToast(
                StatusToast::Severity::Success,
                verb + std::to_string(clip.items.size()) + " items"
            );
        }
    }

    void BrowserController::presentConflictDialog(
        const Uri& destDir,
        std::vector<ConflictInfo> conflicts,
        bool isCut
    ) {
        ConflictDialogState dlg;
        dlg.destinationDirectory = destDir;
        dlg.conflicts = std::move(conflicts);
        dlg.isCutOperation = isCut;

        bool hasDirConflict = false;
        for (const auto& c : dlg.conflicts) {
            if (c.sourceIsDirectory || c.destinationIsDirectory) {
                hasDirConflict = true;
                break;
            }
        }

        if (hasDirConflict) {
            dlg.choices.push_back({
                "Merge (Keep Existing)",
                "Merge folders; keep existing colliding files",
                ConflictPolicy::MergeKeepExisting
            });
            dlg.choices.push_back({
                "Merge (Overwrite Files)",
                "Merge folders; overwrite colliding files",
                ConflictPolicy::MergeOverwrite
            });
            dlg.choices.push_back({
                "Overwrite (Replace All)",
                "Replace existing folder/file completely",
                ConflictPolicy::Overwrite
            });
            dlg.choices.push_back({
                "Cancel",
                "Abort paste without changing files",
                std::nullopt
            });
        } else {
            dlg.choices.push_back({
                "Overwrite",
                "Replace existing destination file(s)",
                ConflictPolicy::Overwrite
            });
            dlg.choices.push_back({
                "Merge / Keep Existing",
                "Skip colliding files and keep existing",
                ConflictPolicy::MergeKeepExisting
            });
            dlg.choices.push_back({
                "Cancel",
                "Abort paste without changing files",
                std::nullopt
            });
        }

        dlg.selectedIndex = 0;
        conflictModal = std::move(dlg);
        pane = FocusPane::ConflictModal;
    }

    void BrowserController::beginPaste() {
        if (isBusy()) return;
        if (clip.empty()) {
            setToast(StatusToast::Severity::Warning, "Clipboard is empty");
            return;
        }
        auto destOpt = previewPasteDestination();
        if (!destOpt) {
            setToast(StatusToast::Severity::Warning, "Open a directory before pasting");
            return;
        }
        const Uri destDir = *destOpt;
        const bool isCut = (clip.mode == ClipboardMode::Cut);

        if (!asyncOpsEnabled) {
            auto conflictsRes = fs.detectConflicts(clip.items, destDir);
            if (!conflictsRes) {
                if (conflictsRes.error().isAuthError()) {
                    PendingOperation pending;
                    pending.kind = PendingKind::Paste;
                    pending.targetUri = destDir;
                    pending.pasteDestDir = destDir;
                    pending.pasteSources = clip.items;
                    pending.pasteIsCut = isCut;
                    openCredentialsPrompt(destDir, conflictsRes.error(), std::move(pending));
                    return;
                }
                setToast(StatusToast::Severity::Error, conflictsRes.error().message);
                return;
            }
            if (!conflictsRes->empty()) {
                presentConflictDialog(destDir, std::move(*conflictsRes), isCut);
                return;
            }
            executePaste(clip.items, destDir, isCut, ConflictPolicy::Fail);
            return;
        }

        joinFinishedWorker();
        if (asyncWorker.joinable()) {
            setToast(StatusToast::Severity::Warning, "Wait for previous operation to finish");
            return;
        }

        auto job = std::make_shared<AsyncJob>();
        job->kind = BusyOperationKind::CheckingConflicts;
        job->pasteDestDir = destDir;
        job->pasteSources = clip.items;
        job->pasteIsCut = isCut;
        activeJob = job;

        BusyDialogState dlg;
        dlg.kind = BusyOperationKind::CheckingConflicts;
        dlg.title = isCut ? "PREPARING MOVE..." : "PREPARING COPY...";
        dlg.targetLabel = fs.displayPathForUri(destDir);
        dlg.currentItem = "Checking destination folder...";
        dlg.determinate = false;
        dlg.cancellable = true;
        busyModal = std::move(dlg);
        pane = FocusPane::BusyModal;

        asyncWorker = std::thread([this, job]() {
            job->conflictResult.emplace(fs.detectConflicts(job->pasteSources, job->pasteDestDir));
            job->finished.store(true, std::memory_order_release);
        });
    }

    void BrowserController::executePaste(
        const std::vector<Uri>& sources,
        const Uri& destDir,
        bool isCut,
        ConflictPolicy policy
    ) {
        if (!asyncOpsEnabled) {
            TransferOptions opts;
            opts.conflictPolicy = policy;
            auto res = isCut ? fs.moveItems(sources, destDir, opts)
                             : fs.copyItems(sources, destDir, opts);
            finishTransferResult(sources, destDir, isCut, policy, res);
            return;
        }

        joinFinishedWorker();
        if (asyncWorker.joinable()) {
            setToast(StatusToast::Severity::Warning, "Wait for previous operation to finish");
            return;
        }

        auto job = std::make_shared<AsyncJob>();
        job->kind = isCut ? BusyOperationKind::Moving : BusyOperationKind::Copying;
        job->pasteDestDir = destDir;
        job->pasteSources = sources;
        job->pasteIsCut = isCut;
        job->pastePolicy = policy;
        activeJob = job;

        BusyDialogState dlg;
        dlg.kind = job->kind;
        dlg.title = isCut ? "MOVING FILES..." : "COPYING FILES...";
        dlg.targetLabel = "To: " + fs.displayPathForUri(destDir);
        dlg.currentItem = "Calculating size...";
        dlg.determinate = true;
        dlg.progress01 = 0.0f;
        dlg.totalFiles = sources.size();
        dlg.cancellable = true;
        busyModal = std::move(dlg);
        pane = FocusPane::BusyModal;

        asyncWorker = std::thread([this, job]() {
            TransferOptions opts;
            opts.conflictPolicy = job->pastePolicy;
            opts.onProgress = [job](const TransferProgress& p) -> bool {
                {
                    std::lock_guard<std::mutex> lock(job->progressMutex);
                    job->progress = p;
                }
                return !job->cancelRequested.load(std::memory_order_acquire);
            };
            auto res = job->pasteIsCut
                ? fs.moveItems(job->pasteSources, job->pasteDestDir, opts)
                : fs.copyItems(job->pasteSources, job->pasteDestDir, opts);
            job->transferResult.emplace(std::move(res));
            job->finished.store(true, std::memory_order_release);
        });
    }

    void BrowserController::finishTransferResult(
        const std::vector<Uri>& sources,
        const Uri& destDir,
        bool isCut,
        ConflictPolicy policy,
        const Result<void>& res
    ) {
        if (!res) {
            if (res.error().code == ErrorCode::Cancelled) {
                pane = FocusPane::FileList;
                setToast(StatusToast::Severity::Warning, "Transfer cancelled");
                refresh();
                return;
            }
            if (res.error().isAuthError()) {
                Uri authUri = destDir.isRemote() ? destDir : sources.front();
                for (const auto& s : sources) {
                    if (fs.connectionState(s) == ConnectionState::AuthRequired) {
                        authUri = s;
                        break;
                    }
                }
                if (fs.connectionState(destDir) == ConnectionState::AuthRequired)
                    authUri = destDir;

                PendingOperation pending;
                pending.kind = PendingKind::Paste;
                pending.targetUri = authUri;
                pending.pasteDestDir = destDir;
                pending.pasteSources = sources;
                pending.pasteIsCut = isCut;
                pending.pastePolicy = policy;
                openCredentialsPrompt(authUri, res.error(), std::move(pending));
                return;
            }
            setToast(StatusToast::Severity::Error, res.error().message);
            pane = FocusPane::FileList;
            return;
        }

        if (isCut)
            clip.clear();

        pane = FocusPane::FileList;
        const std::string actionVerb = isCut ? "Moved " : "Copied ";
        setToast(
            StatusToast::Severity::Success,
            actionVerb + std::to_string(sources.size()) + " item(s) to " + destDir.displayString()
        );
        refresh();
    }

    bool BrowserController::openWithFocusedFile() {
        if (!allowsAction(ActionKind::OpenWith)) return false;
        pane = FocusPane::FileList;
        if (!callbacks.onOpenWith || !isFocusedRowFile()) {
            setToast(StatusToast::Severity::Warning, "Select a file to Open With");
            return false;
        }
        const auto* row = focusedRow();
        auto parsed = Uri::parse(row->uri);
        if (!parsed) {
            setToast(StatusToast::Severity::Error, parsed.error().message);
            return false;
        }
        auto conn = fs.ensureConnected(*parsed);
        if (!conn) {
            if (conn.error().isAuthError()) {
                PendingOperation pending;
                pending.kind = PendingKind::OpenWith;
                pending.targetUri = *parsed;
                openCredentialsPrompt(*parsed, conn.error(), std::move(pending));
                return false;
            }
            setToast(StatusToast::Severity::Error, conn.error().message);
            return false;
        }
        callbacks.onOpenWith(fs.resource(*parsed));
        return true;
    }

    bool BrowserController::extractFocusedArchive(ExtractMode mode) {
        if (!isFocusedRowArchive()) {
            setToast(StatusToast::Severity::Warning, "Select a .zip or .rar archive to extract");
            pane = FocusPane::FileList;
            return false;
        }
        const auto* row = focusedRow();
        auto parsed = Uri::parse(row->uri);
        if (!parsed) {
            setToast(StatusToast::Severity::Error, parsed.error().message);
            pane = FocusPane::FileList;
            return false;
        }
        return extractArchiveUri(*parsed, mode);
    }

    bool BrowserController::extractArchiveUri(const Uri& archiveUri, ExtractMode mode) {
        if (!hasAction(options.actions, Actions::ARCHIVE)) return false;
        if (isBusy()) {
            return false;
        }
        if (!archiveUri.isValid()) {
            setToast(StatusToast::Severity::Error, "Invalid archive URI");
            pane = FocusPane::FileList;
            return false;
        }
        beginExtract(archiveUri, mode);
        return true;
    }

    void BrowserController::beginCreateZip(std::vector<Uri> sources, Uri directory) {
        if (isBusy() || !hasAction(options.actions, Actions::ARCHIVE) || sources.empty()) return;
        if (!asyncOpsEnabled) {
            auto result = createNamedZip(fs, sources, directory, {});
            finishCreateZip(sources, directory, result);
            return;
        }
        joinFinishedWorker();
        if (asyncWorker.joinable()) return;
        auto job = std::make_shared<AsyncJob>();
        job->kind = BusyOperationKind::CreatingArchive;
        job->pasteSources = std::move(sources);
        job->pasteDestDir = std::move(directory);
        activeJob = job;
        BusyDialogState dialog;
        dialog.kind = BusyOperationKind::CreatingArchive;
        dialog.title = "CREATING ZIP...";
        dialog.targetLabel = fs.displayPathForUri(job->pasteDestDir);
        dialog.currentItem = "Inspecting source files...";
        busyModal = std::move(dialog);
        pane = FocusPane::BusyModal;
        asyncWorker = std::thread([this, job] {
            ArchiveCreateOptions options;
            options.onProgress = [job](const ArchiveExtractProgress& progress) {
                { std::lock_guard lock(job->progressMutex); job->extractProgress = progress; }
                return !job->cancelRequested.load(std::memory_order_acquire);
            };
            job->createResult = createNamedZip(fs, job->pasteSources, job->pasteDestDir, options);
            job->finished.store(true, std::memory_order_release);
        });
    }

    void BrowserController::finishCreateZip(const std::vector<Uri>& sources, const Uri& directory,
        const Result<ArchiveCreateResult>& result) {
        pane = FocusPane::FileList;
        if (!result) {
            if (result.error().isAuthError()) {
                PendingOperation pending;
                pending.kind = PendingKind::CreateZip;
                pending.pasteSources = sources;
                pending.pasteDestDir = directory;
                pending.targetUri = directory;
                for (const auto& source : sources)
                    if (fs.connectionState(source) == ConnectionState::AuthRequired) pending.targetUri = source;
                openCredentialsPrompt(pending.targetUri, result.error(), pending);
            } else setToast(StatusToast::Severity::Error, result.error().message);
            return;
        }
        setToast(StatusToast::Severity::Success, "Created " + result->archiveUri.filename());
        refresh();
    }

    void BrowserController::beginExtract(const Uri& archiveUri, ExtractMode mode) {
        if (isBusy())
            return;

        const Uri destDir = (!atSourcesRoot && currentDir.isValid())
            ? currentDir
            : archiveUri.parent();

        if (!destDir.isValid()) {
            setToast(StatusToast::Severity::Error, "No valid destination directory for extraction");
            pane = FocusPane::FileList;
            return;
        }

        if (!asyncOpsEnabled) {
            ArchiveExtractOptions opts;
            opts.mode = mode;
            auto res = extractArchive(fs, archiveUri, destDir, opts);
            finishExtractResult(archiveUri, mode, res);
            return;
        }

        joinFinishedWorker();
        if (asyncWorker.joinable()) {
            setToast(StatusToast::Severity::Warning, "Wait for previous operation to finish");
            pane = FocusPane::FileList;
            return;
        }

        auto job = std::make_shared<AsyncJob>();
        job->kind = BusyOperationKind::Extracting;
        job->targetUri = archiveUri;
        job->pasteDestDir = destDir;
        job->extractMode = mode;
        activeJob = job;

        const std::string archiveName = decodeFilenameToUtf8(
            archiveUri.filename(),
            fs.effectiveFilenameEncodingForUri(archiveUri)
        );
        BusyDialogState dlg;
        dlg.kind = BusyOperationKind::Extracting;
        dlg.title = (mode == ExtractMode::AutoSubfolder)
            ? "EXTRACTING (AUTO SUBFOLDER)..."
            : "EXTRACTING ARCHIVE...";
        dlg.targetLabel = archiveName.empty() ? fs.displayPathForUri(archiveUri) : archiveName;
        dlg.currentItem = "Inspecting archive entries...";
        dlg.determinate = false;
        dlg.progress01 = 0.0f;
        dlg.cancellable = true;
        busyModal = std::move(dlg);
        pane = FocusPane::BusyModal;

        asyncWorker = std::thread([this, job]() {
            ArchiveExtractOptions opts;
            opts.mode = job->extractMode;
            opts.onProgress = [job](const ArchiveExtractProgress& p) -> bool {
                {
                    std::lock_guard<std::mutex> lock(job->progressMutex);
                    job->extractProgress = p;
                }
                return !job->cancelRequested.load(std::memory_order_acquire);
            };
            auto res = extractArchive(fs, job->targetUri, job->pasteDestDir, opts);
            job->extractResult.emplace(std::move(res));
            job->finished.store(true, std::memory_order_release);
        });
    }

    void BrowserController::finishExtractResult(
        const Uri& archiveUri,
        ExtractMode mode,
        const Result<ArchiveExtractResult>& res
    ) {
        if (!res) {
            if (res.error().code == ErrorCode::Cancelled) {
                pane = FocusPane::FileList;
                setToast(StatusToast::Severity::Warning, "Extraction cancelled");
                refresh();
                return;
            }
            if (res.error().isAuthError()) {
                PendingOperation pending;
                pending.kind = PendingKind::Extract;
                pending.targetUri = archiveUri;
                pending.extractMode = mode;
                openCredentialsPrompt(archiveUri, res.error(), std::move(pending));
                return;
            }
            pane = FocusPane::FileList;
            setToast(StatusToast::Severity::Error, res.error().message);
            return;
        }

        pane = FocusPane::FileList;
        const auto& info = *res;
        const std::uint64_t count = info.extractedFiles > 0 ? info.extractedFiles : info.extractedDirectories;
        const std::string unit = info.extractedFiles > 0 ? " file(s)" : " folder(s)";
        std::string msg = "Extracted " + std::to_string(count) + unit;
        if (info.createdSubfolder && !info.subfolderName.empty()) {
            msg += " into '" + info.subfolderName + "/'";
        } else if (!info.subfolderName.empty()) {
            msg += " into '" + info.subfolderName + "/'";
        }
        setToast(StatusToast::Severity::Success, std::move(msg), 5.0f);
        refresh();
    }

    void BrowserController::handleConflictCommand(NavCommand cmd) {
        if (!conflictModal) {
            pane = FocusPane::FileList;
            return;
        }
        const int count = static_cast<int>(conflictModal->choices.size());
        switch (cmd) {
            case NavCommand::Up:
                if (count > 0)
                    conflictModal->selectedIndex = (conflictModal->selectedIndex + count - 1) % count;
                break;
            case NavCommand::Down:
            case NavCommand::Right:
                if (count > 0)
                    conflictModal->selectedIndex = (conflictModal->selectedIndex + 1) % count;
                break;
            case NavCommand::Left:
            case NavCommand::Back:
                conflictModal.reset();
                pane = FocusPane::FileList;
                setToast(StatusToast::Severity::Info, "Paste cancelled");
                break;
            case NavCommand::Confirm:
                activateConflictChoice(conflictModal->selectedIndex);
                break;
        }
    }

    void BrowserController::activateConflictChoice(int index) {
        if (!conflictModal || index < 0 || index >= static_cast<int>(conflictModal->choices.size()))
            return;
        const auto choice = conflictModal->choices[static_cast<std::size_t>(index)];
        const Uri destDir = conflictModal->destinationDirectory;
        const bool isCut = conflictModal->isCutOperation;
        conflictModal.reset();

        if (!choice.policy.has_value()) {
            pane = FocusPane::FileList;
            setToast(StatusToast::Severity::Info, "Paste cancelled");
            return;
        }

        executePaste(clip.items, destDir, isCut, *choice.policy);
    }

    void BrowserController::openCredentialsPrompt(
        const Uri& targetUri,
        const Error& err,
        PendingOperation pending
    ) {
        CredentialsDialogState dlg;
        dlg.targetUri = targetUri;
        dlg.endpointKey = targetUri.endpointKey();
        dlg.title = "Reconnect & Sign In (" + std::string(protocolBadge(targetUri.protocol())) + ")";
        dlg.message = err.message.empty() ? ("Credentials needed for " + targetUri.displayString()) : err.message;
        dlg.showDomain = (targetUri.protocol() == Protocol::Smb || targetUri.protocol() == Protocol::Smbs);
        dlg.showSaveCredentials = fs.credentials().isPersistenceEnabled();
        dlg.saveCredentials = dlg.showSaveCredentials;

        if (auto existing = fs.credentials().findForUri(targetUri); existing.has_value()) {
            dlg.username = existing->username;
            dlg.domain = existing->domain;
        } else if (!targetUri.username().empty()) {
            dlg.username = targetUri.username();
        }

        dlg.focusedField = dlg.username.empty()
            ? CredentialsDialogState::Field::Username
            : CredentialsDialogState::Field::Password;

        credsModal = std::move(dlg);
        pendingOp = std::move(pending);
        pane = FocusPane::CredentialsModal;
    }

    std::string* BrowserController::activeCredentialTextBuffer() {
        if (!credsModal)
            return nullptr;
        switch (credsModal->focusedField) {
            case CredentialsDialogState::Field::Username: return &credsModal->username;
            case CredentialsDialogState::Field::Password: return &credsModal->password;
            case CredentialsDialogState::Field::Domain: return &credsModal->domain;
            default: return nullptr;
        }
    }

    void BrowserController::handleTextInput(char ch) {
        if (pane != FocusPane::CredentialsModal || !credsModal)
            return;
        if (ch < 32 || ch > 126)
            return;
        if (auto* buf = activeCredentialTextBuffer())
            buf->push_back(ch);
    }

    void BrowserController::handleTextBackspace() {
        if (pane != FocusPane::CredentialsModal || !credsModal)
            return;
        if (auto* buf = activeCredentialTextBuffer(); buf && !buf->empty())
            buf->pop_back();
    }

    void BrowserController::handleOskCommand(NavCommand cmd) {
        if (!credsModal)
            return;
        const auto& rows = oskRows(credsModal->oskUpper);
        // Extra bottom utility row: SHIFT | SPACE | BKSP | DONE
        const int totalRows = static_cast<int>(rows.size()) + 1;

        auto rowLen = [&](int r) -> int {
            if (r < static_cast<int>(rows.size()))
                return static_cast<int>(rows[static_cast<std::size_t>(r)].size());
            return 4;
        };

        switch (cmd) {
            case NavCommand::Up:
                credsModal->oskRow = (credsModal->oskRow + totalRows - 1) % totalRows;
                credsModal->oskCol = std::min(credsModal->oskCol, rowLen(credsModal->oskRow) - 1);
                break;
            case NavCommand::Down:
                credsModal->oskRow = (credsModal->oskRow + 1) % totalRows;
                credsModal->oskCol = std::min(credsModal->oskCol, rowLen(credsModal->oskRow) - 1);
                break;
            case NavCommand::Left: {
                const int len = rowLen(credsModal->oskRow);
                credsModal->oskCol = (credsModal->oskCol + len - 1) % len;
                break;
            }
            case NavCommand::Right: {
                const int len = rowLen(credsModal->oskRow);
                credsModal->oskCol = (credsModal->oskCol + 1) % len;
                break;
            }
            case NavCommand::Back:
                credsModal->oskOpen = false;
                break;
            case NavCommand::Confirm:
                if (credsModal->oskRow < static_cast<int>(rows.size())) {
                    const char ch = rows[static_cast<std::size_t>(credsModal->oskRow)]
                                        [static_cast<std::size_t>(credsModal->oskCol)];
                    handleTextInput(ch);
                } else {
                    switch (credsModal->oskCol) {
                        case 0: credsModal->oskUpper = !credsModal->oskUpper; break;
                        case 1: handleTextInput(' '); break;
                        case 2: handleTextBackspace(); break;
                        case 3: credsModal->oskOpen = false; break;
                        default: break;
                    }
                }
                break;
        }
    }

    void BrowserController::handleCredentialsCommand(NavCommand cmd) {
        if (!credsModal) {
            pane = FocusPane::FileList;
            return;
        }

        if (credsModal->oskOpen) {
            handleOskCommand(cmd);
            return;
        }

        std::vector<CredentialsDialogState::Field> order;
        order.push_back(CredentialsDialogState::Field::Username);
        order.push_back(CredentialsDialogState::Field::Password);
        if (credsModal->showDomain)
            order.push_back(CredentialsDialogState::Field::Domain);
        if (credsModal->showSaveCredentials)
            order.push_back(CredentialsDialogState::Field::SaveCredentials);
        order.push_back(CredentialsDialogState::Field::Connect);
        order.push_back(CredentialsDialogState::Field::Cancel);

        int curIdx = 0;
        for (int i = 0; i < static_cast<int>(order.size()); ++i) {
            if (order[static_cast<std::size_t>(i)] == credsModal->focusedField) {
                curIdx = i;
                break;
            }
        }

        switch (cmd) {
            case NavCommand::Up:
                curIdx = (curIdx + static_cast<int>(order.size()) - 1) % static_cast<int>(order.size());
                credsModal->focusedField = order[static_cast<std::size_t>(curIdx)];
                break;
            case NavCommand::Down:
                curIdx = (curIdx + 1) % static_cast<int>(order.size());
                credsModal->focusedField = order[static_cast<std::size_t>(curIdx)];
                break;
            case NavCommand::Right:
                if (credsModal->focusedField == CredentialsDialogState::Field::SaveCredentials) {
                    credsModal->saveCredentials = !credsModal->saveCredentials;
                } else {
                    curIdx = (curIdx + 1) % static_cast<int>(order.size());
                    credsModal->focusedField = order[static_cast<std::size_t>(curIdx)];
                }
                break;
            case NavCommand::Left:
                if (credsModal->focusedField == CredentialsDialogState::Field::SaveCredentials) {
                    credsModal->saveCredentials = !credsModal->saveCredentials;
                } else {
                    cancelCredentialsModal();
                }
                break;
            case NavCommand::Back:
                cancelCredentialsModal();
                break;
            case NavCommand::Confirm:
                if (credsModal->focusedField == CredentialsDialogState::Field::SaveCredentials) {
                    credsModal->saveCredentials = !credsModal->saveCredentials;
                } else if (credsModal->focusedField == CredentialsDialogState::Field::Connect) {
                    submitCredentials();
                } else if (credsModal->focusedField == CredentialsDialogState::Field::Cancel) {
                    cancelCredentialsModal();
                } else {
                    credsModal->oskOpen = true;
                    credsModal->oskRow = 1;
                    credsModal->oskCol = 0;
                }
                break;
        }
    }

    void BrowserController::handleContextMenuCommand(NavCommand cmd) {
        if (!contextMenuModal || contextMenuModal->items.empty()) {
            closeContextMenu();
            return;
        }
        const int n = static_cast<int>(contextMenuModal->items.size());
        switch (cmd) {
            case NavCommand::Up:
                contextMenuModal->selectedIndex = (contextMenuModal->selectedIndex + n - 1) % n;
                break;
            case NavCommand::Down:
                contextMenuModal->selectedIndex = (contextMenuModal->selectedIndex + 1) % n;
                break;
            case NavCommand::Confirm:
                activateContextMenuItem(contextMenuModal->selectedIndex);
                break;
            case NavCommand::Left:
            case NavCommand::Back:
                closeContextMenu();
                break;
            default:
                break;
        }
    }

    void BrowserController::focusCredentialField(CredentialsDialogState::Field field, bool openOsk) {
        if (pane != FocusPane::CredentialsModal || !credsModal)
            return;
        credsModal->focusedField = field;
        credsModal->oskOpen = openOsk;
        if (openOsk) {
            credsModal->oskRow = 1;
            credsModal->oskCol = 0;
        }
    }

    void BrowserController::tapCredentialsOskKey(int row, int col) {
        if (pane != FocusPane::CredentialsModal || !credsModal || !credsModal->oskOpen)
            return;
        const auto& rows = oskRows(credsModal->oskUpper);
        if (row >= 0 && row < static_cast<int>(rows.size())) {
            const auto& rowStr = rows[static_cast<std::size_t>(row)];
            if (col >= 0 && col < static_cast<int>(rowStr.size())) {
                credsModal->oskRow = row;
                credsModal->oskCol = col;
                handleTextInput(rowStr[static_cast<std::size_t>(col)]);
            }
        } else if (row == static_cast<int>(rows.size())) {
            credsModal->oskRow = row;
            credsModal->oskCol = std::clamp(col, 0, 3);
            switch (col) {
                case 0: credsModal->oskUpper = !credsModal->oskUpper; break;
                case 1: handleTextInput(' '); break;
                case 2: handleTextBackspace(); break;
                case 3: credsModal->oskOpen = false; break;
                default: break;
            }
        }
    }

    void BrowserController::toggleSaveCredentials() {
        if (pane != FocusPane::CredentialsModal || !credsModal || !credsModal->showSaveCredentials)
            return;
        credsModal->focusedField = CredentialsDialogState::Field::SaveCredentials;
        credsModal->saveCredentials = !credsModal->saveCredentials;
    }

    void BrowserController::confirmCredentialsModal() {
        if (pane == FocusPane::CredentialsModal && credsModal) {
            submitCredentials();
        }
    }

    void BrowserController::cancelCredentialsModal() {
        if (pane != FocusPane::CredentialsModal)
            return;
        credsModal.reset();
        pendingOp = {};
        pane = FocusPane::FileList;
        setToast(StatusToast::Severity::Info, "Sign-in cancelled");
    }

    void BrowserController::submitCredentials() {
        if (!credsModal)
            return;

        Credentials creds;
        creds.username = credsModal->username;
        creds.password = credsModal->password;
        creds.domain = credsModal->domain;
        creds.anonymous = creds.username.empty() && creds.password.empty();

        const bool saveToVault = credsModal->showSaveCredentials && credsModal->saveCredentials;
        const Uri targetUri = credsModal->targetUri;
        PendingOperation op = std::move(pendingOp);
        pendingOp = {};
        credsModal.reset();
        pane = FocusPane::FileList;

        fs.credentials().setForUri(targetUri, std::move(creds), saveToVault);
        fs.disconnect(targetUri);

        // Immediately reconnect and retry the interrupted operation!
        switch (op.kind) {
            case PendingKind::CreateZip:
                beginCreateZip(std::move(op.pasteSources), std::move(op.pasteDestDir));
                break;
            case PendingKind::Browse:
                openUri(op.targetUri);
                break;
            case PendingKind::OpenFile: {
                auto conn = fs.ensureConnected(op.targetUri);
                if (!conn) {
                    if (conn.error().isAuthError()) {
                        openCredentialsPrompt(op.targetUri, conn.error(), std::move(op));
                    } else {
                        setToast(StatusToast::Severity::Error, conn.error().message);
                    }
                    break;
                }
                if (callbacks.onOpenFile)
                    callbacks.onOpenFile(fs.resource(op.targetUri));
                break;
            }
            case PendingKind::OpenWith:
            case PendingKind::Run:
            case PendingKind::Custom: {
                (void)invokeFileAction(op.kind, op.targetUri, std::move(op.customId));
                break;
            }
            case PendingKind::SelectDirectory: {
                auto conn = fs.ensureConnected(op.targetUri);
                if (!conn) {
                    if (conn.error().isAuthError()) {
                        openCredentialsPrompt(op.targetUri, conn.error(), std::move(op));
                    } else {
                        setToast(StatusToast::Severity::Error, conn.error().message);
                    }
                    break;
                }
                if (callbacks.onSelectDirectory)
                    callbacks.onSelectDirectory(fs.resource(op.targetUri));
                break;
            }
            case PendingKind::Paste:
                if (op.pastePolicy.has_value()) {
                    executePaste(op.pasteSources, op.pasteDestDir, op.pasteIsCut, *op.pastePolicy);
                } else {
                    beginPaste();
                }
                break;
            case PendingKind::Extract:
                beginExtract(op.targetUri, op.extractMode);
                break;
            case PendingKind::None:
                break;
        }
    }

    void BrowserController::focusFileRow(int index) {
        if (pane != FocusPane::FileList && pane != FocusPane::ActionsRail && pane != FocusPane::ContextMenu)
            return;
        if (index < 0 || index >= static_cast<int>(rowList.size()))
            return;
        contextMenuModal.reset();
        pane = FocusPane::FileList;
        rowIndex = index;
        clampScroll();
    }

    void BrowserController::activateFileRow(int index) {
        focusFileRow(index);
        if (pane == FocusPane::FileList)
            handleCommand(NavCommand::Confirm);
    }

    void BrowserController::rightClickFileRow(int index) {
        if (pane != FocusPane::FileList && pane != FocusPane::ActionsRail)
            return;
        if (index >= 0 && index < static_cast<int>(rowList.size())) {
            rowIndex = index;
            clampScroll();
        }
        if (pane == FocusPane::ActionsRail)
            handleCommand(NavCommand::Right);
        else
            enterActionsRail();
    }

    void BrowserController::scrollByRows(int deltaRows) {
        if (pane != FocusPane::FileList || rowList.empty() || deltaRows == 0)
            return;
        const int total = static_cast<int>(rowList.size());
        const int maxScroll = std::max(0, total - visibleRows);
        listScroll = std::clamp(listScroll + deltaRows, 0, maxScroll);
        if (rowIndex < listScroll) {
            rowIndex = listScroll;
        } else if (rowIndex >= listScroll + visibleRows) {
            rowIndex = std::min(total - 1, listScroll + visibleRows - 1);
        }
    }

    bool BrowserController::openContextMenuForRow(int index) {
        if (pane != FocusPane::FileList && pane != FocusPane::ActionsRail && pane != FocusPane::ContextMenu)
            return false;

        if (index >= 0 && index < static_cast<int>(rowList.size())) {
            rowIndex = index;
            clampScroll();
        }

        const auto* row = focusedRow();
        ContextMenuState menu;
        menu.targetRowIndex = (row != nullptr) ? rowIndex : -1;

        if (selectMode && !selectedUris.empty()) {
            menu.title = std::to_string(selectedUris.size()) +
                (selectedUris.size() == 1 ? " Item Selected" : " Items Selected");
            menu.subtitle = fs.displayPathForUri(currentDir);
        } else if (row != nullptr) {
            menu.title = row->label;
            if (row->kind == BrowserRow::Kind::Entry) {
                if (row->entry.isDirectory()) {
                    menu.subtitle = "Folder";
                } else {
                    const std::string& nm = row->entry.name.empty() ? row->label : row->entry.name;
                    const auto fmt = detectArchiveFormat(nm);
                    if (fmt == ArchiveFormat::Zip)
                        menu.subtitle = "ZIP Archive";
                    else if (fmt == ArchiveFormat::Rar)
                        menu.subtitle = "RAR Archive";
                    else
                        menu.subtitle = "File";
                }
            } else if (row->kind == BrowserRow::Kind::ParentLink) {
                menu.subtitle = fs.displayPathForUri(currentDir);
            } else {
                menu.subtitle = row->subtitle;
            }
        } else if (currentDir.isValid()) {
            menu.title = currentMountLabel();
            menu.subtitle = fs.displayPathForUri(currentDir);
        } else {
            return false;
        }

        auto pushIfEnabled = [&](ActionKind kind, std::string label, bool activeToggle = false) {
            if (isActionEnabled(kind)) {
                menu.items.push_back({ kind, std::move(label), true, activeToggle });
            }
        };

        if (!atSourcesRoot) {
            for (const auto kind : visibleActions())
                if (customAction(kind)) pushIfEnabled(kind, std::string(actionText(kind)));
            if (isFocusedRowArchive()) {
                pushIfEnabled(ActionKind::Extract, "Extract Here");
                pushIfEnabled(ActionKind::ExtractAutoSubfolder, "Extract (Auto Subfolder)");
            }
            if (callbacks.onOpenWith && isFocusedRowFile()) {
                pushIfEnabled(ActionKind::OpenWith, "Open With...");
            }
            pushIfEnabled(ActionKind::Run, std::string(actionText(ActionKind::Run)));
            pushIfEnabled(ActionKind::Copy, selectedUris.size() > 1 ? "Copy Selected" : "Copy");
            pushIfEnabled(ActionKind::Cut, selectedUris.size() > 1 ? "Cut Selected" : "Cut");
            if (!clip.empty()) {
                pushIfEnabled(
                    ActionKind::Paste,
                    "Paste (" + std::to_string(clip.items.size()) + ")"
                );
            }
            pushIfEnabled(
                ActionKind::Select,
                selectMode ? "Exit Select Mode" : "Select Multiple",
                selectMode
            );
        }

        const bool favSaved = isFavouriteTargetSaved();
        pushIfEnabled(
            ActionKind::Favourite,
            favSaved ? "Remove from Favourites" : "Add to Favourites",
            favSaved
        );
        pushIfEnabled(ActionKind::CopyPath, "Copy Path");
        if (!atSourcesRoot) pushIfEnabled(ActionKind::CreateZip, "Compress to ZIP");

        if (menu.items.empty()) {
            return false;
        }

        menu.selectedIndex = 0;
        contextMenuModal = std::move(menu);
        pane = FocusPane::ContextMenu;
        return true;
    }

    void BrowserController::closeContextMenu() {
        contextMenuModal.reset();
        if (pane == FocusPane::ContextMenu) {
            pane = FocusPane::FileList;
        }
    }

    void BrowserController::activateContextMenuItem(int index) {
        if (pane != FocusPane::ContextMenu || !contextMenuModal)
            return;
        if (index < 0 || index >= static_cast<int>(contextMenuModal->items.size()))
            return;

        const ActionKind action = contextMenuModal->items[static_cast<std::size_t>(index)].action;
        const int targetRow = contextMenuModal->targetRowIndex;
        contextMenuModal.reset();
        pane = FocusPane::FileList;

        if (action == ActionKind::Select && !selectMode) {
            if (!isActionEnabled(ActionKind::Select)) {
                setToast(StatusToast::Severity::Warning, "No files to select in this directory");
                return;
            }
            selectMode = true;
            selectedUris.clear();
            if (targetRow >= 0 && targetRow < static_cast<int>(rowList.size())) {
                const auto& r = rowList[static_cast<std::size_t>(targetRow)];
                if (r.selectable) {
                    selectedUris.insert(r.uri);
                }
            }
            setToast(StatusToast::Severity::Info, "Select mode: tap items to toggle selection");
            return;
        }

        actionFocus = action;
        executeFocusedAction();
    }

    void BrowserController::exitSelectMode() {
        if (!selectMode && selectedUris.empty())
            return;
        selectMode = false;
        selectedUris.clear();
        contextMenuModal.reset();
        if (pane == FocusPane::ContextMenu || pane == FocusPane::ActionsRail) {
            pane = FocusPane::FileList;
        }
        setToast(StatusToast::Severity::Info, "Selection cleared");
    }

    void BrowserController::clearClipboard() {
        if (clip.empty())
            return;
        clip.clear();
        setToast(StatusToast::Severity::Info, "Clipboard cleared");
    }

    void BrowserController::activateAction(ActionKind action) {
        if (!isActionEnabled(action)) return;
        if (pane != FocusPane::FileList && pane != FocusPane::ActionsRail && pane != FocusPane::ContextMenu)
            return;
        contextMenuModal.reset();
        pane = FocusPane::ActionsRail;
        actionFocus = action;
        executeFocusedAction();
    }

    void BrowserController::pollAsyncJob(float deltaTime) {
        if (!activeJob) return;

        if (busyModal && deltaTime > 0.0f) {
            busyModal->elapsedSeconds += deltaTime;
        }

        if (busyModal &&
            (activeJob->kind == BusyOperationKind::Copying ||
             activeJob->kind == BusyOperationKind::Moving)) {
            TransferProgress snap;
            {
                std::lock_guard<std::mutex> lock(activeJob->progressMutex);
                snap = activeJob->progress;
            }
            busyModal->filesCompleted = snap.filesCompleted;
            busyModal->totalFiles = snap.totalFiles;
            busyModal->bytesCompleted = snap.bytesCompleted;
            busyModal->totalBytes = snap.totalBytes;

            if (!busyModal->cancelRequested) {
                if (!snap.currentSourceUri.empty()) {
                    if (auto parsed = Uri::parse(snap.currentSourceUri); parsed.ok()) {
                        busyModal->currentItem = parsed->filename().empty()
                            ? parsed->displayString()
                            : parsed->filename();
                    } else {
                        busyModal->currentItem = snap.currentSourceUri;
                    }
                }
            }

            if (snap.totalBytes > 0) {
                busyModal->determinate = true;
                busyModal->progress01 = std::clamp(
                    static_cast<float>(static_cast<double>(snap.bytesCompleted) /
                                       static_cast<double>(snap.totalBytes)),
                    0.0f,
                    1.0f
                );
            } else if (snap.totalFiles > 0) {
                busyModal->determinate = true;
                busyModal->progress01 = std::clamp(
                    static_cast<float>(static_cast<double>(snap.filesCompleted) /
                                       static_cast<double>(snap.totalFiles)),
                    0.0f,
                    1.0f
                );
            }
        } else if (busyModal && (activeJob->kind == BusyOperationKind::Extracting ||
                                activeJob->kind == BusyOperationKind::CreatingArchive)) {
            ArchiveExtractProgress snap;
            {
                std::lock_guard<std::mutex> lock(activeJob->progressMutex);
                snap = activeJob->extractProgress;
            }
            busyModal->filesCompleted = snap.entriesCompleted;
            busyModal->totalFiles = snap.totalEntries;
            busyModal->bytesCompleted = snap.bytesCompleted;
            busyModal->totalBytes = snap.totalBytes;

            if (!busyModal->cancelRequested && !snap.currentEntry.empty()) {
                busyModal->currentItem = snap.currentEntry;
            }

            if (snap.totalBytes > 0) {
                busyModal->determinate = true;
                busyModal->progress01 = std::clamp(
                    static_cast<float>(static_cast<double>(snap.bytesCompleted) /
                                       static_cast<double>(snap.totalBytes)),
                    0.0f,
                    1.0f
                );
            } else if (snap.totalEntries > 0) {
                busyModal->determinate = true;
                busyModal->progress01 = std::clamp(
                    static_cast<float>(static_cast<double>(snap.entriesCompleted) /
                                       static_cast<double>(snap.totalEntries)),
                    0.0f,
                    1.0f
                );
            }
        }

        if (!activeJob->finished.load(std::memory_order_acquire)) {
            return;
        }

        auto finishedJob = activeJob;
        if (asyncWorker.joinable()) {
            asyncWorker.join();
        }
        activeJob.reset();

        if (finishedJob->abandoned.load(std::memory_order_acquire)) {
            return;
        }

        busyModal.reset();

        switch (finishedJob->kind) {
            case BusyOperationKind::CreatingArchive:
                if (finishedJob->createResult)
                    finishCreateZip(finishedJob->pasteSources, finishedJob->pasteDestDir, *finishedJob->createResult);
                else pane = FocusPane::FileList;
                break;
            case BusyOperationKind::OpeningFolder:
                if (finishedJob->listResult.has_value()) {
                    (void)applyDirectoryListing(
                        finishedJob->targetUri,
                        *finishedJob->listResult,
                        finishedJob->discoveredServer
                    );
                } else {
                    pane = FocusPane::FileList;
                }
                break;

            case BusyOperationKind::CheckingConflicts:
                if (!finishedJob->conflictResult.has_value()) {
                    pane = FocusPane::FileList;
                    break;
                }
                if (!finishedJob->conflictResult->ok()) {
                    const auto& err = finishedJob->conflictResult->error();
                    if (err.isAuthError()) {
                        PendingOperation pending;
                        pending.kind = PendingKind::Paste;
                        pending.targetUri = finishedJob->pasteDestDir;
                        pending.pasteDestDir = finishedJob->pasteDestDir;
                        pending.pasteSources = finishedJob->pasteSources;
                        pending.pasteIsCut = finishedJob->pasteIsCut;
                        openCredentialsPrompt(finishedJob->pasteDestDir, err, std::move(pending));
                    } else {
                        pane = FocusPane::FileList;
                        setToast(StatusToast::Severity::Error, err.message);
                    }
                    break;
                }
                if (!finishedJob->conflictResult->value().empty()) {
                    presentConflictDialog(
                        finishedJob->pasteDestDir,
                        finishedJob->conflictResult->value(),
                        finishedJob->pasteIsCut
                    );
                } else {
                    executePaste(
                        finishedJob->pasteSources,
                        finishedJob->pasteDestDir,
                        finishedJob->pasteIsCut,
                        ConflictPolicy::Fail
                    );
                }
                break;

            case BusyOperationKind::Copying:
            case BusyOperationKind::Moving:
                if (finishedJob->transferResult.has_value()) {
                    finishTransferResult(
                        finishedJob->pasteSources,
                        finishedJob->pasteDestDir,
                        finishedJob->pasteIsCut,
                        finishedJob->pastePolicy,
                        *finishedJob->transferResult
                    );
                } else {
                    pane = FocusPane::FileList;
                }
                break;

            case BusyOperationKind::Extracting:
                if (finishedJob->extractResult.has_value()) {
                    finishExtractResult(
                        finishedJob->targetUri,
                        finishedJob->extractMode,
                        *finishedJob->extractResult
                    );
                } else {
                    pane = FocusPane::FileList;
                }
                break;
        }
    }

    void BrowserController::tick(float deltaTime) {
        pollAsyncJob(deltaTime);
        if (filterRefreshPending && !isBusy() && !credsModal && !conflictModal) {
            filterRefreshPending = false;
            setFileFilter(options.filter);
        }
        if (heldNavigation && (pane == FocusPane::FileList || pane == FocusPane::ActionsRail)) {
            navigationTimer += std::clamp(deltaTime, 0.0f, 0.1f);
            const float interval = navigationRepeating ? 0.085f : 0.35f;
            if (navigationTimer >= interval) {
                navigationTimer = 0;
                navigationRepeating = true;
                handleCommand(heldNavigation < 0 ? NavCommand::Up : NavCommand::Down);
            }
        } else setNavigationHeld(0);
        if (statusToast && deltaTime > 0.0f) {
            statusToast->remainingSeconds -= deltaTime;
            if (statusToast->remainingSeconds <= 0.0f)
                statusToast.reset();
        }
        if (atSourcesRoot && autoDiscoveryEnabled) {
            const std::uint64_t rev = fs.discovery().revision();
            const bool scanning = fs.discovery().isScanning();
            const bool justFinished = lastDiscoveryScanning && !scanning;
            if (rev != lastDiscoveryRevision || scanning != lastDiscoveryScanning) {
                rebuildSourcesRows(true);
            }
            if (justFinished) {
                const std::size_t foundCount = fs.discovery().servers().size();
                if (foundCount > 0) {
                    setToast(
                        StatusToast::Severity::Success,
                        "Found " + std::to_string(foundCount) + " LAN server(s) - select one to browse"
                    );
                } else {
                    setToast(
                        StatusToast::Severity::Warning,
                        "Scan finished: no SMB/WebDAV/FTP servers found on LAN (use + Add Source for manual IP)"
                    );
                }
            }
        }
    }

} // namespace kitfs::ui
