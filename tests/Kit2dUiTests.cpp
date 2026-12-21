#include "TestHarness.hpp"

#include "kitfs/kitfs.hpp"
#include "kitfs/ui/ui.hpp"

#if KITFS_TEST_EXTERNAL_BACKEND
#include <kit2d/platform/Backend.hpp>
#include <kit2d/scene.hpp>
#endif

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_set>

using namespace kitfs;
using namespace kitfs::ui;

namespace {

    struct TempDir {
        std::filesystem::path root;

        TempDir() {
            static std::atomic<int> counter { 0 };
            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            root = std::filesystem::temp_directory_path() /
                ("kitfs-ui-test-" + std::to_string(now) + "-" + std::to_string(++counter));
            std::filesystem::create_directories(root);
        }

        ~TempDir() {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    };

    class ProtectedMockFtp final : public VfsBackend {
    public:
        bool rejectConnections { false };
        ProtectedMockFtp() {
            dirs.insert("/");
            files["/secret_rom.nes"] = { 'N', 'E', 'S', '!' };
        }

        std::string name() const override { return "ftp"; }
        BackendCapabilities capabilities() const noexcept override {
            BackendCapabilities c;
            c.requiresConnection = true;
            return c;
        }
        bool buffersWritesUntilClose() const noexcept override { return true; }

        Result<void> connect(const Uri& endpoint, const std::optional<Credentials>& creds) override {
            if (rejectConnections || !creds.has_value() || creds->username != "tv" || creds->password != "42")
                return Error::make(ErrorCode::AuthRequired, "FTP login required");
            connected.insert(endpoint.endpointKey());
            return Result<void>::success();
        }
        void disconnect(const std::string& key) override { connected.erase(key); }
        bool isConnected(const std::string& key) const override { return connected.count(key) > 0; }

        Result<std::vector<Entry>> list(
            const Uri& directory,
            const std::optional<Credentials>& creds
        ) override {
            if (!creds.has_value() || creds->username != "tv" || creds->password != "42")
                return Error::make(ErrorCode::AuthRequired, "FTP login required");
            std::vector<Entry> out;
            if (directory.path() == "/") {
                for (const auto& [p, data] : files) {
                    Entry e;
                    e.name = p.substr(1);
                    e.uri = directory.withoutCredentials().withPath(p).toString(false);
                    e.type = EntryType::File;
                    e.size = data.size();
                    out.push_back(std::move(e));
                }
            }
            return out;
        }

        Result<Entry> stat(const Uri& target, const std::optional<Credentials>& creds) override {
            if (!creds.has_value() || creds->username != "tv" || creds->password != "42")
                return Error::make(ErrorCode::AuthRequired, "FTP login required");
            if (dirs.count(target.path())) {
                Entry e;
                e.name = "/";
                e.uri = target.withoutCredentials().toString(false);
                e.type = EntryType::Directory;
                return e;
            }
            if (auto it = files.find(target.path()); it != files.end()) {
                Entry e;
                e.name = target.filename();
                e.uri = target.withoutCredentials().toString(false);
                e.type = EntryType::File;
                e.size = it->second.size();
                return e;
            }
            return Error::make(ErrorCode::NotFound, "Not found");
        }

        Result<std::unique_ptr<InputStream>> openRead(
            const Uri& target,
            const std::optional<Credentials>& creds
        ) override {
            if (!creds.has_value() || creds->username != "tv" || creds->password != "42")
                return Error::make(ErrorCode::AuthRequired, "FTP login required");
            auto it = files.find(target.path());
            if (it == files.end())
                return Error::make(ErrorCode::NotFound, "Not found");
            return std::unique_ptr<InputStream>(new MemoryInputStream(it->second));
        }

        Result<std::unique_ptr<OutputStream>> openWrite(
            const Uri& target,
            WriteMode mode,
            const std::optional<Credentials>& creds
        ) override {
            return std::unique_ptr<OutputStream>(new MemoryOutputStream(
                [this, target, mode, creds](std::vector<std::uint8_t>&& d) {
                    return writeAllBytes(target, mode, d, creds);
                }
            ));
        }

        Result<void> writeAllBytes(
            const Uri& target,
            WriteMode,
            std::span<const std::uint8_t> data,
            const std::optional<Credentials>& creds
        ) override {
            if (!creds.has_value() || creds->username != "tv" || creds->password != "42")
                return Error::make(ErrorCode::AuthRequired, "FTP login required");
            files[target.path()] = std::vector<std::uint8_t>(data.begin(), data.end());
            return Result<void>::success();
        }

        Result<void> mkdir(const Uri&, const std::optional<Credentials>&) override {
            return Result<void>::success();
        }
        Result<void> remove(const Uri&, bool, const std::optional<Credentials>&) override {
            return Result<void>::success();
        }
        Result<void> rename(const Uri&, const Uri&, const std::optional<Credentials>&) override {
            return Result<void>::success();
        }

    private:
        std::unordered_set<std::string> connected;
        std::unordered_set<std::string> dirs;
        std::map<std::string, std::vector<std::uint8_t>> files;
    };

} // namespace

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

KITFS_TEST(CustomActionRetriesItsStableIdAfterAuthentication) {
    TempDir tmp;
    FileSystem fs;
    auto backend = std::make_shared<ProtectedMockFtp>();
    fs.registerBackend("ftp", backend);
    const auto uri = Uri::parse("ftp://nas.tv/").value();
    fs.credentials().setForUri(uri, {"tv", "42", "", false}, false);
    BrowserOptions options;
    options.actions = Actions::NONE;
    int calls = 0;
    options.customActions = {{"play", "Play", [&](Resource file) {
        CHECK_EQ(file.readText().value(), std::string("NES!"));
        const auto local = file.materializeToLocalFile(tmp.root);
        CHECK(local.ok());
        CHECK(local->isTemporary());
        CHECK(local->path().parent_path() == tmp.root / "kitfs-cache");
        CHECK(local->path().extension() == ".nes");
        ++calls;
    }}};
    BrowserController controller(fs, std::move(options));
    controller.setAutoDiscoveryEnabled(false);
    CHECK(controller.openUri(uri));
    for (std::size_t i = 0; i < controller.rows().size(); ++i)
        if (controller.rows()[i].label == "secret_rom.nes") controller.focusFileRow(static_cast<int>(i));
    fs.disconnect(uri);
    fs.credentials().removeForUri(uri);
    backend->rejectConnections = true;
    CHECK(!controller.activateCustomAction("play"));
    CHECK(controller.credentialsDialog().has_value());
    backend->rejectConnections = false;
    controller.focusCredentialField(CredentialsDialogState::Field::Username);
    for (int i = 0; i < 20; ++i) controller.handleTextBackspace();
    controller.handleTextInput('t'); controller.handleTextInput('v');
    controller.focusCredentialField(CredentialsDialogState::Field::Password);
    for (int i = 0; i < 20; ++i) controller.handleTextBackspace();
    controller.handleTextInput('4'); controller.handleTextInput('2');
    controller.confirmCredentialsModal();
    CHECK_EQ(calls, 1);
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

    // Left stays safely in FileList (strict Up/Down file navigation)
    ctrl.handleCommand(NavCommand::Left);
    CHECK(ctrl.focusPane() == FocusPane::FileList);
    CHECK_EQ(ctrl.focusedRowIndex(), 2);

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

KITFS_TEST(TvCredentialsModalReconnectAndProtocolAgnosticOpen) {
    FileSystem fs;
    auto mockFtp = std::make_shared<ProtectedMockFtp>();
    fs.registerBackend("ftp", mockFtp);
    CHECK(fs.addMount({ "ftp", "Retro NAS", "ftp://nas.tv/", true, std::nullopt, false, std::nullopt }).ok());

    std::string openedContent;
    BrowserController ctrl(fs);
    ctrl.setCallbacks({
        .onOpenFile = [&](Resource resource) {
            // Host app reads directly from Resource with ZERO knowledge of FTP!
            openedContent = resource.readText().value();
        }
    });

    // At Sources root -> Confirm on "Retro NAS" triggers CredentialsModal automatically
    CHECK(ctrl.isAtSourcesRoot());
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK(ctrl.focusPane() == FocusPane::CredentialsModal);
    CHECK(ctrl.credentialsDialog().has_value());

    // Enter username "tv" via text input
    ctrl.handleTextInput('t');
    ctrl.handleTextInput('v');
    // Move to Password field and enter "42"
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleTextInput('4');
    ctrl.handleTextInput('2');
    // Move to Connect button and confirm -> reconnects & opens FTP directory automatically!
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleCommand(NavCommand::Confirm);

    CHECK(ctrl.focusPane() == FocusPane::FileList);
    CHECK(!ctrl.isAtSourcesRoot());
    // Rows: [0]="..", [1]="secret_rom.nes"
    CHECK_EQ(ctrl.rows().size(), static_cast<std::size_t>(2));
    ctrl.handleCommand(NavCommand::Down);
    CHECK_EQ(ctrl.focusedRow()->label, std::string("secret_rom.nes"));

    // Click file -> host app callback reads "NES!" transparently
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK_EQ(openedContent, std::string("NES!"));
}

KITFS_TEST(TvSelectDirectoryModeAndRequestOpenFileAuth) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);
    auto nesDir = root.child("nes_roms");
    CHECK(nesDir.mkdir().ok());
    CHECK(nesDir.child("contra.nes").writeText("NES_ROM").ok());
    CHECK(fs.addMount({ "local", "Local", root.uriString(), false, std::nullopt, false, std::nullopt }).ok());

    std::string selectedDirUri;
    bool openFileCalled = false;
    BrowserController ctrl(fs);
    ctrl.setMode(BrowserMode::SelectDirectory);
    ctrl.setHeaderTitle("SET ROMS FOLDER: FCEUMM");
    ctrl.setSelectDirectoryLabel("Use as FCEUmm ROMs Folder");
    ctrl.setCallbacks({
        .onOpenFile = [&](Resource) { openFileCalled = true; },
        .onSelectDirectory = [&](Resource dir) { selectedDirUri = dir.uriString(); }
    });

    CHECK(ctrl.openPath(root.uriString()));
    // Rows: [0]=SelectCurrentDirectory, [1]="..", [2]="nes_roms"
    CHECK_EQ(ctrl.rows().size(), static_cast<std::size_t>(3));
    CHECK(ctrl.rows()[0].kind == BrowserRow::Kind::SelectCurrentDirectory);

    // Move to "nes_roms" (index 2) and enter it
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleCommand(NavCommand::Down);
    CHECK_EQ(ctrl.focusedRow()->label, std::string("nes_roms"));
    ctrl.handleCommand(NavCommand::Confirm);

    // Inside nes_roms: [0]=SelectCurrentDirectory, [1]="..", [2]="contra.nes"
    CHECK_EQ(ctrl.rows().size(), static_cast<std::size_t>(3));
    CHECK(ctrl.rows()[0].kind == BrowserRow::Kind::SelectCurrentDirectory);

    // Confirming a regular file in SelectDirectory mode must NOT invoke onOpenFile
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleCommand(NavCommand::Down);
    CHECK_EQ(ctrl.focusedRow()->label, std::string("contra.nes"));
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK(!openFileCalled);
    CHECK(selectedDirUri.empty());

    // Move back up to row 0 (SelectCurrentDirectory) and confirm -> selects nes_roms!
    ctrl.handleCommand(NavCommand::Up);
    ctrl.handleCommand(NavCommand::Up);
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK_EQ(selectedDirUri, nesDir.uriString());

    // Also test selectTargetDirectory() when focused on a subdirectory from parent
    selectedDirUri.clear();
    CHECK(ctrl.openPath(root.uriString()));
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleCommand(NavCommand::Down); // focused on "nes_roms"
    CHECK(ctrl.selectTargetDirectory());
    CHECK_EQ(selectedDirUri, nesDir.uriString());

    // Test requestOpenFile triggering CredentialsModal on protected remote FTP
    auto mockFtp = std::make_shared<ProtectedMockFtp>();
    fs.registerBackend("ftp", mockFtp);
    std::string openedRemote;
    ctrl.setMode(BrowserMode::BrowseFiles);
    ctrl.setCallbacks({
        .onOpenFile = [&](Resource res) { openedRemote = res.readText().value(); }
    });
    auto remoteUri = Uri::parse("ftp://nas.tv/secret_rom.nes").value();
    CHECK(!ctrl.requestOpenFile(remoteUri));
    CHECK(ctrl.focusPane() == FocusPane::CredentialsModal);

    ctrl.handleTextInput('t');
    ctrl.handleTextInput('v');
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleTextInput('4');
    ctrl.handleTextInput('2');
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK_EQ(openedRemote, std::string("NES!"));

    // Test AddSourceAction row at Sources root
    bool addSourceTriggered = false;
    ctrl.setCallbacks({
        .onRequestAddSource = [&]() {
            addSourceTriggered = true;
            CHECK(fs.addMount({ "smb_nas", "SMB NAS", "smb://192.168.1.50/Games", false, std::nullopt, false, std::nullopt }).ok());
        }
    });
    ctrl.openSourcesRoot();
    CHECK(!ctrl.rows().empty());
    CHECK(ctrl.rows().back().kind == BrowserRow::Kind::AddSourceAction);
    ctrl.activateFileRow(static_cast<int>(ctrl.rows().size()) - 1);
    CHECK(addSourceTriggered);
    ctrl.openSourcesRoot();
    bool foundSmbMount = false;
    for (const auto& r : ctrl.rows()) {
        if (r.kind == BrowserRow::Kind::MountRoot && r.mountId == "smb_nas") {
            foundSmbMount = true;
        }
    }
    CHECK(foundSmbMount);
}

KITFS_TEST(AutoListLanServersAndSaveCredentialsModalAutoReconnect) {
    TempDir tmp;
    const auto vaultPath = tmp.root / "credentials.vault";

    class MockLanProvider final : public DiscoveryProvider {
    public:
        std::string name() const override { return "Bonjour"; }
        std::vector<DiscoveredServer> discover(
            const std::vector<Protocol>&,
            std::chrono::milliseconds,
            const std::atomic<bool>&
        ) override {
            return {
                DiscoveredServer {
                    "disc_ftp_lan", "Media Box FTP", Protocol::Ftp,
                    "192.168.1.90", "mediabox.local", 21, "/", "Bonjour"
                }
            };
        }
    };

    auto mockFtp = std::make_shared<ProtectedMockFtp>();

    // Session 1: auto-list server -> sign in with Save Credentials checked ON!
    {
        FileSystem fs;
        fs.registerBackend("ftp", mockFtp);
        CHECK(fs.credentials().enablePersistence(vaultPath).ok());
        fs.discovery().setProvider(std::make_shared<MockLanProvider>());

        BrowserController ctrl(fs);
        ctrl.setAutoDiscoveryEnabled(true);
        ctrl.openSourcesRoot();

        for (int i = 0; i < 60 && fs.discovery().isScanning(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ctrl.tick(0.016f);

        int discIdx = -1;
        for (int i = 0; i < static_cast<int>(ctrl.rows().size()); ++i) {
            if (ctrl.rows()[static_cast<std::size_t>(i)].kind == BrowserRow::Kind::DiscoveredServer &&
                ctrl.rows()[static_cast<std::size_t>(i)].label == "Media Box FTP") {
                discIdx = i;
                break;
            }
        }
        CHECK(discIdx >= 0);

        // Activating discovered server without saved credentials opens CredentialsModal with Save toggle!
        ctrl.activateFileRow(discIdx);
        CHECK(ctrl.focusPane() == FocusPane::CredentialsModal);
        CHECK(ctrl.credentialsDialog().has_value());
        CHECK(ctrl.credentialsDialog()->showSaveCredentials);
        CHECK(ctrl.credentialsDialog()->saveCredentials);

        // Type username "tv", Down -> password "42", Down -> SaveCredentials (keep ON), Down -> Connect!
        ctrl.handleTextInput('t');
        ctrl.handleTextInput('v');
        ctrl.handleCommand(NavCommand::Down); // Password
        ctrl.handleTextInput('4');
        ctrl.handleTextInput('2');
        ctrl.handleCommand(NavCommand::Down); // SaveCredentials
        CHECK(ctrl.credentialsDialog()->focusedField == CredentialsDialogState::Field::SaveCredentials);
        ctrl.handleCommand(NavCommand::Down); // Connect
        ctrl.handleCommand(NavCommand::Confirm);

        CHECK(ctrl.focusPane() == FocusPane::FileList);
        CHECK(!ctrl.isAtSourcesRoot());
        CHECK_EQ(ctrl.currentDirectory().toString(false), std::string("ftp://192.168.1.90/"));
    }

    // Session 2: fresh FileSystem loads vault -> discovered server shows SAVED and connects with ZERO prompt!
    {
        FileSystem fs2;
        fs2.registerBackend("ftp", mockFtp);
        CHECK(fs2.credentials().enablePersistence(vaultPath).ok());
        fs2.discovery().setProvider(std::make_shared<MockLanProvider>());

        BrowserController ctrl2(fs2);
        ctrl2.setAutoDiscoveryEnabled(true);
        ctrl2.openSourcesRoot();
        for (int i = 0; i < 60 && fs2.discovery().isScanning(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ctrl2.tick(0.016f);

        int discIdx = -1;
        for (int i = 0; i < static_cast<int>(ctrl2.rows().size()); ++i) {
            if (ctrl2.rows()[static_cast<std::size_t>(i)].kind == BrowserRow::Kind::DiscoveredServer) {
                discIdx = i;
                break;
            }
        }
        CHECK(discIdx >= 0);
        CHECK(ctrl2.rows()[static_cast<std::size_t>(discIdx)].hasSavedCredentials);

        ctrl2.activateFileRow(discIdx);
        CHECK(ctrl2.focusPane() == FocusPane::FileList);
        CHECK(!ctrl2.isAtSourcesRoot());
        CHECK_EQ(ctrl2.currentDirectory().toString(false), std::string("ftp://192.168.1.90/"));
    }
}

KITFS_TEST(HiddenFilesAreHiddenByDefaultAndToggleable) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);
    CHECK(root.child("Movie.mkv").writeText("MKV").ok());
    CHECK(root.child(".DS_Store").writeText("MAC").ok());
    CHECK(root.child("._Movie.mkv").writeText("APPLEDOUBLE").ok());
    CHECK(root.child(".hidden_dir").mkdir().ok());
    CHECK(root.child("Thumbs.db").writeText("WIN").ok());

    BrowserController ctrl(fs);
    CHECK(!ctrl.showHiddenFiles());
    CHECK(ctrl.openPath(root.uriString()));

    // Only Movie.mkv (and optional ".." parent link) should appear — zero hidden/junk files!
    bool sawMovie = false;
    bool sawHidden = false;
    for (const auto& r : ctrl.rows()) {
        if (r.kind != BrowserRow::Kind::Entry) continue;
        if (r.label == "Movie.mkv") sawMovie = true;
        if (r.label == ".DS_Store" || r.label == "._Movie.mkv" ||
            r.label == ".hidden_dir" || r.label == "Thumbs.db") {
            sawHidden = true;
        }
    }
    CHECK(sawMovie);
    CHECK(!sawHidden);

    // Toggling showHiddenFiles(true) reveals dotfiles immediately
    ctrl.setShowHiddenFiles(true);
    bool sawDotfile = false;
    for (const auto& r : ctrl.rows()) {
        if (r.kind == BrowserRow::Kind::Entry && r.label == ".DS_Store") {
            sawDotfile = true;
        }
    }
    CHECK(sawDotfile);
}

KITFS_TEST(FolderFavouritesListedOnPageOneAndPersisted) {
    TempDir tmp;
    const auto favFile = tmp.root / "favourites.cfg";

    // Session 1: Add subfolder to favourites via Actions Rail -> appears at row 0 of Page 1!
    std::string favUri;
    {
        FileSystem fs;
        CHECK(fs.favourites().enablePersistence(favFile).ok());
        auto root = fs.localResource(tmp.root);
        auto moviesDir = root.child("ActionMovies");
        CHECK(moviesDir.mkdir().ok());
        CHECK(moviesDir.child("DieHard.mkv").writeText("YIPPEE").ok());
        favUri = moviesDir.uriString();

        CHECK(fs.addMount({ "local", "Local", root.uriString(), false, std::nullopt, false, std::nullopt }).ok());

        BrowserController ctrl(fs);
        CHECK(ctrl.openPath(root.uriString()));

        // Focus "ActionMovies" row
        int dirIdx = -1;
        for (int i = 0; i < static_cast<int>(ctrl.rows().size()); ++i) {
            if (ctrl.rows()[static_cast<std::size_t>(i)].label == "ActionMovies") {
                dirIdx = i;
                break;
            }
        }
        CHECK(dirIdx >= 0);
        ctrl.focusFileRow(dirIdx);
        CHECK(!ctrl.isFavouriteTargetSaved());

        // Right -> ActionsRail -> Favourite -> Confirm!
        ctrl.activateAction(ActionKind::Favourite);
        CHECK(ctrl.isFavouriteTargetSaved());
        CHECK(ctrl.rows()[static_cast<std::size_t>(dirIdx)].isFavourite);

        // Return to Page 1 (Sources Root) -> ActionMovies MUST appear at top of Page 1!
        ctrl.openSourcesRoot();
        CHECK(!ctrl.rows().empty());
        CHECK(ctrl.rows()[0].kind == BrowserRow::Kind::FavouriteFolder);
        CHECK_EQ(ctrl.rows()[0].label, std::string("ActionMovies"));
        CHECK_EQ(ctrl.rows()[0].uri, favUri);

        // Activating row 0 opens directly inside ActionMovies!
        ctrl.activateFileRow(0);
        CHECK(!ctrl.isAtSourcesRoot());
        CHECK_EQ(ctrl.currentDirectory().toString(false), favUri);
    }

    // Session 2: Reload into brand-new FileSystem -> favourite persists on Page 1, then Unfavourite removes it!
    {
        FileSystem fs2;
        CHECK(fs2.favourites().enablePersistence(favFile).ok());
        BrowserController ctrl2(fs2);
        ctrl2.openSourcesRoot();
        CHECK(!ctrl2.rows().empty());
        CHECK(ctrl2.rows()[0].kind == BrowserRow::Kind::FavouriteFolder);
        CHECK_EQ(ctrl2.rows()[0].label, std::string("ActionMovies"));

        // Enter ActionMovies, then toggle Favourite (Unfavourite) for current directory!
        ctrl2.activateFileRow(0);
        CHECK(ctrl2.isFavouriteTargetSaved());
        ctrl2.activateAction(ActionKind::Favourite);
        CHECK(!ctrl2.isFavouriteTargetSaved());

        ctrl2.openSourcesRoot();
        bool stillFav = false;
        for (const auto& r : ctrl2.rows()) {
            if (r.kind == BrowserRow::Kind::FavouriteFolder) stillFav = true;
        }
        CHECK(!stillFav);
    }
}

KITFS_TEST(CopyPathActionAndAsyncProgressForSlowOpenAndCopy) {
    TempDir tmp;

    class SlowMockSmb final : public VfsBackend {
    public:
        SlowMockSmb() {
            bigFile.resize(300 * 1024, 0x5Au);
        }
        std::string name() const override { return "smb"; }
        BackendCapabilities capabilities() const noexcept override { return {}; }
        bool buffersWritesUntilClose() const noexcept override { return false; }

        Result<void> connect(const Uri&, const std::optional<Credentials>&) override {
            return Result<void>::success();
        }
        void disconnect(const std::string&) override {}
        bool isConnected(const std::string&) const override { return true; }

        Result<std::vector<Entry>> list(const Uri& dir, const std::optional<Credentials>&) override {
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            std::vector<Entry> out;
            if (dir.path() == "/Movies") {
                Entry e;
                e.name = "Big.mkv";
                e.uri = dir.withoutCredentials().withPath("/Movies/Big.mkv").toString(false);
                e.type = EntryType::File;
                e.size = bigFile.size();
                out.push_back(std::move(e));
            }
            return out;
        }

        Result<Entry> stat(const Uri& target, const std::optional<Credentials>&) override {
            if (target.path() == "/Movies") {
                Entry e;
                e.name = "Movies";
                e.uri = target.withoutCredentials().toString(false);
                e.type = EntryType::Directory;
                return e;
            }
            if (target.path() == "/Movies/Big.mkv") {
                Entry e;
                e.name = "Big.mkv";
                e.uri = target.withoutCredentials().toString(false);
                e.type = EntryType::File;
                e.size = bigFile.size();
                return e;
            }
            return Error::make(ErrorCode::NotFound, "Not found");
        }

        Result<std::unique_ptr<InputStream>> openRead(const Uri& target, const std::optional<Credentials>&) override {
            if (target.path() != "/Movies/Big.mkv") {
                return Error::make(ErrorCode::NotFound, "Not found");
            }
            class SlowStream final : public InputStream {
            public:
                explicit SlowStream(const std::vector<std::uint8_t>& d) : data(d) {}
                Result<std::size_t> read(void* buf, std::size_t count) override {
                    if (pos >= data.size()) return static_cast<std::size_t>(0);
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                    const std::size_t n = std::min(count, data.size() - pos);
                    std::memcpy(buf, data.data() + pos, n);
                    pos += n;
                    return n;
                }
                std::optional<std::uint64_t> size() const noexcept override { return data.size(); }
                bool canSeek() const noexcept override { return true; }
                Result<std::uint64_t> seek(std::uint64_t offset) override {
                    pos = static_cast<std::size_t>(std::min<std::uint64_t>(offset, data.size()));
                    return static_cast<std::uint64_t>(pos);
                }
                std::uint64_t tell() const noexcept override { return pos; }
                const std::vector<std::uint8_t>& data;
                std::size_t pos { 0 };
            };
            return std::unique_ptr<InputStream>(new SlowStream(bigFile));
        }

        Result<std::unique_ptr<OutputStream>> openWrite(const Uri&, WriteMode, const std::optional<Credentials>&) override {
            return Error::make(ErrorCode::UnsupportedOperation, "Read-only");
        }
        Result<void> mkdir(const Uri&, const std::optional<Credentials>&) override { return Result<void>::success(); }
        Result<void> remove(const Uri&, bool, const std::optional<Credentials>&) override { return Result<void>::success(); }
        Result<void> rename(const Uri&, const Uri&, const std::optional<Credentials>&) override { return Result<void>::success(); }

        std::vector<std::uint8_t> bigFile;
    };

    FileSystem fs;
    auto slowSmb = std::make_shared<SlowMockSmb>();
    fs.registerBackend("smb", slowSmb);

    auto localDest = fs.localResource(tmp.root).child("dest");
    CHECK(localDest.mkdir().ok());

    std::string clipboardText;
    BrowserController ctrl(fs);
    ctrl.setAsyncOperationsEnabled(true);
    ctrl.setCallbacks({
        .onCopyPathToClipboard = [&](const std::string& p) {
            clipboardText = p;
            return true;
        }
    });

    // 1. Slow remote folder open returns IMMEDIATELY (non-blocking) with BusyModal!
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(ctrl.openPath("smb://slownas/Movies"));
    const auto openCallMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0
    ).count();
    CHECK(openCallMs < 45);
    CHECK(ctrl.isBusy());
    CHECK(ctrl.focusPane() == FocusPane::BusyModal);
    CHECK(ctrl.busyDialog().has_value());
    CHECK(ctrl.busyDialog()->kind == BusyOperationKind::OpeningFolder);

    // Other navigation commands are safely ignored while BusyModal is active
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusPane() == FocusPane::BusyModal);

    // Tick until async folder listing completes
    for (int i = 0; i < 60 && ctrl.isBusy(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ctrl.tick(0.016f);
    }
    CHECK(!ctrl.isBusy());
    CHECK(ctrl.focusPane() == FocusPane::FileList);

    // Focus Big.mkv and test ActionKind::CopyPath!
    int fileIdx = -1;
    for (int i = 0; i < static_cast<int>(ctrl.rows().size()); ++i) {
        if (ctrl.rows()[static_cast<std::size_t>(i)].label == "Big.mkv") {
            fileIdx = i;
            break;
        }
    }
    CHECK(fileIdx >= 0);
    ctrl.focusFileRow(fileIdx);
    ctrl.activateAction(ActionKind::CopyPath);
    CHECK_EQ(clipboardText, std::string("smb://slownas/Movies/Big.mkv"));
    CHECK_EQ(ctrl.lastCopiedPath(), std::string("smb://slownas/Movies/Big.mkv"));

    // 2. Copy Big.mkv to local dest asynchronously -> observe live progress & blocking BusyModal!
    ctrl.activateAction(ActionKind::Copy);
    CHECK(ctrl.openPath(localDest.uriString()));
    for (int i = 0; i < 50 && ctrl.isBusy(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ctrl.tick(0.016f);
    }
    CHECK(!ctrl.isBusy());

    ctrl.activateAction(ActionKind::Paste);
    CHECK(ctrl.isBusy());
    CHECK(ctrl.focusPane() == FocusPane::BusyModal);

    bool sawCopyingProgress = false;
    bool sawNonZeroBytes = false;
    for (int i = 0; i < 150 && ctrl.isBusy(); ++i) {
        if (ctrl.busyDialog().has_value() && ctrl.busyDialog()->kind == BusyOperationKind::Copying) {
            sawCopyingProgress = true;
            if (ctrl.busyDialog()->bytesCompleted > 0 && ctrl.busyDialog()->totalBytes == slowSmb->bigFile.size()) {
                sawNonZeroBytes = true;
            }
        }
        // Verify other UI commands stay blocked while copying
        ctrl.handleCommand(NavCommand::Down);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ctrl.tick(0.016f);
    }
    CHECK(!ctrl.isBusy());
    CHECK(sawCopyingProgress);
    CHECK(sawNonZeroBytes);
    CHECK(localDest.child("Big.mkv").exists().value());
    CHECK_EQ(localDest.child("Big.mkv").stat().value().size, slowSmb->bigFile.size());

    // 3. Test Copy Path on local file returns native local filesystem path
    for (int i = 0; i < 40 && ctrl.isBusy(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ctrl.tick(0.016f);
    }
    int localBigIdx = -1;
    for (int i = 0; i < static_cast<int>(ctrl.rows().size()); ++i) {
        if (ctrl.rows()[static_cast<std::size_t>(i)].label == "Big.mkv") {
            localBigIdx = i;
            break;
        }
    }
    CHECK(localBigIdx >= 0);
    ctrl.focusFileRow(localBigIdx);
    ctrl.activateAction(ActionKind::CopyPath);
    CHECK_EQ(clipboardText, (tmp.root / "dest" / "Big.mkv").string());
}

#if KITFS_TEST_EXTERNAL_BACKEND

namespace {
    struct MockKit2dState {
        int drawGeometryCalls { 0 };
        int totalVertices { 0 };
        int presents { 0 };
        int frame { 0 };
    } gMockState;

    class HeadlessRenderer final : public kit2d::platform::RenderDevice {
    public:
        std::unique_ptr<kit2d::platform::TextureResource> loadTexture(const char*) override {
            return std::make_unique<kit2d::platform::TextureResource>(kit2d::Point { 16, 16 });
        }
        std::unique_ptr<kit2d::platform::TextureResource> createSolidTexture(
            kit2d::Point size,
            kit2d::Color
        ) override {
            return std::make_unique<kit2d::platform::TextureResource>(size);
        }
        void setTarget(const kit2d::platform::TextureResource*) override {}
        void setClipRect(const kit2d::Rect*) override {}
        void setColor(kit2d::Color) override {}
        kit2d::Point getOutputSize() const override { return { 1280, 720 }; }
        void clear() override {}
        void drawTexture(
            const kit2d::platform::TextureResource&,
            const kit2d::Rect&,
            const kit2d::Rect&
        ) override {}
        void drawGeometry(
            const kit2d::platform::TextureResource&,
            const kit2d::Vertex*,
            int vertexCount,
            const int*,
            int indexCount,
            kit2d::BlendMode
        ) override {
            if (vertexCount > 0 && indexCount > 0) {
                ++gMockState.drawGeometryCalls;
                gMockState.totalVertices += vertexCount;
            }
        }
        void drawPoint(int, int) override {}
        void drawLine(int, int, int, int) override {}
        void drawRect(const kit2d::Rect&) override {}
        void fillRect(const kit2d::Rect&) override {}
        void present() override { ++gMockState.presents; }
    };

    class HeadlessDisplay final : public kit2d::platform::Display {
    public:
        kit2d::Rect getBounds() const override { return { 0, 0, 1280, 720 }; }
        kit2d::platform::RenderDevice& getRenderer() override { return renderer; }
        bool pollInput(kit2d::platform::InputWriter& input) override {
            ++gMockState.frame;
            // Drive real kit2d controller + keyboard events across frames!
            if (gMockState.frame == 1) {
                input.setControllerConnected(0, true);
                input.setControllerPressed(0, kit2d::ControllerButton::DPadDown, true);
            } else if (gMockState.frame == 2) {
                input.setControllerPressed(0, kit2d::ControllerButton::DPadDown, false);
                input.setControllerPressed(0, kit2d::ControllerButton::DPadRight, true);
            } else if (gMockState.frame == 3) {
                input.setControllerPressed(0, kit2d::ControllerButton::DPadRight, false);
                input.setKeyPressed(kit2d::Key::Right, true);
            } else if (gMockState.frame == 4) {
                input.setKeyPressed(kit2d::Key::Right, false);
            }
            return gMockState.frame < 5;
        }
    private:
        HeadlessRenderer renderer;
    };
} // namespace

namespace kit2d::platform {
    void initialize(std::uint32_t) {}
    void shutdown() noexcept {}
    void delay(int) {}
    double timeSeconds() { return static_cast<double>(gMockState.frame) / 60.0; }
    int countDisplays() { return 1; }
    Rect getDisplayBounds(int) { return { 0, 0, 1280, 720 }; }
    std::unique_ptr<Display> openDisplay(const char*, const Rect&, std::uint32_t, InputWriter&) {
        return std::make_unique<HeadlessDisplay>();
    }
    std::shared_ptr<const std::vector<float>> loadSoundSamples(const char*) {
        return std::make_shared<std::vector<float>>();
    }
} // namespace kit2d::platform

KITFS_TEST(Utf8CyrillicAndGreekFontLookupAndTruncation) {
    // Codepoint counting & safe UTF-8 truncation (never splits multibyte sequences!)
    const std::string cyrillic = "Матрица_1999.mkv";
    CHECK_EQ(countUtf8Codepoints(cyrillic), static_cast<std::size_t>(16));
    CHECK_EQ(truncateUtf8(cyrillic, 10), std::string("Матрица..."));
    CHECK(isValidUtf8(truncateUtf8(cyrillic, 10)));
    CHECK_EQ(truncateUtf8(cyrillic, 3), std::string("Мат"));
    CHECK(isValidUtf8(truncateUtf8(cyrillic, 3)));

    const std::string greek = "Ταινία.mkv";
    CHECK_EQ(countUtf8Codepoints(greek), static_cast<std::size_t>(10));

    // Cyrillic & Greek letters must resolve to real distinct glyphs, NOT '?'
    const auto& qGlyph = lookupGlyph5x7(U'?');
    const auto& cyrD = lookupGlyph5x7(0x0414); // Д
    const auto& cyrZh = lookupGlyph5x7(0x0416); // Ж
    const auto& cyrYa = lookupGlyph5x7(0x044F); // я
    const auto& grOmega = lookupGlyph5x7(0x03A9); // Ω
    const auto& grDelta = lookupGlyph5x7(0x0394); // Δ

    CHECK(cyrD != qGlyph);
    CHECK(cyrZh != qGlyph);
    CHECK(cyrYa != qGlyph);
    CHECK(grOmega != qGlyph);
    CHECK(grDelta != qGlyph);
    CHECK(cyrD != cyrZh);
    CHECK(grOmega != grDelta);
}

KITFS_TEST(Kit2dStageAndSpriteBatchFullRenderPass) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);
    CHECK(root.child("roms").mkdir().ok());
    CHECK(root.child("mario.nes").writeText("NES").ok());
    CHECK(root.child("Матрица.mkv").writeText("MKV").ok());
    CHECK(root.child("Ταινία.mkv").writeText("MKV").ok());

    gMockState = {};
    kit2d::Kit kit { kit2d::Flags::INIT_VIDEO | kit2d::Flags::INIT_GAMECONTROLLER };
    kit2d::Window window { "KitFS Test", 0, 0, 1280, 720, 0 };
    kit2d::Application app { window };

    auto stage = std::make_unique<BrowserStage>(app, fs);
    CHECK(stage->controller().openPath(root.uriString()));
    auto* stagePtr = stage.get();

    app.setStage(std::move(stage));
    app.play();

    // Frame 1 pressed DPadDown (focused "roms"), Frame 2 pressed DPadRight (entered ActionsRail at Copy),
    // Frame 3 pressed Key::Right (stepped to Cut)!
    CHECK(stagePtr->controller().focusPane() == FocusPane::ActionsRail);
    CHECK(stagePtr->controller().focusedAction() == ActionKind::Cut);
    CHECK(gMockState.presents >= 4);
    CHECK(gMockState.drawGeometryCalls >= 4);
    CHECK(gMockState.totalVertices > 100);
}

KITFS_TEST(PhoneTapNavigateDragScrollAndLongPressActionsMenu) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);
    auto targetDir = root.child("dest");
    CHECK(targetDir.mkdir().ok());
    CHECK(root.child("alpha.mkv").writeText("ALPHA_DATA").ok());
    CHECK(root.child("beta.mkv").writeText("BETA_DATA").ok());
    for (int i = 0; i < 16; ++i) {
        CHECK(root.child("clip_" + std::to_string(i + 10) + ".mkv").writeText("CLIP").ok());
    }

    gMockState = {};
    kit2d::Kit kit { kit2d::Flags::INIT_VIDEO };
    kit2d::Window window { "KitFS Phone Test", 0, 0, 480, 860, 0 };
    kit2d::Graphics graphics;
    kit2d::SpriteBatch batch { 2048 };

    BrowserView view(fs);
    view.prepare();
    view.setLongPressDuration(0.45f);

    std::string openedFile;
    view.controller().setCallbacks({
        .onOpenFile = [&](Resource r) { openedFile = r.displayName(); }
    });
    CHECK(view.controller().openPath(root.uriString()));

    const kit2d::Rect phoneBounds { 0, 0, 480, 860 };
    auto renderPhone = [&]() {
        batch.begin(graphics);
        view.render(batch, phoneBounds);
        batch.end();
    };
    renderPhone();

    // 1. Portrait bounds auto-enable Phone layout (no TV Actions Rail)
    CHECK(view.isPhoneLayout());

    // Helper: center Y of visible row slot (0-based from scrollOffset)
    // pad=12, headerH=84 -> contentY=90 -> listInnerY=132, rowH=56
    auto rowCenterY = [](int visibleSlot) -> float {
        return 132.0f + (static_cast<float>(visibleSlot) + 0.5f) * 56.0f;
    };

    // Rows in root: [0]="..", [1]="dest", [2]="alpha.mkv", [3]="beta.mkv", ...
    CHECK_EQ(view.controller().rows()[1].label, std::string("dest"));
    CHECK_EQ(view.controller().rows()[2].label, std::string("alpha.mkv"));

    // 2. Tap on folder "dest" (slot 1) -> navigates inside "dest"!
    view.handleTouchInput(TouchPhase::Down, 200.0f, rowCenterY(1));
    view.tick(0.05f);
    view.handleTouchInput(TouchPhase::Up, 200.0f, rowCenterY(1));
    CHECK_EQ(view.controller().currentDirectory().filename(), std::string("dest"));
    renderPhone();

    // 3. Tap Phone Header "< BACK" button (x=12..110, y=11..41) -> navigates back up to root!
    view.handleTouchInput(TouchPhase::Down, 50.0f, 25.0f);
    view.tick(0.03f);
    view.handleTouchInput(TouchPhase::Up, 50.0f, 25.0f);
    CHECK_EQ(view.controller().currentDirectory().toString(false), root.uriString());
    renderPhone();

    // 4. Tap on file "alpha.mkv" (slot 2) -> opens file immediately!
    view.handleTouchInput(TouchPhase::Down, 200.0f, rowCenterY(2));
    view.tick(0.05f);
    view.handleTouchInput(TouchPhase::Up, 200.0f, rowCenterY(2));
    CHECK_EQ(openedFile, std::string("alpha.mkv"));
    openedFile.clear();

    // 5. Finger drag-scroll: moving finger > rowH scrolls list AND cancels long-press + tap!
    CHECK_EQ(view.controller().scrollOffset(), 0);
    view.handleTouchInput(TouchPhase::Down, 200.0f, 500.0f);
    view.handleTouchInput(TouchPhase::Move, 200.0f, 430.0f); // -70px -> scrolls down 1 row
    view.handleTouchInput(TouchPhase::Move, 200.0f, 360.0f); // -140px -> scrolls down 2 rows
    view.tick(0.60f); // Even holding > 0.45s after dragging MUST NOT open ContextMenu!
    CHECK(view.controller().focusPane() == FocusPane::FileList);
    view.handleTouchInput(TouchPhase::Up, 200.0f, 360.0f);
    CHECK(openedFile.empty());
    CHECK(view.controller().scrollOffset() >= 2);

    // Scroll back to top so slot 2 is "alpha.mkv" again
    view.controller().scrollByRows(-view.controller().scrollOffset());
    CHECK_EQ(view.controller().scrollOffset(), 0);
    renderPhone();

    // 6. Long-press (hold finger >= 0.45s) over "alpha.mkv" -> opens Context Actions sheet!
    view.handleTouchInput(TouchPhase::Down, 200.0f, rowCenterY(2));
    view.tick(0.20f);
    renderPhone(); // Renders hold progress bar on pressed row
    CHECK(view.controller().focusPane() == FocusPane::FileList); // Not yet!
    view.tick(0.30f); // Total 0.50s >= 0.45s -> opens ContextMenu!
    CHECK(view.controller().focusPane() == FocusPane::ContextMenu);
    CHECK(view.controller().contextMenu().has_value());
    CHECK_EQ(view.controller().contextMenu()->title, std::string("alpha.mkv"));
    renderPhone();

    // Lifting finger after long-press MUST NOT trigger a stray tap or open the file!
    view.handleTouchInput(TouchPhase::Up, 200.0f, rowCenterY(2));
    CHECK(view.controller().focusPane() == FocusPane::ContextMenu);
    CHECK(openedFile.empty());

    // Tap dimmed backdrop at top of screen -> dismisses ContextMenu!
    view.handleTouchInput(TouchPhase::Down, 200.0f, 40.0f);
    view.handleTouchInput(TouchPhase::Up, 200.0f, 40.0f);
    CHECK(view.controller().focusPane() == FocusPane::FileList);

    // 7. Long-press "alpha.mkv" again -> tap "Copy" in ContextMenu -> enter "dest" -> tap "PASTE HERE (1)"!
    view.handleTouchInput(TouchPhase::Down, 200.0f, rowCenterY(2));
    view.tick(0.50f);
    view.handleTouchInput(TouchPhase::Up, 200.0f, rowCenterY(2));
    CHECK(view.controller().focusPane() == FocusPane::ContextMenu);

    // Find Copy item index in bottom sheet and tap it
    const auto& menu = *view.controller().contextMenu();
    int copyItemIdx = -1;
    for (int i = 0; i < static_cast<int>(menu.items.size()); ++i) {
        if (menu.items[static_cast<std::size_t>(i)].action == ActionKind::Copy) {
            copyItemIdx = i;
            break;
        }
    }
    CHECK(copyItemIdx >= 0);
    const float sheetH = 88.0f + static_cast<float>(menu.items.size()) * 58.0f + 8.0f + 48.0f + 18.0f;
    const float sheetY = 860.0f - sheetH - 16.0f;
    const float copyBtnY = sheetY + 88.0f + static_cast<float>(copyItemIdx) * 58.0f + 25.0f;
    view.handleTouchInput(TouchPhase::Down, 240.0f, copyBtnY);
    view.handleTouchInput(TouchPhase::Up, 240.0f, copyBtnY);

    CHECK(view.controller().focusPane() == FocusPane::FileList);
    CHECK_EQ(view.controller().clipboard().items.size(), static_cast<std::size_t>(1));

    // Tap folder "dest" (slot 1) -> bottom Paste bar appears -> tap left button ("PASTE HERE (1)")!
    renderPhone();
    view.handleTouchInput(TouchPhase::Down, 200.0f, rowCenterY(1));
    view.handleTouchInput(TouchPhase::Up, 200.0f, rowCenterY(1));
    CHECK_EQ(view.controller().currentDirectory().filename(), std::string("dest"));
    renderPhone();

    // Phone bottom bar sits at y = 860 - 44 - 58 = 758 .. 816, left button around x=120, y=787
    view.handleTouchInput(TouchPhase::Down, 120.0f, 787.0f);
    view.handleTouchInput(TouchPhase::Up, 120.0f, 787.0f);
    CHECK_EQ(targetDir.child("alpha.mkv").readText().value(), std::string("ALPHA_DATA"));

    // 8. Long-press -> Select Multiple pre-selects held item & tapping toggles additional items!
    view.handleTouchInput(TouchPhase::Down, 50.0f, 25.0f); // Back to root
    view.handleTouchInput(TouchPhase::Up, 50.0f, 25.0f);
    renderPhone();
    view.handleTouchInput(TouchPhase::Down, 200.0f, rowCenterY(2)); // Hold alpha.mkv
    view.tick(0.50f);
    view.handleTouchInput(TouchPhase::Up, 200.0f, rowCenterY(2));
    CHECK(view.controller().focusPane() == FocusPane::ContextMenu);
    int selectIdx = -1;
    for (int i = 0; i < static_cast<int>(view.controller().contextMenu()->items.size()); ++i) {
        if (view.controller().contextMenu()->items[static_cast<std::size_t>(i)].action == ActionKind::Select) {
            selectIdx = i;
            break;
        }
    }
    CHECK(selectIdx >= 0);
    view.controller().activateContextMenuItem(selectIdx);
    CHECK(view.controller().isSelectMode());
    CHECK_EQ(view.controller().selectedCount(), static_cast<std::size_t>(1));

    // Tap beta.mkv (slot 3) to add to selection -> count becomes 2!
    renderPhone();
    view.handleTouchInput(TouchPhase::Down, 200.0f, rowCenterY(3));
    view.handleTouchInput(TouchPhase::Up, 200.0f, rowCenterY(3));
    CHECK_EQ(view.controller().selectedCount(), static_cast<std::size_t>(2));

    // Tap "EXIT SELECT" on right half of Phone bottom bar (x=360, y=787)
    view.handleTouchInput(TouchPhase::Down, 360.0f, 787.0f);
    view.handleTouchInput(TouchPhase::Up, 360.0f, 787.0f);
    CHECK(!view.controller().isSelectMode());
    CHECK_EQ(view.controller().selectedCount(), static_cast<std::size_t>(0));
}

namespace {

    std::uint32_t testCrc32(const std::uint8_t* data, std::size_t len) {
        std::uint32_t crc = 0xFFFFFFFFu;
        for (std::size_t i = 0; i < len; ++i) {
            crc ^= data[i];
            for (int b = 0; b < 8; ++b) {
                crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
            }
        }
        return ~crc;
    }

    std::vector<std::uint8_t> makeStoredZip(
        const std::vector<std::pair<std::string, std::string>>& files
    ) {
        std::vector<std::uint8_t> buf;
        auto put16 = [&](std::uint16_t v) {
            buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
            buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        };
        auto put32 = [&](std::uint32_t v) {
            buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
            buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
            buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
            buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
        };
        std::vector<std::uint32_t> offs;
        std::vector<std::uint32_t> crcs;
        for (const auto& [name, body] : files) {
            offs.push_back(static_cast<std::uint32_t>(buf.size()));
            const std::uint32_t c = testCrc32(reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
            crcs.push_back(c);
            put32(0x04034B50u); put16(20u); put16(0x0800u); put16(0u); put16(0u); put16(0u);
            put32(c); put32(static_cast<std::uint32_t>(body.size())); put32(static_cast<std::uint32_t>(body.size()));
            put16(static_cast<std::uint16_t>(name.size())); put16(0u);
            buf.insert(buf.end(), name.begin(), name.end());
            buf.insert(buf.end(), body.begin(), body.end());
        }
        const std::uint32_t cdStart = static_cast<std::uint32_t>(buf.size());
        for (std::size_t i = 0; i < files.size(); ++i) {
            const auto& [name, body] = files[i];
            put32(0x02014B50u); put16(20u); put16(20u); put16(0x0800u); put16(0u); put16(0u); put16(0u);
            put32(crcs[i]); put32(static_cast<std::uint32_t>(body.size())); put32(static_cast<std::uint32_t>(body.size()));
            put16(static_cast<std::uint16_t>(name.size())); put16(0u); put16(0u); put16(0u); put16(0u); put32(0u);
            put32(offs[i]);
            buf.insert(buf.end(), name.begin(), name.end());
        }
        const std::uint32_t cdSize = static_cast<std::uint32_t>(buf.size()) - cdStart;
        put32(0x06054B50u); put16(0u); put16(0u);
        put16(static_cast<std::uint16_t>(files.size())); put16(static_cast<std::uint16_t>(files.size()));
        put32(cdSize); put32(cdStart); put16(0u);
        return buf;
    }

    std::vector<std::uint8_t> makeStoredRar5(
        const std::vector<std::pair<std::string, std::string>>& files
    ) {
        std::vector<std::uint8_t> out { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x01, 0x00 };
        auto putVint = [](std::vector<std::uint8_t>& v, std::uint64_t val) {
            while (true) {
                std::uint8_t b = static_cast<std::uint8_t>(val & 0x7Fu);
                val >>= 7;
                if (val != 0) b |= 0x80u;
                v.push_back(b);
                if (val == 0) break;
            }
        };
        auto putU32 = [](std::vector<std::uint8_t>& v, std::uint32_t val) {
            v.push_back(static_cast<std::uint8_t>(val & 0xFFu));
            v.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFFu));
            v.push_back(static_cast<std::uint8_t>((val >> 16) & 0xFFu));
            v.push_back(static_cast<std::uint8_t>((val >> 24) & 0xFFu));
        };
        auto appendBlock = [&](const std::vector<std::uint8_t>& body, const std::string& data) {
            std::vector<std::uint8_t> sb;
            putVint(sb, body.size());
            sb.insert(sb.end(), body.begin(), body.end());
            putU32(out, testCrc32(sb.data(), sb.size()));
            out.insert(out.end(), sb.begin(), sb.end());
            out.insert(out.end(), data.begin(), data.end());
        };
        appendBlock({ 1, 0, 0 }, {});
        for (const auto& [name, body] : files) {
            std::vector<std::uint8_t> fb;
            putVint(fb, 2);
            putVint(fb, 0x0002u);
            putVint(fb, body.size());
            putVint(fb, 0x0004u);
            putVint(fb, body.size());
            putVint(fb, 0x81A4u);
            putU32(fb, testCrc32(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
            putVint(fb, 0);
            putVint(fb, 1);
            putVint(fb, name.size());
            fb.insert(fb.end(), name.begin(), name.end());
            appendBlock(fb, body);
        }
        appendBlock({ 5, 0, 0 }, {});
        return out;
    }

} // namespace

KITFS_TEST(TvActionsRailAndPhoneLongPressArchiveExtract) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);

    CHECK(root.child("normal.txt").writeText("PLAIN").ok());
    CHECK(root.child("loose.zip").writeAll(makeStoredZip({
        { "one.txt", "ONE" },
        { "two.txt", "TWO" },
    })).ok());
    CHECK(root.child("single.zip").writeAll(makeStoredZip({
        { "Nested/inside.txt", "INSIDE_SINGLE" },
    })).ok());
    CHECK(root.child("pack.rar").writeAll(makeStoredRar5({
        { "from_rar.txt", "RAR_CONTENT" },
    })).ok());

    gMockState = {};
    kit2d::Kit kit { kit2d::Flags::INIT_VIDEO };
    kit2d::Window window { "KitFS Archive UI Test", 0, 0, 1280, 720, 0 };
    kit2d::Graphics graphics;
    kit2d::SpriteBatch batch { 2048 };

    BrowserView view(fs);
    view.prepare();
    view.setLayoutMode(LayoutMode::Tv);
    auto& ctrl = view.controller();
    CHECK(ctrl.openPath(root.uriString()));

    auto findRow = [&](std::string_view label) -> int {
        for (int i = 0; i < static_cast<int>(ctrl.rows().size()); ++i) {
            if (ctrl.rows()[static_cast<std::size_t>(i)].label == label) return i;
        }
        return -1;
    };

    // 1. Non-archive row has 6 visible actions (NO Extract items)
    const int normalIdx = findRow("normal.txt");
    CHECK(normalIdx >= 0);
    ctrl.focusFileRow(normalIdx);
    CHECK(!ctrl.isFocusedRowArchive());
    CHECK_EQ(ctrl.visibleActions().size(), static_cast<std::size_t>(7)); // Includes Compress to ZIP.
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusPane() == FocusPane::ActionsRail);
    CHECK(ctrl.focusedAction() == ActionKind::Copy);
    ctrl.handleCommand(NavCommand::Left);

    // 2. Archive row (loose.zip) shows Extract & Extract (Auto) at top of TV Actions Rail!
    const int looseIdx = findRow("loose.zip");
    CHECK(looseIdx >= 0);
    ctrl.focusFileRow(looseIdx);
    CHECK(ctrl.isFocusedRowArchive());
    const auto actions = ctrl.visibleActions();
    CHECK_EQ(actions.size(), static_cast<std::size_t>(9)); // Extract actions plus ZIP creation.
    CHECK(actions[0] == ActionKind::Extract);
    CHECK(actions[1] == ActionKind::ExtractAutoSubfolder);

    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusPane() == FocusPane::ActionsRail);
    CHECK(ctrl.focusedAction() == ActionKind::Extract);
    ctrl.handleCommand(NavCommand::Down);
    CHECK(ctrl.focusedAction() == ActionKind::ExtractAutoSubfolder);

    // Render TV Actions Rail with all 8 buttons + archive preview box
    batch.begin(graphics);
    view.render(batch, kit2d::Rect { 0, 0, 1280, 720 });
    batch.end();

    // Confirm Extract (Auto Subfolder) -> creates loose/one.txt & loose/two.txt
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK(ctrl.focusPane() == FocusPane::FileList);
    CHECK_EQ(root.child("loose").child("one.txt").readText().value(), std::string("ONE"));
    CHECK_EQ(root.child("loose").child("two.txt").readText().value(), std::string("TWO"));
    CHECK(ctrl.toast().has_value());

    // 3. Phone long-press on pack.rar opens ContextMenu with Extract Here & Extract (Auto Subfolder)
    view.setLayoutMode(LayoutMode::Phone);
    const int rarIdx = findRow("pack.rar");
    CHECK(rarIdx >= 0);
    CHECK(ctrl.openContextMenuForRow(rarIdx));
    CHECK(ctrl.focusPane() == FocusPane::ContextMenu);
    CHECK(ctrl.contextMenu().has_value());
    CHECK_EQ(ctrl.contextMenu()->subtitle, std::string("RAR Archive"));
    CHECK(ctrl.contextMenu()->items.size() >= 2);
    CHECK(ctrl.contextMenu()->items[0].action == ActionKind::Extract);
    CHECK(ctrl.contextMenu()->items[1].action == ActionKind::ExtractAutoSubfolder);

    batch.begin(graphics);
    view.render(batch, kit2d::Rect { 0, 0, 480, 860 });
    batch.end();

    // Activate "Extract Here" -> creates from_rar.txt directly in root!
    ctrl.activateContextMenuItem(0);
    CHECK_EQ(root.child("from_rar.txt").readText().value(), std::string("RAR_CONTENT"));

    // 4. Async extraction with BusyModal progress on single.zip (Extract AutoSubfolder -> no double nesting!)
    ctrl.setAsyncOperationsEnabled(true);
    const int singleIdx = findRow("single.zip");
    CHECK(singleIdx >= 0);
    ctrl.focusFileRow(singleIdx);
    CHECK(ctrl.extractFocusedArchive(ExtractMode::AutoSubfolder));
    CHECK(ctrl.isBusy());
    CHECK(ctrl.busyDialog().has_value());
    CHECK(ctrl.busyDialog()->kind == BusyOperationKind::Extracting);

    batch.begin(graphics);
    view.render(batch, kit2d::Rect { 0, 0, 1280, 720 });
    batch.end();

    for (int step = 0; step < 200 && ctrl.isBusy(); ++step) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ctrl.tick(0.016f);
    }
    // Wait out the post-extract async refresh as well if started
    for (int step = 0; step < 200 && ctrl.isBusy(); ++step) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ctrl.tick(0.016f);
    }
    CHECK(!ctrl.isBusy());
    CHECK_EQ(root.child("Nested").child("inside.txt").readText().value(), std::string("INSIDE_SINGLE"));
    CHECK(!root.child("single").exists().value());
}

KITFS_TEST(OpenWithActionInTvRailAndPhoneContextMenu) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);
    CHECK(root.child("folder").mkdir().ok());
    CHECK(root.child("movie.mkv").writeText("VIDEO_DATA").ok());

    gMockState = {};
    kit2d::Kit kit { kit2d::Flags::INIT_VIDEO };
    kit2d::Window window { "KitFS OpenWith Test", 0, 0, 1280, 720, 0 };
    kit2d::Graphics graphics;
    kit2d::SpriteBatch batch { 2048 };

    BrowserView view(fs);
    view.prepare();
    view.setLayoutMode(LayoutMode::Tv);
    auto& ctrl = view.controller();
    CHECK(ctrl.openPath(root.uriString()));

    auto findRow = [&](const std::string& label) -> int {
        for (int i = 0; i < static_cast<int>(ctrl.rows().size()); ++i) {
            if (ctrl.rows()[static_cast<std::size_t>(i)].label == label) return i;
        }
        return -1;
    };

    const int folderIdx = findRow("folder");
    const int fileIdx = findRow("movie.mkv");
    CHECK(folderIdx >= 0 && fileIdx >= 0);

    // 1. Without onOpenWith callback, ActionKind::OpenWith must NOT appear
    ctrl.focusFileRow(fileIdx);
    for (ActionKind a : ctrl.visibleActions()) {
        CHECK(a != ActionKind::OpenWith);
    }

    // 2. Register onOpenWith callback
    std::string openedWithFile;
    ctrl.setCallbacks({
        .onOpenWith = [&](Resource r) { openedWithFile = r.displayName(); }
    });

    // Folder row must NOT show OpenWith
    ctrl.focusFileRow(folderIdx);
    for (ActionKind a : ctrl.visibleActions()) {
        CHECK(a != ActionKind::OpenWith);
    }

    // File row in TV mode shows OpenWith at top of Actions Rail and triggers callback
    ctrl.focusFileRow(fileIdx);
    const auto tvActions = ctrl.visibleActions();
    CHECK(!tvActions.empty());
    CHECK(tvActions[0] == ActionKind::OpenWith);
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusPane() == FocusPane::ActionsRail);
    CHECK(ctrl.focusedAction() == ActionKind::OpenWith);

    batch.begin(graphics);
    view.render(batch, kit2d::Rect { 0, 0, 1280, 720 });
    batch.end();

    ctrl.handleCommand(NavCommand::Confirm);
    CHECK(ctrl.focusPane() == FocusPane::FileList);
    CHECK_EQ(openedWithFile, std::string("movie.mkv"));
    openedWithFile.clear();

    // 3. Phone long-press ContextMenu on file row shows "Open With..." and triggers callback
    view.setLayoutMode(LayoutMode::Phone);
    CHECK(ctrl.openContextMenuForRow(fileIdx));
    CHECK(ctrl.focusPane() == FocusPane::ContextMenu);
    CHECK(ctrl.contextMenu().has_value());
    CHECK(!ctrl.contextMenu()->items.empty());
    CHECK(ctrl.contextMenu()->items[0].action == ActionKind::OpenWith);
    CHECK_EQ(ctrl.contextMenu()->items[0].label, std::string("Open With..."));

    batch.begin(graphics);
    view.render(batch, kit2d::Rect { 0, 0, 480, 860 });
    batch.end();

    ctrl.activateContextMenuItem(0);
    CHECK(ctrl.focusPane() == FocusPane::FileList);
    CHECK_EQ(openedWithFile, std::string("movie.mkv"));
}

#endif // KITFS_TEST_EXTERNAL_BACKEND

int main() {
    return kitfs::test::runAll();
}
