#include "BrowserTestSupport.hpp"

KITFS_TEST(EmbeddedBrowserConfigurationAndContentSwitch) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);
    CHECK(root.child("movie.mkv").writeText("video").ok());
    CHECK(root.child("captions.srt").writeText("subtitles").ok());
    std::string opened;
    int directoryChanges = 0;
    BrowserConfig config;
    config.asyncOperations = false;
    config.autoDiscovery = false;
    config.content.actions = Actions::NONE;
    config.content.filter = Filter::VIDEO;
    config.content.customActions = {{"play", "Play", [&](Resource file) { opened = file.name(); }}};
    config.callbacks.onDirectoryChanged = [&](const Uri&) { ++directoryChanges; };
    config.callbacks.onOpenFile = [&](Resource file) { opened = file.name(); };
    BrowserView view(fs, std::move(config));
    auto& browser = view.controller();
    CHECK(browser.openUri(root.uri()));
    CHECK(browser.openContextMenuForRow(1));
    browser.activateContextMenuItem(0);
    CHECK_EQ(opened, std::string("movie.mkv"));

    BrowserOptions captions;
    captions.actions = Actions::NONE;
    captions.filter = Filter::SRT;
    browser.setOptions(std::move(captions));
    CHECK(browser.visibleActions().empty());
    browser.activateFileRow(1);
    CHECK_EQ(opened, std::string("captions.srt"));
    CHECK_EQ(directoryChanges, 1);
}

KITFS_TEST(HostFrameDeliveryAndClipboardFailure) {
    TempDir tmp;
    FileSystem fs;
    CHECK(fs.localResource(tmp.root / "note.txt").writeText("hello").ok());
    BrowserConfig config;
    config.asyncOperations = false;
    config.autoDiscovery = false;
    config.desktopMouse = true;
    config.content.actions = Actions::COPY_PATH;
    config.callbacks.onCopyPathToClipboard = [](const std::string&) { return false; };
    BrowserView view(fs, std::move(config));
    auto& browser = view.controller();
    CHECK(browser.openUri(Uri::fromLocalPath(tmp.root)));
    kit2d::EventFrame click;
    click.pointerEvents.emplace_back(kit2d::PointerEvent {100, 208, false, true});
    view.update(click, 0.01f);
    CHECK(browser.hasContextPopup());
    CHECK_EQ(browser.contextMenu()->title, std::string("note.txt"));
    kit2d::EventFrame confirm;
    confirm.controls.emplace_back(kit2d::ButtonEvent {1, kit2d::ControllerButton::A, true});
    view.update(confirm, 0.01f);
    CHECK(!browser.hasOverlay());
    CHECK(browser.lastCopiedPath().empty());
    CHECK(browser.toast() && browser.toast()->severity == StatusToast::Severity::Error);
}

KITFS_TEST(ConfigurableActionsCustomHandlersAndGroupedFilters) {
    TempDir tmp;
    FileSystem fs;
    const auto root = fs.localResource(tmp.root);
    CHECK(root.child("folder.txt").mkdir().ok());
    for (const auto name : {"movie.MKV", "clip.AVI", "photo.PNG", "notes.txt", "installer.apk"})
        CHECK(root.child(name).writeText("test").ok());
    BrowserOptions options;
    options.actions = Actions::NONE;
    options.filter = Filter::VIDEO;
    int played = 0;
    options.customActions = {{"play", "Play", [&](Resource file) { CHECK(file.name() == "movie.MKV"); ++played; }}};
    BrowserController controller(fs, std::move(options));
    controller.setAutoDiscoveryEnabled(false);
    CHECK(controller.openUri(root.uri()));
    auto index = [&](std::string_view name) {
        for (std::size_t i = 0; i < controller.rows().size(); ++i)
            if (controller.rows()[i].label == name) return static_cast<int>(i);
        return -1;
    };
    CHECK(index("movie.MKV") >= 0 && index("clip.AVI") >= 0 && index("folder.txt") >= 0);
    CHECK(index("photo.PNG") < 0 && index("notes.txt") < 0);
    controller.focusFileRow(index("movie.MKV"));
    CHECK_EQ(controller.visibleActions().size(), static_cast<std::size_t>(1));
    CHECK_EQ(std::string(controller.actionText(controller.visibleActions().front())), std::string("Play"));
    CHECK(controller.openContextMenuForRow(index("movie.MKV")));
    CHECK_EQ(controller.contextMenu()->items.front().label, std::string("Play"));
    controller.activateContextMenuItem(0);
    CHECK_EQ(played, 1);
    CHECK(controller.activateCustomAction("play"));
    CHECK_EQ(played, 2);
    controller.activateAction(ActionKind::Copy);
    CHECK(controller.clipboard().empty());
    CHECK(!controller.copyFocusedPath());
    CHECK(!controller.toggleFavouriteTarget());
    controller.focusFileRow(index("folder.txt"));
    CHECK(controller.visibleActions().empty());
    controller.handleCommand(NavCommand::Right);
    CHECK(controller.focusPane() == FocusPane::FileList);
    controller.setFileFilter(Filter::IMAGE | Filter::AVI);
    CHECK(index("photo.PNG") >= 0 && index("clip.AVI") >= 0 && index("movie.MKV") < 0);
    controller.setFileFilter({Filter::NONE, {".txt"}});
    CHECK(index("notes.txt") >= 0 && index("clip.AVI") < 0);
    controller.setFileFilter(Filter::ALL);
    int ran = 0;
    BrowserCallbacks callbacks;
    callbacks.onRun = [&](Resource file) { CHECK(file.name() == "installer.apk"); ++ran; };
    callbacks.canRun = [](const Resource& file) { return FileFilter(Filter::APK).matches(file.name()); };
    controller.setCallbacks(std::move(callbacks));
    controller.setActions(Actions::RUN);
    controller.focusFileRow(index("installer.apk"));
    CHECK(controller.isActionEnabled(ActionKind::Run));
    controller.activateAction(ActionKind::Run);
    CHECK_EQ(ran, 1);
    controller.setActions(Actions::NONE);
    controller.activateAction(ActionKind::Run);
    CHECK_EQ(ran, 1);
    CHECK(FileFilter(Filter::VIDEO).matches("movie.M2TS"));
    CHECK(FileFilter(Filter::IMAGE).matches("photo.HEIC"));
    CHECK(!FileFilter(Filter::AVI).matches("movie.mp4"));
}

KITFS_TEST(HeldNavigationRepeatsContinuouslyAndStopsWithoutBacklog) {
    TempDir tmp;
    FileSystem fs;
    const auto root = fs.localResource(tmp.root);
    for (int i = 0; i < 30; ++i) CHECK(root.child("file" + std::to_string(i) + ".txt").writeText("test").ok());
    BrowserController controller(fs);
    controller.setAutoDiscoveryEnabled(false);
    CHECK(controller.openUri(root.uri()));
    controller.focusFileRow(0);
    controller.handleCommand(NavCommand::Down);
    controller.setNavigationHeld(1);
    for (int i = 0; i < 3; ++i) controller.tick(0.1f);
    CHECK_EQ(controller.focusedRowIndex(), 1);
    controller.tick(0.1f);
    CHECK_EQ(controller.focusedRowIndex(), 2);
    for (int i = 0; i < 6; ++i) controller.tick(0.1f);
    CHECK_EQ(controller.focusedRowIndex(), 8);
    controller.setNavigationHeld(0);
    for (int i = 0; i < 30; ++i) controller.tick(0.1f);
    CHECK_EQ(controller.focusedRowIndex(), 8);
    controller.setNavigationHeld(-1);
    for (int i = 0; i < 4; ++i) controller.tick(0.1f);
    CHECK_EQ(controller.focusedRowIndex(), 7);
    controller.tick(9.0f);
    CHECK_EQ(controller.focusedRowIndex(), 6);
}

KITFS_TEST(ArchiveActionCreatesZipWithoutOverwritingAnExistingArchive) {
    TempDir tmp;
    FileSystem fs;
    const auto root = fs.localResource(tmp.root);
    CHECK(root.child("note.txt").writeText("zip this").ok());
    BrowserOptions options;
    options.actions = Actions::ARCHIVE;
    BrowserController controller(fs, std::move(options));
    controller.setAutoDiscoveryEnabled(false);
    CHECK(controller.openUri(root.uri()));
    auto focus = [&] {
        for (std::size_t i = 0; i < controller.rows().size(); ++i)
            if (controller.rows()[i].label == "note.txt") controller.focusFileRow(static_cast<int>(i));
    };
    focus();
    CHECK(controller.isActionEnabled(ActionKind::CreateZip));
    controller.activateAction(ActionKind::CreateZip);
    CHECK(root.child("note.txt.zip").exists().value());
    focus();
    controller.activateAction(ActionKind::CreateZip);
    CHECK(root.child("note.txt (1).zip").exists().value());
    CHECK(root.child("note.txt.zip").listArchiveEntries().value().size() == 1);
    controller.setAsyncOperationsEnabled(true);
    focus();
    controller.activateAction(ActionKind::CreateZip);
    CHECK(controller.isBusy());
    for (int i = 0; i < 1000 && controller.isBusy(); ++i) {
        controller.tick(0.01f);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(!controller.isBusy());
    CHECK(root.child("note.txt (2).zip").exists().value());
}

KITFS_TEST(TvNavigationRightActionsMultiSelectAndPasteRules) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);
    CHECK(root.child("folder_a").mkdir().ok());
    CHECK(root.child("alpha.txt").writeText("ALPHA").ok());
    CHECK(root.child("beta.txt").writeText("BETA").ok());

    CHECK(fs.addMount({ "local", "Local", root.uriString(), false, std::nullopt, false, std::nullopt }).ok());

    BrowserController ctrl(fs);
    CHECK(ctrl.openPath(root.uriString()));
    // Rows: [0]="..", [1]="folder_a", [2]="alpha.txt", [3]="beta.txt"
    CHECK_EQ(ctrl.rows().size(), static_cast<std::size_t>(4));
    CHECK_EQ(ctrl.focusedRowIndex(), 0);
    CHECK(ctrl.focusPane() == FocusPane::FileList);

    // Move strictly Down to "alpha.txt" (index 2)
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleCommand(NavCommand::Down);
    CHECK_EQ(ctrl.focusedRow()->label, std::string("alpha.txt"));

    // Left opens Settings without moving the selected file.
    ctrl.handleCommand(NavCommand::Left);
    CHECK(ctrl.focusPane() == FocusPane::SettingsRail);
    CHECK_EQ(ctrl.focusedRowIndex(), 2);
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusPane() == FocusPane::FileList);

    // Right ALWAYS enters Actions Rail (Copy -> Cut -> Paste -> Select)
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusPane() == FocusPane::ActionsRail);
    CHECK(ctrl.focusedAction() == ActionKind::Copy);

    // Right cycles smoothly through Copy -> Cut -> Paste -> Select
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusedAction() == ActionKind::Cut);
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusedAction() == ActionKind::Paste);
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusedAction() == ActionKind::Select);

    // Confirm on Select enters multi-select mode and returns to FileList
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK(ctrl.isSelectMode());
    CHECK(ctrl.focusPane() == FocusPane::FileList);
    CHECK_EQ(ctrl.selectedCount(), static_cast<std::size_t>(0));

    // Click alpha.txt (index 2), Down, Click beta.txt (index 3)
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK_EQ(ctrl.selectedCount(), static_cast<std::size_t>(1));
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK_EQ(ctrl.selectedCount(), static_cast<std::size_t>(2));

    // Right -> Copy stages BOTH selected files and exits Select mode
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusedAction() == ActionKind::Copy);
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK(!ctrl.isSelectMode());
    CHECK(ctrl.focusPane() == FocusPane::FileList);
    CHECK_EQ(ctrl.clipboard().items.size(), static_cast<std::size_t>(2));

    // Move Up over directory "folder_a" (index 1) -> Paste over directory pastes INSIDE folder_a!
    ctrl.handleCommand(NavCommand::Up); // index 2 (alpha.txt)
    ctrl.handleCommand(NavCommand::Up); // index 1 (folder_a)
    CHECK_EQ(ctrl.focusedRow()->label, std::string("folder_a"));
    CHECK_EQ(ctrl.previewPasteDestination()->filename(), std::string("folder_a"));

    ctrl.handleCommand(NavCommand::Right); // Copy
    ctrl.handleCommand(NavCommand::Right); // Cut
    ctrl.handleCommand(NavCommand::Right); // Paste
    ctrl.handleCommand(NavCommand::Confirm);

    CHECK_EQ(root.child("folder_a").child("alpha.txt").readText().value(), std::string("ALPHA"));
    CHECK_EQ(root.child("folder_a").child("beta.txt").readText().value(), std::string("BETA"));

    // Now cut folder_a/alpha.txt, enter folder_a, create sibling file target.txt,
    // and paste OVER target.txt (a file!) -> pastes into folder_a (the directory target.txt is in)
    auto sub = root.child("folder_b");
    CHECK(sub.mkdir().ok());
    CHECK(sub.child("marker.txt").writeText("M").ok());
    CHECK(ctrl.openPath(sub.uriString()));
    // Focus marker.txt (index 1)
    ctrl.handleCommand(NavCommand::Down);
    CHECK_EQ(ctrl.focusedRow()->label, std::string("marker.txt"));
    // Preview destination when focused on file marker.txt MUST be folder_b!
    CHECK_EQ(ctrl.previewPasteDestination()->filename(), std::string("folder_b"));

    ctrl.handleCommand(NavCommand::Right); // Copy
    ctrl.handleCommand(NavCommand::Down);  // Cut
    ctrl.handleCommand(NavCommand::Down);  // Paste
    ctrl.handleCommand(NavCommand::Confirm);

    CHECK_EQ(sub.child("alpha.txt").readText().value(), std::string("ALPHA"));
    CHECK_EQ(sub.child("beta.txt").readText().value(), std::string("BETA"));
}

KITFS_TEST(TvConflictModalMergeAndOverwrite) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);
    auto src = root.child("src");
    auto dst = root.child("dst");
    CHECK(src.child("pack").mkdir(true).ok());
    CHECK(src.child("pack").child("shared.txt").writeText("NEW").ok());
    CHECK(src.child("pack").child("extra.txt").writeText("EXTRA").ok());

    CHECK(dst.child("pack").mkdir(true).ok());
    CHECK(dst.child("pack").child("shared.txt").writeText("OLD").ok());
    CHECK(dst.child("pack").child("keep.txt").writeText("KEEP").ok());

    BrowserController ctrl(fs);
    CHECK(ctrl.openPath(src.uriString()));
    // Focus "pack" (index 1), Copy
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleCommand(NavCommand::Right);
    ctrl.handleCommand(NavCommand::Confirm);

    // Navigate into dst (focused on ".." -> pastes into dst/; Right lands directly on enabled Paste!)
    CHECK(ctrl.openPath(dst.uriString()));
    CHECK_EQ(ctrl.previewPasteDestination()->filename(), std::string("dst"));
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusPane() == FocusPane::ActionsRail);
    CHECK(ctrl.focusedAction() == ActionKind::Paste);
    ctrl.handleCommand(NavCommand::Confirm);

    CHECK(ctrl.focusPane() == FocusPane::ConflictModal);
    CHECK(ctrl.conflictDialog().has_value());
    // Choice 0 = Merge (Keep Existing), Choice 1 = Merge (Overwrite Files), Choice 2 = Overwrite
    CHECK_EQ(ctrl.conflictDialog()->selectedIndex, 0);

    // Select Choice 1: Merge (Overwrite Files)
    ctrl.handleCommand(NavCommand::Down);
    CHECK_EQ(ctrl.conflictDialog()->selectedIndex, 1);
    ctrl.handleCommand(NavCommand::Confirm);

    CHECK(ctrl.focusPane() == FocusPane::FileList);
    CHECK_EQ(dst.child("pack").child("keep.txt").readText().value(), std::string("KEEP"));
    CHECK_EQ(dst.child("pack").child("shared.txt").readText().value(), std::string("NEW"));
    CHECK_EQ(dst.child("pack").child("extra.txt").readText().value(), std::string("EXTRA"));

    // Now paste again and pick Choice 2: Overwrite (Replace All) -> keep.txt gets removed!
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusedAction() == ActionKind::Paste);
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK(ctrl.focusPane() == FocusPane::ConflictModal);
    ctrl.handleCommand(NavCommand::Down); // 1
    ctrl.handleCommand(NavCommand::Down); // 2 (Overwrite)
    ctrl.handleCommand(NavCommand::Confirm);

    CHECK(!dst.child("pack").child("keep.txt").exists().value());
    CHECK_EQ(dst.child("pack").child("shared.txt").readText().value(), std::string("NEW"));
}

KITFS_TEST(BrowserCreateNewFolderAction) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);
    CHECK(fs.addMount({ "local", "Local", root.uriString(), false, std::nullopt, false, std::nullopt }).ok());

    BrowserController ctrl(fs);
    CHECK(ctrl.openPath(root.uriString()));
    CHECK(ctrl.isActionEnabled(ActionKind::NewFolder));

    // Activate NewFolder action -> opens NewFolderModal
    ctrl.activateAction(ActionKind::NewFolder);
    CHECK(ctrl.focusPane() == FocusPane::NewFolderModal);
    CHECK(ctrl.newFolderDialog().has_value());
    CHECK(ctrl.wantsTextInput());

    // Empty name is rejected with inline error
    CHECK(!ctrl.confirmNewFolderModal());
    CHECK(!ctrl.newFolderDialog()->errorMessage.empty());

    // Invalid name containing '/' is rejected
    for (char ch : std::string("bad/name")) ctrl.handleTextInput(ch);
    CHECK(!ctrl.confirmNewFolderModal());
    CHECK(!ctrl.newFolderDialog()->errorMessage.empty());

    // Clear and enter a valid folder name
    while (!ctrl.newFolderDialog()->folderName.empty()) ctrl.handleTextBackspace();
    for (char ch : std::string("Movies 2026")) ctrl.handleTextInput(ch);
    CHECK(ctrl.confirmNewFolderModal());
    CHECK(ctrl.focusPane() == FocusPane::FileList);
    CHECK(!ctrl.newFolderDialog().has_value());
    CHECK(root.child("Movies 2026").exists().value());
    CHECK_EQ(ctrl.focusedRow()->label, std::string("Movies 2026"));
}
