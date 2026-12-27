#include "kitfs/ui/BrowserController.hpp"

namespace kitfs::ui {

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
            case ActionKind::MoveToRecycleBin: return "Move to Recycle Bin";
            case ActionKind::DeletePermanently: return "Delete Permanently...";
            case ActionKind::Restore: return "Restore";
            case ActionKind::RestoreAll: return "Restore All";
            case ActionKind::NewFolder: return "New Folder";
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
        if (atRecycleBin) {
            for (auto action : {ActionKind::Restore, ActionKind::RestoreAll, ActionKind::Select,
                                ActionKind::DeletePermanently})
                if (allowsAction(action)) actions.push_back(action);
            return actions;
        }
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
                                  ActionKind::Favourite, ActionKind::CopyPath, ActionKind::NewFolder})
            if (allowsAction(action)) actions.push_back(action);
        if (isActionEnabled(ActionKind::CreateZip)) actions.push_back(ActionKind::CreateZip);
        if (isActionEnabled(ActionKind::MoveToRecycleBin)) actions.push_back(ActionKind::MoveToRecycleBin);
        if (allowsAction(ActionKind::DeletePermanently)) actions.push_back(ActionKind::DeletePermanently);
        return actions;
    }

    bool BrowserController::isActionEnabled(ActionKind action) const {
        if (!allowsAction(action)) return false;
        if (action == ActionKind::MoveToRecycleBin || action == ActionKind::DeletePermanently ||
            action == ActionKind::Restore || action == ActionKind::RestoreAll)
            return canModifyTargets(action);
        if (atRecycleBin && action != ActionKind::Select) return false;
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
            case ActionKind::NewFolder:
                return !atSourcesRoot && !atRecycleBin && currentDir.isValid();
            default:
                return false;
        }
    }

    void BrowserController::executeFocusedAction() {
        if (!isActionEnabled(actionFocus)) return;
        if (const auto* custom = customAction(actionFocus)) {
            (void)activateCustomAction(custom->id);
            return;
        }
        switch (actionFocus) {
            case ActionKind::MoveToRecycleBin:
            case ActionKind::DeletePermanently:
            case ActionKind::Restore:
            case ActionKind::RestoreAll:
                requestFileAction(actionFocus);
                break;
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
            case ActionKind::NewFolder:
                (void)openNewFolderDialog();
                break;
            default:
                break;
        }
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
        return invokeFileAction(PendingKind::OpenWith, *parsed);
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

} // namespace kitfs::ui
