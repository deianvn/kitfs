#include "kitfs/ui/BrowserController.hpp"

namespace kitfs::ui {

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

    bool BrowserController::openContextMenuForRow(int index, std::optional<kit2d::Vec2> popupAnchor) {
        if (pane != FocusPane::FileList && pane != FocusPane::ActionsRail && pane != FocusPane::ContextMenu)
            return false;

        if (index >= 0 && index < static_cast<int>(rowList.size())) {
            rowIndex = index;
            clampScroll();
        }

        const auto* row = focusedRow();
        ContextMenuState menu;
        menu.targetRowIndex = (row != nullptr) ? rowIndex : -1;
        menu.popupAnchor = popupAnchor;

        if (selectMode && !selectedUris.empty()) {
            menu.title = std::to_string(selectedUris.size()) +
                (selectedUris.size() == 1 ? " Item Selected" : " Items Selected");
            menu.subtitle = atRecycleBin ? "Recycle Bin" : fs.displayPathForUri(currentDir);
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

        menu.items = contextActions();
        if (menu.items.empty()) {
            return false;
        }

        menu.selectedIndex = 0;
        contextMenuModal = std::move(menu);
        pane = FocusPane::ContextMenu;
        return true;
    }

    std::vector<ContextMenuActionItem> BrowserController::contextActions() const {
        std::vector<ContextMenuActionItem> items;
        for (auto kind : visibleActions()) {
            if (!isActionEnabled(kind)) continue;
            std::string label(actionText(kind));
            bool active = false;
            switch (kind) {
                case ActionKind::Extract: label = "Extract Here"; break;
                case ActionKind::ExtractAutoSubfolder: label = "Extract (Auto Subfolder)"; break;
                case ActionKind::OpenWith: label = "Open With..."; break;
                case ActionKind::Copy:
                case ActionKind::Cut:
                    if (selectedUris.size() > 1) label += " Selected";
                    break;
                case ActionKind::Paste:
                    label += " (" + std::to_string(clip.items.size()) + ")";
                    break;
                case ActionKind::Select:
                    active = selectMode;
                    label = active ? "Exit Select Mode" : "Select Multiple";
                    break;
                case ActionKind::Favourite:
                    active = isFavouriteTargetSaved();
                    label = active ? "Remove from Favourites" : "Add to Favourites";
                    break;
                default: break;
            }
            items.push_back({kind, std::move(label), true, active});
        }
        return items;
    }

    void BrowserController::closeContextMenu() {
        contextMenuModal.reset();
        if (pane == FocusPane::ContextMenu) {
            pane = FocusPane::FileList;
        }
    }

    void BrowserController::focusContextMenuItem(int index) {
        if (pane == FocusPane::ContextMenu && contextMenuModal &&
            index >= 0 && index < static_cast<int>(contextMenuModal->items.size())) {
            contextMenuModal->selectedIndex = index;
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

} // namespace kitfs::ui
