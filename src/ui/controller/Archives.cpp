#include "AsyncJob.hpp"

#include <algorithm>

namespace kitfs::ui {

    namespace {

        Result<ArchiveCreateResult> createNamedZip(FileSystem& fs, const std::vector<Uri>& sources,
            const Uri& directory, const ArchiveCreateOptions& options) {
            const std::string base = sources.size() == 1 ? sources.front().filename() : "Archive";
            for (int suffix = 0; suffix < 10000; ++suffix) {
                const std::string name = base + (suffix ? " (" + std::to_string(suffix) + ")" : "") + ".zip";
                const auto output = fs.resource(directory).child(name);
                auto result = createZipArchive(fs, sources, output.uri(), options);
                if (!result && result.error().code == ErrorCode::AlreadyExists) continue;
                return result;
            }
            return Error::make(ErrorCode::AlreadyExists, "No available ZIP filename");
        }

    } // namespace

    bool BrowserController::extractFocusedArchive(ExtractMode mode) {
        if (!isFocusedRowArchive()) {
            setToast(StatusToast::Severity::Warning, "Select a .zip or .rar archive to extract");
            pane = FocusPane::FileList;
            return false;
        }
        const auto* row = focusedRow();
        auto parsed = Uri::parse(row->uri);
        if (!parsed) {
            setToast(StatusToast::Severity::Error, parsed.error().message);
            pane = FocusPane::FileList;
            return false;
        }
        return extractArchiveUri(*parsed, mode);
    }

    bool BrowserController::extractArchiveUri(const Uri& archiveUri, ExtractMode mode) {
        if (!hasAction(options.actions, Actions::ARCHIVE)) return false;
        if (isBusy()) {
            return false;
        }
        if (!archiveUri.isValid()) {
            setToast(StatusToast::Severity::Error, "Invalid archive URI");
            pane = FocusPane::FileList;
            return false;
        }
        beginExtract(archiveUri, mode);
        return true;
    }

    void BrowserController::beginCreateZip(std::vector<Uri> sources, Uri directory) {
        if (isBusy() || !hasAction(options.actions, Actions::ARCHIVE) || sources.empty()) return;
        if (!asyncOpsEnabled) {
            auto result = createNamedZip(fs, sources, directory, {});
            finishCreateZip(sources, directory, result);
            return;
        }
        joinFinishedWorker();
        if (asyncWorker.joinable()) return;
        auto job = std::make_shared<AsyncJob>();
        job->kind = BusyOperationKind::CreatingArchive;
        job->pasteSources = std::move(sources);
        job->pasteDestDir = std::move(directory);
        activeJob = job;
        BusyDialogState dialog;
        dialog.kind = BusyOperationKind::CreatingArchive;
        dialog.title = "CREATING ZIP...";
        dialog.targetLabel = fs.displayPathForUri(job->pasteDestDir);
        dialog.currentItem = "Inspecting source files...";
        busyModal = std::move(dialog);
        pane = FocusPane::BusyModal;
        asyncWorker = std::thread([this, job] {
            ArchiveCreateOptions options;
            options.onProgress = [job](const ArchiveExtractProgress& progress) {
                { std::lock_guard lock(job->progressMutex); job->extractProgress = progress; }
                return !job->cancelRequested.load(std::memory_order_acquire);
            };
            job->createResult = createNamedZip(fs, job->pasteSources, job->pasteDestDir, options);
            job->finished.store(true, std::memory_order_release);
        });
    }

    void BrowserController::finishCreateZip(const std::vector<Uri>& sources, const Uri& directory,
        const Result<ArchiveCreateResult>& result) {
        pane = FocusPane::FileList;
        if (!result) {
            if (result.error().isAuthError()) {
                PendingOperation pending;
                pending.kind = PendingKind::CreateZip;
                pending.pasteSources = sources;
                pending.pasteDestDir = directory;
                pending.targetUri = directory;
                for (const auto& source : sources)
                    if (fs.connectionState(source) == ConnectionState::AuthRequired) pending.targetUri = source;
                openCredentialsPrompt(pending.targetUri, result.error(), pending);
            } else setToast(StatusToast::Severity::Error, result.error().message);
            return;
        }
        setToast(StatusToast::Severity::Success, "Created " + result->archiveUri.filename());
        refresh();
    }

    void BrowserController::beginExtract(const Uri& archiveUri, ExtractMode mode) {
        if (isBusy())
            return;

        const Uri destDir = (!atSourcesRoot && currentDir.isValid())
            ? currentDir
            : archiveUri.parent();

        if (!destDir.isValid()) {
            setToast(StatusToast::Severity::Error, "No valid destination directory for extraction");
            pane = FocusPane::FileList;
            return;
        }

        if (!asyncOpsEnabled) {
            ArchiveExtractOptions opts;
            opts.mode = mode;
            auto res = extractArchive(fs, archiveUri, destDir, opts);
            finishExtractResult(archiveUri, mode, res);
            return;
        }

        joinFinishedWorker();
        if (asyncWorker.joinable()) {
            setToast(StatusToast::Severity::Warning, "Wait for previous operation to finish");
            pane = FocusPane::FileList;
            return;
        }

        auto job = std::make_shared<AsyncJob>();
        job->kind = BusyOperationKind::Extracting;
        job->targetUri = archiveUri;
        job->pasteDestDir = destDir;
        job->extractMode = mode;
        activeJob = job;

        const std::string archiveName = decodeFilenameToUtf8(
            archiveUri.filename(),
            fs.effectiveFilenameEncodingForUri(archiveUri)
        );
        BusyDialogState dlg;
        dlg.kind = BusyOperationKind::Extracting;
        dlg.title = (mode == ExtractMode::AutoSubfolder)
            ? "EXTRACTING (AUTO SUBFOLDER)..."
            : "EXTRACTING ARCHIVE...";
        dlg.targetLabel = archiveName.empty() ? fs.displayPathForUri(archiveUri) : archiveName;
        dlg.currentItem = "Inspecting archive entries...";
        dlg.determinate = false;
        dlg.progress01 = 0.0f;
        dlg.cancellable = true;
        busyModal = std::move(dlg);
        pane = FocusPane::BusyModal;

        asyncWorker = std::thread([this, job]() {
            ArchiveExtractOptions opts;
            opts.mode = job->extractMode;
            opts.onProgress = [job](const ArchiveExtractProgress& p) -> bool {
                {
                    std::lock_guard<std::mutex> lock(job->progressMutex);
                    job->extractProgress = p;
                }
                return !job->cancelRequested.load(std::memory_order_acquire);
            };
            auto res = extractArchive(fs, job->targetUri, job->pasteDestDir, opts);
            job->extractResult.emplace(std::move(res));
            job->finished.store(true, std::memory_order_release);
        });
    }

    void BrowserController::finishExtractResult(
        const Uri& archiveUri,
        ExtractMode mode,
        const Result<ArchiveExtractResult>& res
    ) {
        if (!res) {
            if (res.error().code == ErrorCode::Cancelled) {
                pane = FocusPane::FileList;
                setToast(StatusToast::Severity::Warning, "Extraction cancelled");
                refresh();
                return;
            }
            if (res.error().isAuthError()) {
                PendingOperation pending;
                pending.kind = PendingKind::Extract;
                pending.targetUri = archiveUri;
                pending.extractMode = mode;
                openCredentialsPrompt(archiveUri, res.error(), std::move(pending));
                return;
            }
            pane = FocusPane::FileList;
            setToast(StatusToast::Severity::Error, res.error().message);
            return;
        }

        pane = FocusPane::FileList;
        const auto& info = *res;
        const std::uint64_t count = info.extractedFiles > 0 ? info.extractedFiles : info.extractedDirectories;
        const std::string unit = info.extractedFiles > 0 ? " file(s)" : " folder(s)";
        std::string msg = "Extracted " + std::to_string(count) + unit;
        if (info.createdSubfolder && !info.subfolderName.empty()) {
            msg += " into '" + info.subfolderName + "/'";
        } else if (!info.subfolderName.empty()) {
            msg += " into '" + info.subfolderName + "/'";
        }
        setToast(StatusToast::Severity::Success, std::move(msg), 5.0f);
        refresh();
    }

} // namespace kitfs::ui
