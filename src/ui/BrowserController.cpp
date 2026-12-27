#include "kitfs/ui/BrowserController.hpp"

#include <algorithm>

namespace kitfs::ui {

    BrowserController::BrowserController(FileSystem& fileSystem, BrowserOptions content, BrowserCallbacks handlers)
        : fs(fileSystem), callbacks(std::move(handlers)) {
        setOptions(std::move(content));
        rebuildSourcesRows(false);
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
        if (atSourcesRoot || (atRecycleBin && mode == BrowserMode::SelectDirectory)) {
            openSourcesRoot();
            return;
        }
        refreshVisibleRows();
    }

    void BrowserController::setHeaderTitle(std::string title) {
        titleText = title.empty() ? "KITFS" : std::move(title);
    }

    void BrowserController::setSelectDirectoryLabel(std::string label) {
        selectDirLabel = label.empty() ? "Select This Folder" : std::move(label);
        if (browserMode == BrowserMode::SelectDirectory) refreshVisibleRows();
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
        refreshVisibleRows();
    }

    void BrowserController::setAsyncOperationsEnabled(bool enabled) {
        asyncOpsEnabled = enabled;
    }

    std::string BrowserController::currentMountLabel() const {
        if (atRecycleBin) return "Recycle Bin";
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

    void BrowserController::setToast(StatusToast::Severity severity, std::string message, float seconds) {
        statusToast = StatusToast { severity, std::move(message), seconds };
    }

    void BrowserController::tick(float deltaTime) {
        pollAsyncJob(deltaTime);
        if (returnToSettings && !isBusy() && pane == FocusPane::FileList) {
            returnToSettings = false;
            pane = FocusPane::SettingsRail;
        }
        if (filterRefreshPending && !isBusy() && !credsModal && !newFolderModal && !conflictModal && !deleteModal) {
            refreshVisibleRows();
        }
        if (heldNavigation && (pane == FocusPane::FileList || pane == FocusPane::ActionsRail || pane == FocusPane::SettingsRail)) {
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
