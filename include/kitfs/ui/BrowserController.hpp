#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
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

namespace kitfs::ui {

    enum class BrowserMode {
        BrowseFiles,
        SelectDirectory
    };

    enum class FocusPane {
        FileList,
        ActionsRail,
        ContextMenu,
        ConflictModal,
        CredentialsModal,
        BusyModal
    };

    enum class ActionKind : int {
        Copy = 0,
        Cut = 1,
        Paste = 2,
        Select = 3,
        Favourite = 4,
        CopyPath = 5,
        Extract = 6,
        ExtractAutoSubfolder = 7,
        OpenWith = 8,
        Run = 9,
        CreateZip = 10,
        Count = 11,
        Custom = 1024 // Registered custom actions occupy Custom + their index.
    };

    struct ContextMenuActionItem {
        ActionKind action { ActionKind::Copy };
        std::string label;
        bool enabled { true };
        bool activeToggle { false };
    };

    struct ContextMenuState {
        int targetRowIndex { -1 };
        std::string title;
        std::string subtitle;
        std::vector<ContextMenuActionItem> items;
        int selectedIndex { 0 };
    };

    enum class BusyOperationKind {
        OpeningFolder,
        CheckingConflicts,
        Copying,
        Moving,
        Extracting,
        CreatingArchive
    };

    struct BusyDialogState {
        BusyOperationKind kind { BusyOperationKind::OpeningFolder };
        std::string title;
        std::string targetLabel;
        std::string currentItem;
        bool determinate { false };
        float progress01 { 0.0f };
        std::uint64_t filesCompleted { 0 };
        std::uint64_t totalFiles { 0 };
        std::uint64_t bytesCompleted { 0 };
        std::uint64_t totalBytes { 0 };
        bool cancellable { true };
        bool cancelRequested { false };
        float elapsedSeconds { 0.0f };
    };

    enum class ClipboardMode {
        Empty,
        Copy,
        Cut
    };

    enum class NavCommand {
        Up,
        Down,
        Left,
        Right,
        Confirm,
        Back
    };

    struct BrowserRow {
        enum class Kind {
            FavouriteFolder,
            MountRoot,
            DiscoveredServer,
            ScanNetworkAction,
            AddSourceAction,
            ParentLink,
            SelectCurrentDirectory,
            Entry
        };

        Kind kind { Kind::Entry };
        std::string label;
        std::string subtitle;
        std::string uri;
        std::string mountId;
        Protocol protocol { Protocol::Local };
        Entry entry;
        std::optional<DiscoveredServer> discoveredServer;
        bool hasSavedCredentials { false };
        bool isFavourite { false };
        bool selectable { false };
    };

    struct ClipboardState {
        ClipboardMode mode { ClipboardMode::Empty };
        std::vector<Uri> items;

        bool empty() const noexcept { return mode == ClipboardMode::Empty || items.empty(); }
        void clear() {
            mode = ClipboardMode::Empty;
            items.clear();
        }
    };

    struct ConflictChoice {
        std::string label;
        std::string description;
        std::optional<ConflictPolicy> policy; // std::nullopt == Cancel
    };

    struct ConflictDialogState {
        Uri destinationDirectory;
        std::vector<ConflictInfo> conflicts;
        std::vector<ConflictChoice> choices;
        int selectedIndex { 0 };
        bool isCutOperation { false };
    };

    struct CredentialsDialogState {
        enum class Field : int {
            Username = 0,
            Password = 1,
            Domain = 2,
            SaveCredentials = 3,
            Connect = 4,
            Cancel = 5
        };

        Uri targetUri;
        std::string endpointKey;
        std::string title;
        std::string message;
        bool showDomain { false };
        bool showSaveCredentials { false };
        bool saveCredentials { true };
        std::string username;
        std::string password;
        std::string domain;
        Field focusedField { Field::Username };

        // Optional TV on-screen keyboard state (so users with only a TV remote/gamepad can type)
        bool oskOpen { false };
        int oskRow { 0 };
        int oskCol { 0 };
        bool oskUpper { false };
    };

    struct StatusToast {
        enum class Severity { Info, Success, Warning, Error };
        Severity severity { Severity::Info };
        std::string text;
        float remainingSeconds { 0.0f };
    };

    struct BrowserCallbacks {
        // Invoked when the user opens a file (Confirm/Click on a file while not in Select Mode).
        // The host app receives a protocol-agnostic kitfs::Resource and never needs to know
        // whether it is backed by Local, WebDAV, FTP, or SMB.
        std::function<void(Resource)> onOpenFile;

        // Optional: invoked when the user chooses "Open With" from the Actions menu (TV Rail or
        // Phone long-press sheet) on a file. When set, ActionKind::OpenWith appears automatically
        // in the Actions menu for files so the host app can present an app chooser.
        std::function<void(Resource)> onOpenWith;

        // Invoked in SelectDirectory mode (or when selectTargetDirectory() is triggered).
        // The host app receives a protocol-agnostic kitfs::Resource representing the chosen folder.
        std::function<void(Resource)> onSelectDirectory;

        // Invoked when the user selects the "+ Add Network / Storage Source" row at Sources root.
        // When set, BrowserController automatically shows an Add Source entry in the Sources list.
        std::function<void()> onRequestAddSource;

        // Invoked when the user opens an auto-discovered LAN server from the Sources overview.
        std::function<void(const DiscoveredServer&)> onDiscoveredServerOpened;

        // Invoked when the user presses Back at the topmost view (Sources root or initial root).
        std::function<void()> onRequestClose;

        // Invoked when the user triggers ActionKind::CopyPath so host apps can copy the
        // text directly to the platform/OS clipboard (e.g. SDL_SetClipboardText).
        std::function<bool(const std::string&)> onCopyPathToClipboard;

        // Optional notification whenever the active directory changes.
        std::function<void(const Uri&)> onDirectoryChanged;

        // Platform launch/install integration. Shown only for explicitly supported files.
        std::function<void(Resource)> onRun;
        std::function<bool(const Resource&)> canRun;
    };

    // Pure-logic TV-first file browser & file editor controller.
    // Navigation contract:
    // - FileList moves strictly Up / Down.
    // - Right always moves to ActionsRail (Copy, Cut, Paste, Select), and Right/Up/Down steps actions.
    // - Left returns from ActionsRail to FileList.
    // - Choosing Select enters multi-selection mode where Confirm/Click toggles selection on files.
    // - Paste over a directory pastes inside it; Paste over a file pastes into its parent directory.
    // - Supports Merge (Keep Existing / Overwrite Files) and Overwrite conflict policies.
    // - Automatically prompts for credentials and reconnects whenever a remote resource requires auth.
    class BrowserController {
    public:
        explicit BrowserController(FileSystem& fileSystem, BrowserOptions options = {});
        ~BrowserController();

        BrowserController(const BrowserController&) = delete;
        BrowserController& operator=(const BrowserController&) = delete;

        void setCallbacks(BrowserCallbacks callbacks);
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
        bool openContextMenuForRow(int index);
        void closeContextMenu();
        void activateContextMenuItem(int index);
        void activateAction(ActionKind action);
        void exitSelectMode();
        void clearClipboard();
        void activateConflictChoice(int index);
        void focusCredentialField(CredentialsDialogState::Field field, bool openOsk = false);
        void tapCredentialsOskKey(int row, int col);
        void toggleSaveCredentials();
        void confirmCredentialsModal();
        void cancelCredentialsModal();

        // Text input for the Credentials Modal (hardware keyboard support)
        void handleTextInput(char ch);
        void handleTextBackspace();

        void tick(float deltaTime);

        // Inspectable state for rendering and testing
        FileSystem& fileSystem() noexcept { return fs; }
        const FileSystem& fileSystem() const noexcept { return fs; }

        FocusPane focusPane() const noexcept { return pane; }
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
        const std::optional<ConflictDialogState>& conflictDialog() const noexcept { return conflictModal; }
        const std::optional<CredentialsDialogState>& credentialsDialog() const noexcept { return credsModal; }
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

        void setToast(StatusToast::Severity severity, std::string message, float seconds = 4.0f);
        void rebuildSourcesRows(bool preserveFocus);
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
        void handleCredentialsCommand(NavCommand cmd);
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
        bool atSourcesRoot { true };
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
        std::optional<CredentialsDialogState> credsModal;
        PendingOperation pendingOp;
        std::optional<StatusToast> statusToast;
    };

} // namespace kitfs::ui
