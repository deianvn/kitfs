#pragma once

#include <functional>
#include "kitfs/Resource.hpp"
#include "kitfs/Discovery.hpp"

namespace kitfs::ui {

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
        // text to the system clipboard.
        std::function<bool(const std::string&)> onCopyPathToClipboard;

        // Optional persistence hook: show hidden files and global filename encoding.
        std::function<void(bool, TextEncoding)> onSettingsChanged;

        // Optional notification whenever the active directory changes.
        std::function<void(const Uri&)> onDirectoryChanged;

        // Platform launch/install integration. Shown only for explicitly supported files.
        std::function<void(Resource)> onRun;
        std::function<bool(const Resource&)> canRun;
    };

} // namespace kitfs::ui
