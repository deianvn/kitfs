#include "kitfs/ui/BrowserController.hpp"
#include <algorithm>
#include <stdexcept>
#include <unordered_set>

namespace kitfs::ui {

    void BrowserController::setOptions(BrowserOptions content) {
        // Validate custom handlers before changing the current action or selection state.
        setCustomActions(std::move(content.customActions));
        setActions(content.actions);
        setFileFilter(std::move(content.filter));
    }

    bool BrowserController::allowsAction(ActionKind action) const noexcept {
        Actions group = Actions::NONE;
        switch (action) {
        case ActionKind::Copy:
        case ActionKind::Cut:
        case ActionKind::Paste:
            group = Actions::CLIPBOARD;
            break;
        case ActionKind::OpenWith:
            group = Actions::OPEN_WITH;
            break;
        case ActionKind::Extract:
        case ActionKind::ExtractAutoSubfolder:
        case ActionKind::CreateZip:
            group = Actions::ARCHIVE;
            break;
        case ActionKind::Run:
            group = Actions::RUN;
            break;
        case ActionKind::Select:
            group = Actions::SELECT;
            break;
        case ActionKind::Favourite:
            group = Actions::FAVOURITES;
            break;
        case ActionKind::CopyPath:
            group = Actions::COPY_PATH;
            break;
        case ActionKind::MoveToRecycleBin:
        case ActionKind::Restore:
        case ActionKind::RestoreAll:
            group = Actions::RECYCLE;
            break;
        case ActionKind::DeletePermanently:
            group = Actions::DELETE;
            break;
        case ActionKind::NewFolder:
            group = Actions::CREATE_FOLDER;
            break;
        default:
            return customAction(action) != nullptr;
        }
        return hasAction(options.actions, group);
    }

    void BrowserController::setActions(Actions actions) {
        options.actions = actions;
        deleteModal.reset();
        pendingDeletion.reset();
        if (pane == FocusPane::DeleteConfirmation) pane = FocusPane::FileList;
        if (atRecycleBin && !hasAction(actions, Actions::RECYCLE)) openSourcesRoot();
        if (!hasAction(actions, Actions::CLIPBOARD))
            clip.clear();
        if (!hasAction(actions, Actions::SELECT))
            exitSelectMode();
        if (!hasAction(actions, Actions::CREATE_FOLDER)) {
            newFolderModal.reset();
            if (pane == FocusPane::NewFolderModal) pane = FocusPane::FileList;
        }
        closeContextMenu();
        if (pane == FocusPane::ActionsRail)
            pane = FocusPane::FileList;
        if (atSourcesRoot) rebuildSourcesRows(true);
    }

    void BrowserController::setFileFilter(FileFilter filter) {
        options.filter = std::move(filter);
        selectedUris.clear();
        refreshVisibleRows();
    }

    void BrowserController::setCustomActions(std::vector<CustomAction> actions) {
        std::unordered_set<std::string> ids;
        for (const auto& action : actions)
            if (action.id.empty() || action.label.empty() || !action.onInvoke || !ids.insert(action.id).second)
                throw std::invalid_argument("Custom actions require unique IDs, labels and handlers");
        options.customActions = std::move(actions);
        closeContextMenu();
        if (pane == FocusPane::ActionsRail)
            pane = FocusPane::FileList;
    }

    const CustomAction* BrowserController::customAction(ActionKind action) const noexcept {
        const int index = static_cast<int>(action) - static_cast<int>(ActionKind::Custom);
        return index >= 0 && static_cast<std::size_t>(index) < options.customActions.size()
                   ? &options.customActions[static_cast<std::size_t>(index)]
                   : nullptr;
    }

    bool BrowserController::customActionVisible(const CustomAction& action) const {
        const auto* row = focusedRow();
        if (atSourcesRoot || !row || row->kind != BrowserRow::Kind::Entry)
            return false;
        const bool directory = row->entry.isDirectory();
        if ((directory && action.target == ActionTarget::Files) ||
            (!directory && action.target == ActionTarget::Directories))
            return false;
        if (!directory && !action.filter.matches(row->entry.name))
            return false;
        auto parsed = Uri::parse(row->uri);
        if (!parsed)
            return false;
        auto resource = fs.resource(*parsed);
        return resource.valid() && (!action.isVisible || action.isVisible(resource));
    }

    std::string_view BrowserController::actionText(ActionKind action) const noexcept {
        if (const auto* custom = customAction(action))
            return custom->label;
        if (action == ActionKind::Run)
            return isFocusedRowFile() && FileFilter(Filter::APK).matches(focusedRow()->entry.name) ? "Install APK"
                                                                                                   : "Run";
        return actionLabel(action);
    }

    bool BrowserController::activateCustomAction(std::string_view id) {
        for (std::size_t i = 0; i < options.customActions.size(); ++i) {
            if (options.customActions[i].id != id)
                continue;
            const auto action =
                static_cast<ActionKind>(static_cast<int>(ActionKind::Custom) + static_cast<int>(i));
            if (!isActionEnabled(action) || isBusy() || pane == FocusPane::CredentialsModal ||
                pane == FocusPane::ConflictModal || pane == FocusPane::DeleteConfirmation)
                return false;
            const auto uri = Uri::parse(focusedRow()->uri);
            if (!uri)
                return false;
            closeContextMenu();
            return invokeFileAction(PendingKind::Custom, *uri, std::string(id));
        }
        return false;
    }

    bool BrowserController::invokeFileAction(PendingKind kind, const Uri& uri, std::string customId) {
        pane = FocusPane::FileList;
        if (kind == PendingKind::OpenWith && !hasAction(options.actions, Actions::OPEN_WITH))
            return false;
        if (kind == PendingKind::Run && !hasAction(options.actions, Actions::RUN))
            return false;
        auto connected = fs.ensureConnected(uri);
        if (!connected) {
            if (connected.error().isAuthError()) {
                PendingOperation pending;
                pending.kind = kind;
                pending.targetUri = uri;
                pending.customId = std::move(customId);
                openCredentialsPrompt(uri, connected.error(), std::move(pending));
            } else
                setToast(StatusToast::Severity::Error, connected.error().message);
            return false;
        }
        auto resource = fs.resource(uri);
        if (kind == PendingKind::OpenWith && callbacks.onOpenWith) {
            auto handler = callbacks.onOpenWith;
            handler(std::move(resource));
            return true;
        }
        if (kind == PendingKind::Run && callbacks.onRun && callbacks.canRun && callbacks.canRun(resource)) {
            auto handler = callbacks.onRun;
            handler(std::move(resource));
            return true;
        }
        if (kind == PendingKind::Custom) {
            for (const auto& action : options.customActions) {
                if (action.id != customId)
                    continue;
                const auto* row = focusedRow();
                bool directory = false;
                if (row && row->uri == resource.uriString())
                    directory = row->entry.isDirectory();
                else {
                    const auto metadata = resource.stat();
                    if (!metadata) {
                        setToast(StatusToast::Severity::Error, metadata.error().message);
                        return false;
                    }
                    directory = metadata->isDirectory();
                }
                if ((directory && action.target == ActionTarget::Files) ||
                    (!directory && action.target == ActionTarget::Directories) ||
                    (!directory && !action.filter.matches(resource.name())))
                    return false;
                if ((action.isVisible && !action.isVisible(resource)) ||
                    (action.isEnabled && !action.isEnabled(resource)))
                    return false;
                auto handler = action.onInvoke;
                handler(std::move(resource));
                return true;
            }
        }
        return false;
    }
}
