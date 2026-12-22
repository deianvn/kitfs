#include "AsyncJob.hpp"
#include <algorithm>

namespace kitfs::ui {

    void BrowserController::requestFileAction(ActionKind action) {
        FileActionRequest request{action, atRecycleBin, fileActionTargets(action == ActionKind::RestoreAll)};
        if (action != ActionKind::DeletePermanently) {
            beginFileAction(std::move(request));
            return;
        }
        DeleteConfirmationState dialog;
        for (const auto &target : request.targets) {
            const auto row = std::find_if(rowList.begin(), rowList.end(),
                                          [&](const auto &row) { return row.uri == target; });
            dialog.targets.push_back(row->label);
        }
        pendingDeletion = std::move(request);
        deleteModal = std::move(dialog);
        pane = FocusPane::DeleteConfirmation;
    }

    void BrowserController::handleDeleteCommand(NavCommand command) {
        if (!deleteModal)
            return;
        switch (command) {
        case NavCommand::Back:
            activateDeleteChoice(0);
            break;
        case NavCommand::Left:
        case NavCommand::Up:
            deleteModal->selectedIndex = 0;
            break;
        case NavCommand::Right:
        case NavCommand::Down:
            deleteModal->selectedIndex = 1;
            break;
        case NavCommand::Confirm:
            activateDeleteChoice(deleteModal->selectedIndex);
            break;
        }
    }

    void BrowserController::activateDeleteChoice(int index) {
        if (pane != FocusPane::DeleteConfirmation || !deleteModal || !pendingDeletion ||
            (index != 0 && index != 1))
            return;
        auto request = std::move(*pendingDeletion);
        pendingDeletion.reset();
        deleteModal.reset();
        pane = FocusPane::FileList;
        if (index == 1 && allowsAction(ActionKind::DeletePermanently))
            beginFileAction(std::move(request));
    }

    void BrowserController::beginFileAction(FileActionRequest request) {
        joinFinishedWorker();
        if (asyncWorker.joinable()) {
            setToast(StatusToast::Severity::Warning, "Wait for the previous operation to finish");
            return;
        }
        auto job = std::make_shared<AsyncJob>();
        job->kind = request.action == ActionKind::MoveToRecycleBin    ? BusyOperationKind::Recycling
                    : request.action == ActionKind::DeletePermanently ? BusyOperationKind::Deleting
                                                                      : BusyOperationKind::Restoring;
        if (!asyncOpsEnabled) {
            const auto result = performFileAction(request, *job);
            finishFileAction(request, result);
            return;
        }
        BusyDialogState dialog;
        dialog.kind = job->kind;
        dialog.title = job->kind == BusyOperationKind::Recycling  ? "MOVING TO RECYCLE BIN..."
                       : job->kind == BusyOperationKind::Deleting ? "DELETING PERMANENTLY..."
                                                                  : "RESTORING...";
        dialog.totalFiles = request.targets.size();
        dialog.determinate = true;
        dialog.cancellable = true;
        busyModal = std::move(dialog);
        pane = FocusPane::BusyModal;
        job->fileAction = std::move(request);
        activeJob = job;
        asyncWorker = std::thread([this, job] {
            job->fileActionResult = performFileAction(*job->fileAction, *job);
            job->finished.store(true, std::memory_order_release);
        });
    }

    BrowserController::FileActionOutcome
    BrowserController::performFileAction(const FileActionRequest &request, AsyncJob &job) {
        FileActionOutcome outcome;
        for (const auto &target : request.targets) {
            if (job.cancelRequested.load(std::memory_order_acquire)) {
                outcome.error = Error::make(ErrorCode::Cancelled, "Operation cancelled");
                break;
            }
            Result<void> result;
            if (request.recycledItems) {
                result = request.action == ActionKind::DeletePermanently
                             ? fs.recycleBin().deletePermanently(target)
                             : fs.recycleBin().restore(target);
            } else {
                const auto uri = Uri::parse(target);
                if (!uri)
                    result = uri.error();
                else if (request.action == ActionKind::MoveToRecycleBin)
                    result = fs.moveToRecycleBin(*uri);
                else if (!fs.canRemove(*uri))
                    result = Error::make(ErrorCode::PermissionDenied, "This item cannot be deleted");
                else
                    result = fs.remove(*uri, true);
            }
            if (!result) {
                outcome.error = result.error();
                break;
            }
            outcome.completed.push_back(target);
            std::lock_guard lock(job.progressMutex);
            job.progress.totalFiles = request.targets.size();
            job.progress.filesCompleted = outcome.completed.size();
            job.progress.currentSourceUri = target;
        }
        return outcome;
    }

    void BrowserController::finishFileAction(const FileActionRequest &request,
                                             const FileActionOutcome &result) {
        for (const auto &target : result.completed) {
            selectedUris.erase(target);
            if (!request.recycledItems)
                std::erase_if(clip.items, [&](const auto &uri) { return uri.toString(false) == target; });
        }
        if (selectedUris.empty())
            selectMode = false;
        if (clip.items.empty())
            clip.clear();
        pane = FocusPane::FileList;
        const bool refreshed = result.completed.empty() || refresh();
        const auto refreshError = !refreshed && statusToast ? statusToast->text : std::string{};
        const auto summary = std::to_string(result.completed.size()) + " of " +
                             std::to_string(request.targets.size()) + " item(s)";
        if (result.error) {
            setToast(result.error->code == ErrorCode::Cancelled ? StatusToast::Severity::Warning
                                                                : StatusToast::Severity::Error,
                     summary + " completed. " + result.error->message, 8);
        } else if (!refreshed) {
            setToast(StatusToast::Severity::Error, summary + " completed. Could not refresh: " + refreshError,
                     8);
        } else {
            const auto verb = request.action == ActionKind::MoveToRecycleBin    ? "Moved to Recycle Bin: "
                              : request.action == ActionKind::DeletePermanently ? "Permanently deleted: "
                                                                                : "Restored: ";
            setToast(StatusToast::Severity::Success, verb + summary);
        }
    }
} // namespace kitfs::ui
