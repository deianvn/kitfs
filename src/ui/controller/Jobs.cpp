#include "AsyncJob.hpp"

#include <algorithm>

namespace kitfs::ui {

    BrowserController::~BrowserController() {
        if (activeJob) {
            activeJob->cancelRequested.store(true, std::memory_order_release);
            activeJob->abandoned.store(true, std::memory_order_release);
        }
        if (asyncWorker.joinable()) {
            asyncWorker.join();
        }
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
            activeJob->kind == BusyOperationKind::CheckingConflicts ||
            activeJob->kind == BusyOperationKind::ListingRecycleBin) {
            activeJob->abandoned.store(true, std::memory_order_release);
            busyModal.reset();
            pane = FocusPane::FileList;
            setToast(StatusToast::Severity::Info, "Operation cancelled");
        }
    }

    void BrowserController::AsyncJob::updateProgress(BusyDialogState& dialog) const {
        std::lock_guard lock(progressMutex);
        if (kind == BusyOperationKind::Recycling || kind == BusyOperationKind::Deleting ||
            kind == BusyOperationKind::Restoring) {
            dialog.filesCompleted = progress.filesCompleted;
            dialog.totalFiles = progress.totalFiles;
            if (!dialog.cancelRequested) dialog.currentItem = progress.currentSourceUri;
        } else if (kind == BusyOperationKind::Copying || kind == BusyOperationKind::Moving) {
            dialog.filesCompleted = progress.filesCompleted;
            dialog.totalFiles = progress.totalFiles;
            dialog.bytesCompleted = progress.bytesCompleted;
            dialog.totalBytes = progress.totalBytes;
            if (!dialog.cancelRequested && !progress.currentSourceUri.empty()) {
                const auto uri = Uri::parse(progress.currentSourceUri);
                dialog.currentItem = !uri ? progress.currentSourceUri :
                    uri->filename().empty() ? uri->displayString() : uri->filename();
            }
        } else if (kind == BusyOperationKind::Extracting || kind == BusyOperationKind::CreatingArchive) {
            dialog.filesCompleted = extractProgress.entriesCompleted;
            dialog.totalFiles = extractProgress.totalEntries;
            dialog.bytesCompleted = extractProgress.bytesCompleted;
            dialog.totalBytes = extractProgress.totalBytes;
            if (!dialog.cancelRequested && !extractProgress.currentEntry.empty())
                dialog.currentItem = extractProgress.currentEntry;
        }
        const auto total = dialog.totalBytes ? dialog.totalBytes : dialog.totalFiles;
        if (total) {
            dialog.determinate = true;
            const auto done = dialog.totalBytes ? dialog.bytesCompleted : dialog.filesCompleted;
            dialog.progress01 = std::clamp(static_cast<float>(done) / static_cast<float>(total), 0.0f, 1.0f);
        }
    }

    void BrowserController::pollAsyncJob(float deltaTime) {
        if (!activeJob) return;
        if (busyModal) {
            busyModal->elapsedSeconds += std::max(0.0f, deltaTime);
            activeJob->updateProgress(*busyModal);
        }
        if (!activeJob->finished.load(std::memory_order_acquire)) return;

        auto job = std::move(activeJob);
        if (asyncWorker.joinable()) asyncWorker.join();
        if (job->abandoned.load(std::memory_order_acquire)) return;
        busyModal.reset();
        pane = FocusPane::FileList;

        // Release ownership before completing a job: completion can start the next one.
        switch (job->kind) {
            case BusyOperationKind::ListingRecycleBin:
                applyRecycleBinListing(job->recycleListResult.value());
                break;
            case BusyOperationKind::Recycling:
            case BusyOperationKind::Deleting:
            case BusyOperationKind::Restoring:
                finishFileAction(job->fileAction.value(), job->fileActionResult.value());
                break;
            case BusyOperationKind::CreatingArchive:
                finishCreateZip(job->pasteSources, job->pasteDestDir, job->createResult.value());
                break;
            case BusyOperationKind::OpeningFolder:
                applyDirectoryListing(job->targetUri, job->listResult.value(), job->discoveredServer);
                break;
            case BusyOperationKind::CheckingConflicts:
                finishConflictCheck(job->pasteSources, job->pasteDestDir, job->pasteIsCut,
                                    std::move(job->conflictResult).value());
                break;
            case BusyOperationKind::Copying:
            case BusyOperationKind::Moving:
                finishTransferResult(job->pasteSources, job->pasteDestDir, job->pasteIsCut, job->pastePolicy,
                                     job->transferResult.value());
                break;
            case BusyOperationKind::Extracting:
                finishExtractResult(job->targetUri, job->extractMode, job->extractResult.value());
                break;
        }
    }

} // namespace kitfs::ui
