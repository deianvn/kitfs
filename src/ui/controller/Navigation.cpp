#include "kitfs/ui/BrowserController.hpp"

#include <algorithm>

namespace kitfs::ui {

    void BrowserController::openSettings() {
        if (pane != FocusPane::FileList && pane != FocusPane::ActionsRail) return;
        pane = FocusPane::SettingsRail;
        settingIndex = 0;
        setNavigationHeld(0);
    }

    void BrowserController::closeSettings() {
        if (pane == FocusPane::SettingsRail) pane = FocusPane::FileList;
        setNavigationHeld(0);
    }

    std::string BrowserController::settingLabel(int index) const {
        switch (index) {
        case 0: return "Hidden files";
        case 1: return "Filename encoding";
        default: return {};
        }
    }

    std::string BrowserController::settingValue(int index) const {
        switch (index) {
        case 0: return showHidden ? "Show" : "Hide";
        case 1: return std::string(textEncodingDisplayName(fs.fallbackFilenameEncoding()));
        default: return {};
        }
    }

    void BrowserController::activateSetting(int index) {
        if (pane != FocusPane::SettingsRail || index < 0 || index >= settingCount) return;
        settingIndex = index;
        if (index == 0) setShowHiddenFiles(!showHidden);
        else {
            const auto& encodings = supportedTextEncodings();
            const auto current = std::find_if(encodings.begin(), encodings.end(), [this](const auto& item) {
                return item.encoding == fs.fallbackFilenameEncoding();
            });
            const auto next = current == encodings.end() ? 0 : (current - encodings.begin() + 1) % encodings.size();
            fs.setFallbackFilenameEncoding(encodings[next].encoding);
            refresh();
            returnToSettings = isBusy();
        }
        if (callbacks.onSettingsChanged) callbacks.onSettingsChanged(showHidden, fs.fallbackFilenameEncoding());
        // Refresh can rebuild directory/source rows; preserve the settings focus.
        if (!isBusy() && !credsModal) pane = FocusPane::SettingsRail;
    }

    void BrowserController::setNavigationHeld(int direction) {
        direction = direction < 0 ? -1 : direction > 0 ? 1 : 0;
        if (pane != FocusPane::FileList && pane != FocusPane::ActionsRail && pane != FocusPane::SettingsRail) direction = 0;
        if (direction == heldNavigation) return;
        heldNavigation = direction;
        navigationTimer = 0;
        navigationRepeating = false;
    }

    void BrowserController::setVisibleRowCount(int count) {
        visibleRows = std::max(1, count);
        clampScroll();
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

    void BrowserController::handleCommand(NavCommand command) {
        switch (pane) {
            case FocusPane::SettingsRail:
                if (command == NavCommand::Back || command == NavCommand::Right || command == NavCommand::Left) closeSettings();
                else if (command == NavCommand::Up) settingIndex = (settingIndex + settingCount - 1) % settingCount;
                else if (command == NavCommand::Down) settingIndex = (settingIndex + 1) % settingCount;
                else if (command == NavCommand::Confirm) activateSetting(settingIndex);
                break;
            case FocusPane::FileList: handleListCommand(command); break;
            case FocusPane::ActionsRail: handleRailCommand(command); break;
            case FocusPane::ContextMenu: handleContextMenuCommand(command); break;
            case FocusPane::CredentialsModal: handleCredentialsCommand(command); break;
            case FocusPane::NewFolderModal: handleNewFolderCommand(command); break;
            case FocusPane::ConflictModal: handleConflictCommand(command); break;
            case FocusPane::DeleteConfirmation: handleDeleteCommand(command); break;
            case FocusPane::BusyModal:
                if (command == NavCommand::Back || command == NavCommand::Confirm)
                    cancelBusyOperation();
                break;
        }
    }

    void BrowserController::handleListCommand(NavCommand command) {
        switch (command) {
            case NavCommand::Up:
            case NavCommand::Down:
                rowIndex += command == NavCommand::Up ? -1 : 1;
                clampScroll();
                break;
            case NavCommand::Right: enterActionsRail(); break;
            case NavCommand::Left: openSettings(); break;
            case NavCommand::Confirm: activateFocusedRow(); break;
            case NavCommand::Back:
                if (selectMode) exitSelectMode();
                else navigateUpOneLevel();
                break;
        }
    }

    void BrowserController::handleRailCommand(NavCommand command) {
        if (command == NavCommand::Left || command == NavCommand::Back) {
            pane = FocusPane::FileList;
            return;
        }
        if (command == NavCommand::Confirm) {
            executeFocusedAction();
            return;
        }
        const auto actions = visibleActions();
        if (actions.empty()) {
            pane = FocusPane::FileList;
            return;
        }
        const auto current = std::find(actions.begin(), actions.end(), actionFocus);
        const auto index = current == actions.end() ? 0 : current - actions.begin();
        const auto count = static_cast<int>(actions.size());
        const int step = command == NavCommand::Up ? -1 : 1;
        actionFocus = actions[static_cast<std::size_t>((index + step + count) % count)];
    }

    void BrowserController::activateFocusedRow() {
        const auto* row = focusedRow();
        if (!row) return;
        if (selectMode) {
            if (row->selectable && !selectedUris.erase(row->uri))
                selectedUris.insert(row->uri);
            return;
        }
        using Kind = BrowserRow::Kind;
        switch (row->kind) {
            case Kind::RecycleBin: openRecycleBin(); return;
            case Kind::RecycledItem:
                setToast(StatusToast::Severity::Info, "Use Restore to return this item to its original location");
                return;
            case Kind::ScanNetworkAction: triggerNetworkScan(); return;
            case Kind::AddSourceAction:
                if (callbacks.onRequestAddSource) callbacks.onRequestAddSource();
                return;
            case Kind::SelectCurrentDirectory: selectDirectoryUri(currentDir); return;
            case Kind::ParentLink:
                if (row->uri.empty()) {
                    openSourcesRoot();
                    return;
                }
                [[fallthrough]];
            case Kind::FavouriteFolder:
            case Kind::MountRoot:
                openPath(row->uri);
                return;
            case Kind::DiscoveredServer:
            case Kind::Entry:
                break;
        }

        const auto uri = Uri::parse(row->uri);
        if (!uri) {
            setToast(StatusToast::Severity::Error, uri.error().message);
        } else if (row->kind == Kind::DiscoveredServer || row->entry.isDirectory()) {
            openUriInternal(*uri, row->discoveredServer);
        } else if (browserMode == BrowserMode::SelectDirectory) {
            setToast(StatusToast::Severity::Info, "Choose '" + selectDirLabel + "' at top or open a subfolder");
        } else {
            requestOpenFile(*uri);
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
        if (pane != FocusPane::FileList && pane != FocusPane::ActionsRail && pane != FocusPane::SettingsRail)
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

} // namespace kitfs::ui
