#include "BrowserTestSupport.hpp"
#include "../src/ui/view/Layout.hpp"

namespace {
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

        // The primary action follows Password; saving remains enabled below the buttons.
        ctrl.handleTextInput('t');
        ctrl.handleTextInput('v');
        ctrl.handleCommand(NavCommand::Down); // Password
        ctrl.handleTextInput('4');
        ctrl.handleTextInput('2');
        ctrl.handleCommand(NavCommand::Down); // Connect
        CHECK(ctrl.credentialsDialog()->focusedField == CredentialsDialogState::Field::Connect);
        ctrl.handleCommand(NavCommand::Down); // Cancel
        ctrl.handleCommand(NavCommand::Down); // SaveCredentials
        CHECK(ctrl.credentialsDialog()->focusedField == CredentialsDialogState::Field::SaveCredentials);
        ctrl.handleCommand(NavCommand::Up); // Cancel
        ctrl.handleCommand(NavCommand::Up); // Connect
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

KITFS_TEST(CredentialsAdvancedOptionsStayCollapsedAndPreserveDomainOnRetry) {
    TempDir tmp;
    FileSystem fs;
    fs.registerBackend("smb", std::make_shared<ProtectedMockFtp>());
    CHECK(fs.credentials().enablePersistence(tmp.root / "vault").ok());
    BrowserController ctrl(fs);
    ctrl.setAutoDiscoveryEnabled(false);
    const auto uri = Uri::parse("smb://nas.tv/share").value();
    CHECK(!ctrl.openUri(uri));
    CHECK(!ctrl.credentialsDialog()->advancedOpen);
    CHECK(ctrl.credentialsDialog()->saveCredentials);
    ctrl.handleTextInput('t');
    ctrl.handleTextInput('v');
    ctrl.handleCommand(NavCommand::Down);
    ctrl.handleTextInput('4');
    ctrl.handleTextInput('2');
    using Field = CredentialsDialogState::Field;
    for (auto field : {Field::Connect, Field::Cancel, Field::SaveCredentials, Field::Advanced}) {
        ctrl.handleCommand(NavCommand::Down);
        CHECK(ctrl.credentialsDialog()->focusedField == field);
    }
    CHECK(!ctrl.wantsTextInput());
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK(ctrl.credentialsDialog()->advancedOpen);
    CHECK(!ctrl.credentialsDialog()->oskOpen);
    ctrl.handleCommand(NavCommand::Down);
    CHECK(ctrl.credentialsDialog()->focusedField == Field::Domain);
    ctrl.handleTextInput('W');
    ctrl.handleCommand(NavCommand::Up);
    ctrl.handleCommand(NavCommand::Left);
    CHECK(!ctrl.credentialsDialog()->advancedOpen);
    ctrl.handleCommand(NavCommand::Down);
    CHECK(ctrl.credentialsDialog()->focusedField == Field::Username);
    ctrl.confirmCredentialsModal();
    CHECK(!ctrl.credentialsDialog());
    CHECK_EQ(fs.credentials().findForUri(uri)->domain, std::string("W"));
    CHECK(fs.credentials().hasSavedCredentialsForUri(uri));
}

#if KITFS_TEST_EXTERNAL_BACKEND
KITFS_TEST(CredentialsPointerControlsFollowPrimaryButtonsAndAdvancedOptions) {
    TempDir tmp;
    FileSystem fs;
    fs.registerBackend("smb", std::make_shared<ProtectedMockFtp>());
    CHECK(fs.credentials().enablePersistence(tmp.root / "vault").ok());
    kit2d::Kit kit {kit2d::Flags::INIT_VIDEO};
    kit2d::Window window {"Credentials test", 0, 0, 1280, 720, 0};
    kit2d::Graphics graphics;
    kit2d::SpriteBatch batch {2048};
    BrowserConfig config;
    config.asyncOperations = false;
    config.autoDiscovery = false;
    config.layout = LayoutMode::Tv;
    BrowserView view(fs, config);
    view.prepare();
    auto& ctrl = view.controller();
    CHECK(!ctrl.openPath("smb://nas.tv/share"));
    const kit2d::Rect area {0, 0, 1280, 720};
    const auto render = [&] {
        batch.begin(graphics);
        view.render(batch, area);
        batch.end();
    };
    const auto click = [&](const Bounds& box) {
        view.handleInput(kit2d::PointerEvent {box.x + 4, box.y + 4, true, false, 0});
    };
    render();
    CredentialsLayout layout(area, *ctrl.credentialsDialog(), config.theme);
    CHECK(layout.save.y > layout.connect.y + layout.connect.height);
    CHECK(layout.advanced.y > layout.save.y + layout.save.height);
    click(layout.save);
    CHECK(!ctrl.credentialsDialog()->saveCredentials);
    click(layout.advanced);
    CHECK(ctrl.credentialsDialog()->advancedOpen);
    render();
    layout = CredentialsLayout(area, *ctrl.credentialsDialog(), config.theme);
    click(layout.domain);
    CHECK(ctrl.credentialsDialog()->focusedField == CredentialsDialogState::Field::Domain);
    CHECK(!ctrl.credentialsDialog()->oskOpen);
    ctrl.handleTextInput('D');
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, layout.domain.x + 4, layout.domain.y + 4});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, layout.domain.x + 4, layout.domain.y + 4});
    CHECK(ctrl.credentialsDialog()->oskOpen);
    render();
    layout = CredentialsLayout(area, *ctrl.credentialsDialog(), config.theme);
    const KeyboardLayout keyboard(layout.panel.x, layout.keyboardY, layout.panel.width, config.theme,
                                  *ctrl.credentialsDialog());
    CHECK(keyboard.key(keyboard.commandRow(), 3).y + keyboard.key(keyboard.commandRow(), 3).height <= 720);
    click(keyboard.key(keyboard.commandRow(), 3));
    CHECK(!ctrl.credentialsDialog()->oskOpen);
    render();
    layout = CredentialsLayout(area, *ctrl.credentialsDialog(), config.theme);
    click(layout.advanced);
    CHECK(!ctrl.credentialsDialog()->advancedOpen);
    CHECK_EQ(ctrl.credentialsDialog()->domain, std::string("D"));
    render();
    layout = CredentialsLayout(area, *ctrl.credentialsDialog(), config.theme);
    click(layout.cancel);
    CHECK(!ctrl.credentialsDialog());
}
#endif
