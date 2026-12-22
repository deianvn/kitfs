#include "kitfs/ui/BrowserController.hpp"

namespace kitfs::ui {

    namespace {
        void describeSource(FileSystem& fs, BrowserRow& row) {
            const auto uri = Uri::parse(row.uri);
            if (!uri) {
                row.subtitle = row.uri;
                return;
            }
            row.protocol = uri->protocol();
            row.subtitle = fs.displayPathForUri(*uri);
            row.hasSavedCredentials = uri->isRemote() && fs.credentials().hasSavedCredentialsForUri(*uri);
            if (row.hasSavedCredentials) row.subtitle += "  [Saved Login]";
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

    void BrowserController::rebuildSourcesRows(bool preserveFocus) {
        std::string previousKey;
        BrowserRow::Kind previousKind = BrowserRow::Kind::MountRoot;
        if (preserveFocus && focusedRow()) {
            previousKind = focusedRow()->kind;
            previousKey = !focusedRow()->uri.empty() ? focusedRow()->uri : focusedRow()->label;
        }

        rowList.clear();
        std::unordered_set<std::string> mountedUris;

        for (const auto& fav : fs.favourites().list()) {
            BrowserRow row;
            row.kind = BrowserRow::Kind::FavouriteFolder;
            row.label = fav.label;
            row.uri = fav.uri;
            row.mountId = fav.id;
            row.protocol = fav.protocol;
            row.isFavourite = true;
            describeSource(fs, row);
            rowList.push_back(std::move(row));
        }
        for (const auto& mount : fs.mounts()) {
            BrowserRow row;
            row.kind = BrowserRow::Kind::MountRoot;
            row.label = mount.label;
            row.uri = mount.rootUri;
            row.mountId = mount.id;
            describeSource(fs, row);
            mountedUris.insert(row.uri);
            rowList.push_back(std::move(row));
        }

        if (autoDiscoveryEnabled) appendDiscoveredRows(mountedUris);

        if (hasAction(options.actions, Actions::RECYCLE) && browserMode == BrowserMode::BrowseFiles &&
            fs.recycleBin().capabilities().canManageItems) {
            BrowserRow row;
            row.kind = BrowserRow::Kind::RecycleBin;
            row.label = "Recycle Bin";
            row.subtitle = "System recycle bin - restore or permanently delete items";
            rowList.push_back(std::move(row));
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

    void BrowserController::appendDiscoveredRows(const std::unordered_set<std::string>& mountedUris) {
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

    void BrowserController::openSourcesRoot() {
        atSourcesRoot = true;
        atRecycleBin = false;
        currentDir = Uri {};
        selectMode = false;
        selectedUris.clear();
        pane = FocusPane::FileList;
        contextMenuModal.reset();
        conflictModal.reset();
        deleteModal.reset();
        pendingDeletion.reset();

        if (autoDiscoveryEnabled && !fs.discovery().hasCompletedScan() && !fs.discovery().isScanning()) {
            fs.discovery().startScanAsync();
        }
        rebuildSourcesRows(false);
    }

} // namespace kitfs::ui
