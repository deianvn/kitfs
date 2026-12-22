#include "AsyncJob.hpp"
#include <algorithm>

namespace kitfs::ui {

    bool BrowserController::openRecycleBin() {
        if (isBusy())
            return false;
        if (!hasAction(options.actions, Actions::RECYCLE) || browserMode != BrowserMode::BrowseFiles ||
            !fs.recycleBin().capabilities().canManageItems) {
            setToast(StatusToast::Severity::Warning, "System recycle-bin browsing is unavailable");
            return false;
        }
        if (!asyncOpsEnabled)
            return applyRecycleBinListing(fs.recycleBin().list());
        joinFinishedWorker();
        if (asyncWorker.joinable()) {
            setToast(StatusToast::Severity::Warning, "Wait for the previous operation to finish");
            return false;
        }
        auto job = std::make_shared<AsyncJob>();
        job->kind = BusyOperationKind::ListingRecycleBin;
        activeJob = job;
        BusyDialogState dialog;
        dialog.kind = job->kind;
        dialog.title = "OPENING RECYCLE BIN...";
        dialog.cancellable = true;
        busyModal = std::move(dialog);
        pane = FocusPane::BusyModal;
        asyncWorker = std::thread([this, job] {
            job->recycleListResult.emplace(fs.recycleBin().list());
            job->finished.store(true, std::memory_order_release);
        });
        return true;
    }

    bool BrowserController::applyRecycleBinListing(const Result<std::vector<RecycledItem>> &result) {
        if (!result) {
            pane = FocusPane::FileList;
            setToast(StatusToast::Severity::Error, result.error().message);
            return false;
        }
        const auto previous = atRecycleBin && focusedRow() ? focusedRow()->uri : std::string{};
        if (!atRecycleBin) {
            selectedUris.clear();
            selectMode = false;
        }
        atSourcesRoot = false;
        atRecycleBin = true;
        currentDir = {};
        unfilteredEntries.clear();
        filterRefreshPending = false;
        contextMenuModal.reset();
        deleteModal.reset();
        pendingDeletion.reset();
        pane = FocusPane::FileList;
        rowList.clear();
        BrowserRow up;
        up.kind = BrowserRow::Kind::ParentLink;
        up.label = "..";
        up.subtitle = "Back to Sources";
        rowList.push_back(std::move(up));
        for (const auto &item : *result) {
            BrowserRow row;
            row.kind = BrowserRow::Kind::RecycledItem;
            row.uri = item.id;
            row.label = item.name;
            row.subtitle = item.originalPath;
            row.entry.name = item.name;
            row.entry.type = item.isDirectory ? EntryType::Directory : EntryType::File;
            row.selectable = true;
            rowList.push_back(std::move(row));
        }
        std::erase_if(selectedUris, [this](const auto &id) {
            return std::none_of(rowList.begin(), rowList.end(),
                                [&](const auto &row) { return row.uri == id; });
        });
        rowIndex = 0;
        for (int i = 0; i < static_cast<int>(rowList.size()); ++i)
            if (!previous.empty() && rowList[i].uri == previous)
                rowIndex = i;
        clampScroll();
        return true;
    }

    std::vector<std::string> BrowserController::fileActionTargets(bool all) const {
        std::vector<std::string> result;
        for (const auto &row : rowList) {
            if (row.kind != (atRecycleBin ? BrowserRow::Kind::RecycledItem : BrowserRow::Kind::Entry))
                continue;
            if (all || (!selectedUris.empty() ? selectedUris.contains(row.uri) : &row == focusedRow()))
                result.push_back(row.uri);
        }
        return result;
    }

    bool BrowserController::canModifyTargets(ActionKind action) const {
        if (atSourcesRoot || isBusy() || deleteModal)
            return false;
        if (atRecycleBin) {
            if (!fs.recycleBin().capabilities().canManageItems || action == ActionKind::MoveToRecycleBin)
                return false;
        } else if (action == ActionKind::Restore || action == ActionKind::RestoreAll)
            return false;

        const auto targets = fileActionTargets(action == ActionKind::RestoreAll);
        if (targets.empty())
            return false;
        if (atRecycleBin)
            return true;
        for (const auto &target : targets) {
            const auto uri = Uri::parse(target);
            if (!uri || !fs.canRemove(*uri) ||
                (action == ActionKind::MoveToRecycleBin && !fs.canMoveToRecycleBin(*uri)))
                return false;
        }
        return true;
    }

} // namespace kitfs::ui
