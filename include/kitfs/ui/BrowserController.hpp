#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

#include "kitfs/Archive.hpp"
#include "kitfs/Discovery.hpp"
#include "kitfs/FileSystem.hpp"
#include "kitfs/Resource.hpp"
#include "kitfs/Types.hpp"
#include "kitfs/Uri.hpp"
#include "BrowserOptions.hpp"
#include "BrowserCallbacks.hpp"
#include "BrowserState.hpp"

namespace kitfs::ui {

    // Browser state and operations, independent of the rendering loop.
    // FileSystem must outlive the controller and every Resource handed to callbacks.
    class BrowserController {
    public:
        explicit BrowserController(FileSystem& fileSystem, BrowserOptions options = {}, BrowserCallbacks callbacks = {});
        ~BrowserController();

        BrowserController(const BrowserController&) = delete;
        BrowserController& operator=(const BrowserController&) = delete;

        void setCallbacks(BrowserCallbacks callbacks);
        // Replace action groups, handlers and the filter without fetching another listing.
        void setOptions(BrowserOptions options);
        void setActions(Actions actions);
        Actions actions() const noexcept { return options.actions; }
        void setFileFilter(FileFilter filter);
        const FileFilter& fileFilter() const noexcept { return options.filter; }
        void setCustomActions(std::vector<CustomAction> actions);
        const std::vector<CustomAction>& customActions() const noexcept { return options.customActions; }
        bool activateCustomAction(std::string_view id);
        std::string_view actionText(ActionKind action) const noexcept;
        void setMode(BrowserMode mode);
        BrowserMode mode() const noexcept { return browserMode; }
        void setHeaderTitle(std::string title);
        const std::string& headerTitle() const noexcept { return titleText; }
        void setSelectDirectoryLabel(std::string label);
        const std::string& selectDirectoryLabel() const noexcept { return selectDirLabel; }
        void setAddSourceLabel(std::string label);
        const std::string& addSourceLabel() const noexcept { return addSourceLabelText; }
        void setAutoDiscoveryEnabled(bool enabled);
        bool isAutoDiscoveryEnabled() const noexcept { return autoDiscoveryEnabled; }
        void setShowHiddenFiles(bool show);
        bool showHiddenFiles() const noexcept { return showHidden; }
        void setAsyncOperationsEnabled(bool enabled);
        bool isAsyncOperationsEnabled() const noexcept { return asyncOpsEnabled; }
        void triggerNetworkScan();
        bool forgetSavedCredentialsForFocused();
        void cancelBusyOperation();
        void setVisibleRowCount(int count);
        int visibleRowCount() const noexcept { return visibleRows; }

        // Open a specific URI/directory, or open the configured Sources/Mounts overview.
        bool openUri(const Uri& uri);
        bool openPath(std::string_view uriOrPath);
        void openSourcesRoot();
        bool openRecycleBin();
        bool isInRecycleBin() const noexcept { return atRecycleBin; }
        bool refresh();

        // Trigger directory selection for the focused folder or current directory.
        bool selectTargetDirectory();

        // Ensure connection/auth for a specific file URI and invoke onOpenFile.
        bool requestOpenFile(const Uri& fileUri);

        // Main TV/Gamepad/Keyboard command dispatch
        void handleCommand(NavCommand cmd);
        // Host loops send the initial press as a command, then refresh live held
        // state each frame. Zero stops repeats immediately; no OS repeat queue.
        void setNavigationHeld(int direction); // -1 Up, +1 Down, 0 released

        // Mouse / Touch convenience helpers
        void focusFileRow(int index);
        void activateFileRow(int index);
        void rightClickFileRow(int index);
        void scrollByRows(int deltaRows);
        bool openContextMenuForRow(int index, std::optional<kit2d::Vec2> popupAnchor = std::nullopt);
        void closeContextMenu();
        void focusContextMenuItem(int index);
        void activateContextMenuItem(int index);
        void activateAction(ActionKind action);
        void exitSelectMode();
        void clearClipboard();
        void activateConflictChoice(int index);
        void activateDeleteChoice(int index);
        void focusCredentialField(CredentialsDialogState::Field field, bool openOsk = false);
        void tapCredentialsOskKey(int row, int col);
        void toggleSaveCredentials();
        void toggleAdvancedCredentials();
        void confirmCredentialsModal();
        void cancelCredentialsModal();

        // New Folder modal helpers (works on Local, SMB, WebDAV, FTP)
        bool openNewFolderDialog();
        void focusNewFolderField(NewFolderDialogState::Field field, bool openOsk = false);
        void tapNewFolderOskKey(int row, int col);
        bool confirmNewFolderModal();
        void cancelNewFolderModal();

        // Text input for the Credentials Modal (hardware keyboard support)
        bool wantsTextInput() const noexcept;
        void handleTextInput(char ch);
        void handleTextBackspace();

        void tick(float deltaTime);

        // Inspectable state for rendering and testing
        FileSystem& fileSystem() noexcept { return fs; }
        const FileSystem& fileSystem() const noexcept { return fs; }

        void openSettings();
        void closeSettings();
        int focusedSetting() const noexcept { return settingIndex; }
        static constexpr int settingCount = 2;
        std::string settingLabel(int index) const;
        std::string settingValue(int index) const;
        void activateSetting(int index);
        FocusPane focusPane() const noexcept { return pane; }
        bool hasOverlay() const noexcept { return pane != FocusPane::FileList && pane != FocusPane::ActionsRail; }
        bool isAtSourcesRoot() const noexcept { return atSourcesRoot; }
        const Uri& currentDirectory() const noexcept { return currentDir; }
        std::string currentMountLabel() const;

        const std::vector<BrowserRow>& rows() const noexcept { return rowList; }
        int focusedRowIndex() const noexcept { return rowIndex; }
        int scrollOffset() const noexcept { return listScroll; }
        const BrowserRow* focusedRow() const noexcept;

        ActionKind focusedAction() const noexcept { return actionFocus; }
        bool isFocusedRowFile() const noexcept;
        bool isFocusedRowArchive() const noexcept;
        std::vector<ActionKind> visibleActions() const;
        bool isActionEnabled(ActionKind action) const;
        static std::string_view actionLabel(ActionKind action) noexcept;

        // Open the focused file via BrowserCallbacks::onOpenWith (e.g. OS app chooser).
        bool openWithFocusedFile();

        // Extract the focused .zip/.rar archive (or a specific archive URI) into the active directory.
        bool extractFocusedArchive(ExtractMode mode);
        bool extractArchiveUri(const Uri& archiveUri, ExtractMode mode);

        bool isSelectMode() const noexcept { return selectMode; }
        bool isUriSelected(const std::string& uri) const;
        std::size_t selectedCount() const noexcept { return selectedUris.size(); }

        const ClipboardState& clipboard() const noexcept { return clip; }
        bool isUriInCutClipboard(const std::string& uri) const;

        // Computes the exact paste target directory for the current cursor state.
        std::optional<Uri> previewPasteDestination() const;

        // Computes the folder targeted by ActionKind::Favourite (focused dir or current dir)
        // and toggles it in FileSystem::favourites().
        std::optional<Uri> previewFavouriteTarget() const;
        bool isFavouriteTargetSaved() const;
        bool toggleFavouriteTarget();

        // Computes the path/URI targeted by ActionKind::CopyPath and copies it.
        std::optional<std::string> previewCopyPathTarget() const;
        bool copyFocusedPath();
        const std::string& lastCopiedPath() const noexcept { return lastCopiedPathText; }

        bool isBusy() const noexcept { return busyModal.has_value(); }
        const std::optional<BusyDialogState>& busyDialog() const noexcept { return busyModal; }
        const std::optional<ContextMenuState>& contextMenu() const noexcept { return contextMenuModal; }
        bool hasContextPopup() const noexcept { return contextMenuModal && contextMenuModal->popupAnchor; }
        const std::optional<ConflictDialogState>& conflictDialog() const noexcept { return conflictModal; }
        const std::optional<DeleteConfirmationState>& deleteConfirmation() const noexcept { return deleteModal; }
        const std::optional<CredentialsDialogState>& credentialsDialog() const noexcept { return credsModal; }
        const std::optional<NewFolderDialogState>& newFolderDialog() const noexcept { return newFolderModal; }
        const std::optional<StatusToast>& toast() const noexcept { return statusToast; }

        // OSK layout helpers for rendering
        static const std::vector<std::string>& oskRows(bool upper);

    private:
        enum class PendingKind { None, Browse, OpenFile, OpenWith, SelectDirectory, Paste, Extract, Custom, Run, CreateZip };
        struct PendingOperation {
            PendingKind kind { PendingKind::None };
            Uri targetUri;
            Uri pasteDestDir;
            std::vector<Uri> pasteSources;
            bool pasteIsCut { false };
            std::optional<ConflictPolicy> pastePolicy;
            ExtractMode extractMode { ExtractMode::Here };
            std::string customId;
        };

        struct AsyncJob;
        struct FileActionRequest {
            ActionKind action;
            bool recycledItems;
            std::vector<std::string> targets;
        };
        struct FileActionOutcome {
            std::vector<std::string> completed;
            std::optional<Error> error;
        };

        void requestFileAction(ActionKind action);
        void beginFileAction(FileActionRequest request);
        FileActionOutcome performFileAction(const FileActionRequest& request, AsyncJob& job);
        void finishFileAction(const FileActionRequest& request, const FileActionOutcome& result);
        void handleDeleteCommand(NavCommand command);
        std::vector<std::string> fileActionTargets(bool all = false) const;
        bool canModifyTargets(ActionKind action) const;
        bool applyRecycleBinListing(const Result<std::vector<RecycledItem>>& result);

        void setToast(StatusToast::Severity severity, std::string message, float seconds = 4.0f);
        void rebuildSourcesRows(bool preserveFocus);
        void appendDiscoveredRows(const std::unordered_set<std::string>& mountedUris);
        void appendNavigationRows();
        void refreshVisibleRows();
        void rebuildDirectoryRows(const std::string& previousFocusedUri);
        void clampScroll();
        bool openUriInternal(const Uri& uri, std::optional<DiscoveredServer> discoveredSrv);
        bool applyDirectoryListing(
            const Uri& uri,
            const Result<std::vector<Entry>>& listRes,
            const std::optional<DiscoveredServer>& discoveredSrv
        );
        void presentConflictDialog(
            const Uri& destDir,
            std::vector<ConflictInfo> conflicts,
            bool isCut
        );
        void finishConflictCheck(const std::vector<Uri>& sources, const Uri& destination, bool isCut,
                                 Result<std::vector<ConflictInfo>> conflicts);
        void finishTransferResult(
            const std::vector<Uri>& sources,
            const Uri& destDir,
            bool isCut,
            ConflictPolicy policy,
            const Result<void>& res
        );
        void joinFinishedWorker();
        void pollAsyncJob(float deltaTime);
        void enterActionsRail();
        void handleListCommand(NavCommand command);
        void handleRailCommand(NavCommand command);
        void activateFocusedRow();
        void executeFocusedAction();
        void executeCopyOrCut(bool isCut);
        void beginPaste();
        void executePaste(
            const std::vector<Uri>& sources,
            const Uri& destDir,
            bool isCut,
            ConflictPolicy policy
        );
        void beginExtract(const Uri& archiveUri, ExtractMode mode);
        void beginCreateZip(std::vector<Uri> sources, Uri directory);
        void finishCreateZip(const std::vector<Uri>& sources, const Uri& directory,
                             const Result<ArchiveCreateResult>& result);
        void finishExtractResult(
            const Uri& archiveUri,
            ExtractMode mode,
            const Result<ArchiveExtractResult>& res
        );
        void openCredentialsPrompt(const Uri& targetUri, const Error& err, PendingOperation pending);
        void submitCredentials();
        void handleContextMenuCommand(NavCommand cmd);
        std::vector<ContextMenuActionItem> contextActions() const;
        void handleCredentialsCommand(NavCommand cmd);
        void handleNewFolderCommand(NavCommand cmd);
        void handleNewFolderOskCommand(NavCommand cmd);
        void handleConflictCommand(NavCommand cmd);
        void handleOskCommand(NavCommand cmd);
        std::string* activeCredentialTextBuffer();
        bool navigateUpOneLevel();
        bool selectDirectoryUri(const Uri& dirUri);
        std::vector<Uri> gatherActionTargets() const;
        bool allowsAction(ActionKind action) const noexcept;
        const CustomAction* customAction(ActionKind action) const noexcept;
        bool customActionVisible(const CustomAction& action) const;
        bool invokeFileAction(PendingKind kind, const Uri& uri, std::string customId = {});

        FileSystem& fs;
        BrowserCallbacks callbacks;
        BrowserOptions options;
        std::vector<Entry> unfilteredEntries;
        bool filterRefreshPending { false };
        int heldNavigation { 0 };
        float navigationTimer { 0 };
        bool navigationRepeating { false };
        BrowserMode browserMode { BrowserMode::BrowseFiles };
        std::string titleText { "KITFS" };
        std::string selectDirLabel { "Select This Folder" };
        std::string addSourceLabelText { "Add Network / Storage Source (SMB / FTP / WebDAV)" };
        bool autoDiscoveryEnabled { true };
        bool showHidden { false };
        bool asyncOpsEnabled { false };
        std::uint64_t lastDiscoveryRevision { 0 };
        bool lastDiscoveryScanning { false };
        std::string lastCopiedPathText;

        FocusPane pane { FocusPane::FileList };
        int settingIndex { 0 };
        bool returnToSettings { false };
        bool atSourcesRoot { true };
        bool atRecycleBin { false };
        Uri currentDir;
        std::vector<BrowserRow> rowList;
        int rowIndex { 0 };
        int listScroll { 0 };
        int visibleRows { 10 };

        ActionKind actionFocus { ActionKind::Copy };
        bool selectMode { false };
        std::unordered_set<std::string> selectedUris;
        ClipboardState clip;

        std::optional<BusyDialogState> busyModal;
        std::shared_ptr<AsyncJob> activeJob;
        std::thread asyncWorker;
        std::optional<ContextMenuState> contextMenuModal;
        std::optional<ConflictDialogState> conflictModal;
        std::optional<DeleteConfirmationState> deleteModal;
        std::optional<FileActionRequest> pendingDeletion;
        std::optional<CredentialsDialogState> credsModal;
        std::optional<NewFolderDialogState> newFolderModal;
        PendingOperation pendingOp;
        std::optional<StatusToast> statusToast;
    };

} // namespace kitfs::ui
