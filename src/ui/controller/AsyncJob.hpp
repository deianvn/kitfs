#pragma once

#include "kitfs/ui/BrowserController.hpp"

#include <atomic>
#include <mutex>

namespace kitfs::ui {

    struct BrowserController::AsyncJob {
        BusyOperationKind kind { BusyOperationKind::OpeningFolder };
        Uri targetUri;
        Uri pasteDestDir;
        std::vector<Uri> pasteSources;
        bool pasteIsCut { false };
        ConflictPolicy pastePolicy { ConflictPolicy::Fail };
        std::optional<DiscoveredServer> discoveredServer;

        std::atomic<bool> cancelRequested { false };
        std::atomic<bool> finished { false };
        std::atomic<bool> abandoned { false };

        mutable std::mutex progressMutex;
        TransferProgress progress;
        ExtractMode extractMode { ExtractMode::Here };
        ArchiveExtractProgress extractProgress;

        std::optional<Result<std::vector<Entry>>> listResult;
        std::optional<Result<std::vector<ConflictInfo>>> conflictResult;
        std::optional<Result<void>> transferResult;
        std::optional<Result<ArchiveExtractResult>> extractResult;
        std::optional<Result<ArchiveCreateResult>> createResult;
        std::optional<Result<std::vector<RecycledItem>>> recycleListResult;
        std::optional<FileActionRequest> fileAction;
        std::optional<FileActionOutcome> fileActionResult;

        void updateProgress(BusyDialogState& dialog) const;
    };

} // namespace kitfs::ui
