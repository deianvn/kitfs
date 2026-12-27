#pragma once

#include <kit2d/sprite/Vec2.hpp>
#include <optional>
#include <string>
#include <vector>
#include "kitfs/Discovery.hpp"
#include "kitfs/Types.hpp"
#include "kitfs/Uri.hpp"

namespace kitfs::ui {

    enum class BrowserMode {
        BrowseFiles,
        SelectDirectory
    };

    enum class FocusPane {
        FileList,
        ActionsRail,
        SettingsRail,
        ContextMenu,
        ConflictModal,
        CredentialsModal,
        NewFolderModal,
        BusyModal,
        DeleteConfirmation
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
        MoveToRecycleBin = 11,
        DeletePermanently = 12,
        Restore = 13,
        RestoreAll = 14,
        NewFolder = 15,
        Count = 16,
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
        std::optional<kit2d::Vec2> popupAnchor;
    };

    enum class BusyOperationKind {
        OpeningFolder,
        CheckingConflicts,
        Copying,
        Moving,
        Extracting,
        CreatingArchive,
        ListingRecycleBin,
        Recycling,
        Deleting,
        Restoring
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
            Entry,
            RecycleBin,
            RecycledItem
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

    struct DeleteConfirmationState {
        std::vector<std::string> targets;
        int selectedIndex { 0 }; // Cancel is the default.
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
            Cancel = 5,
            Advanced = 6
        };

        Uri targetUri;
        std::string endpointKey;
        std::string title;
        std::string message;
        bool showDomain { false };
        bool showSaveCredentials { false };
        bool saveCredentials { true };
        bool advancedOpen { false };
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

    struct NewFolderDialogState {
        enum class Field : int {
            Name = 0,
            Create = 1,
            Cancel = 2
        };

        Uri parentDir;
        std::string folderName;
        std::string errorMessage;
        Field focusedField { Field::Name };

        // Optional TV/Phone on-screen keyboard state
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

} // namespace kitfs::ui
