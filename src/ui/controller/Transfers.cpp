#include "AsyncJob.hpp"

#include <algorithm>

namespace kitfs::ui {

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
            finishConflictCheck(clip.items, destDir, isCut, fs.detectConflicts(clip.items, destDir));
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

    void BrowserController::finishConflictCheck(const std::vector<Uri>& sources, const Uri& destination,
                                                bool isCut, Result<std::vector<ConflictInfo>> conflicts) {
        if (!conflicts) {
            if (conflicts.error().isAuthError()) {
                PendingOperation pending;
                pending.kind = PendingKind::Paste;
                pending.targetUri = destination;
                pending.pasteDestDir = destination;
                pending.pasteSources = sources;
                pending.pasteIsCut = isCut;
                openCredentialsPrompt(destination, conflicts.error(), std::move(pending));
            } else {
                pane = FocusPane::FileList;
                setToast(StatusToast::Severity::Error, conflicts.error().message);
            }
        } else if (conflicts->empty()) {
            executePaste(sources, destination, isCut, ConflictPolicy::Fail);
        } else {
            presentConflictDialog(destination, std::move(*conflicts), isCut);
        }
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

} // namespace kitfs::ui
