#include "BrowserTestSupport.hpp"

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

KITFS_TEST(SettingsAreReachableFromRootAndDirectoryWithoutChangingFileSelection) {
    TempDir tmp;
    FileSystem fs;
    BrowserController ctrl(fs);
    ctrl.setAutoDiscoveryEnabled(false);
    ctrl.setAsyncOperationsEnabled(false);
    ctrl.openSourcesRoot();
    const int rootRow = ctrl.focusedRowIndex();
    ctrl.handleCommand(NavCommand::Left);
    CHECK(ctrl.focusPane() == FocusPane::SettingsRail);
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK(ctrl.showHiddenFiles());
    CHECK(ctrl.focusPane() == FocusPane::SettingsRail);
    ctrl.handleCommand(NavCommand::Right);
    CHECK(ctrl.focusPane() == FocusPane::FileList);
    CHECK_EQ(ctrl.focusedRowIndex(), rootRow);
    CHECK(ctrl.openPath(tmp.root.string()));
    const auto directory = ctrl.currentDirectory();
    ctrl.handleCommand(NavCommand::Left);
    ctrl.handleCommand(NavCommand::Down);
    CHECK_EQ(ctrl.focusedSetting(), 1);
    const auto before = fs.fallbackFilenameEncoding();
    ctrl.handleCommand(NavCommand::Confirm);
    CHECK(fs.fallbackFilenameEncoding() != before);
    CHECK(ctrl.focusPane() == FocusPane::SettingsRail);
    ctrl.handleCommand(NavCommand::Back);
    CHECK(ctrl.currentDirectory() == directory);
    CHECK(ctrl.focusPane() == FocusPane::FileList);
}

KITFS_TEST(EncodingSettingsReturnAfterAsyncRefreshAndNotifyTheHost) {
    TempDir tmp;
    FileSystem fs;
    int notifications = 0;
    TextEncoding savedEncoding = TextEncoding::Auto;
    BrowserCallbacks callbacks;
    callbacks.onSettingsChanged = [&](bool, TextEncoding encoding) { ++notifications; savedEncoding = encoding; };
    BrowserController ctrl(fs, {}, callbacks);
    ctrl.setAutoDiscoveryEnabled(false);
    ctrl.setAsyncOperationsEnabled(true);
    auto wait = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (ctrl.isBusy() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ctrl.tick(0.01f);
        }
        CHECK(!ctrl.isBusy());
    };
    CHECK(ctrl.openPath(tmp.root.string()));
    wait();
    ctrl.openSettings();
    ctrl.activateSetting(1);
    wait();
    CHECK_EQ(notifications, 1);
    CHECK(savedEncoding == fs.fallbackFilenameEncoding());
    CHECK(ctrl.focusPane() == FocusPane::SettingsRail);
    CHECK_EQ(ctrl.focusedSetting(), 1);
}

KITFS_TEST(FoldersOnlyModeHidesFilesAndAllowsSelectingDirectories) {
    TempDir tmp;
    std::filesystem::create_directories(tmp.root / "ProjectAlpha");
    std::filesystem::create_directories(tmp.root / "ProjectBeta");
    writeFile(tmp.root / "README.md", "hello");
    writeFile(tmp.root / "main.cpp", "int main() {}");

    FileSystem fs;
    std::string chosenDir;
    BrowserCallbacks callbacks;
    callbacks.onSelectDirectory = [&](Resource res) {
        if (const auto p = res.uri().toLocalPath()) chosenDir = p->string();
    };

    BrowserController ctrl(fs, BrowserOptions::foldersOnly(), callbacks);
    ctrl.setMode(BrowserMode::SelectDirectory);
    ctrl.setAutoDiscoveryEnabled(false);
    ctrl.setAsyncOperationsEnabled(false);

    CHECK(ctrl.openPath(tmp.root.string()));
    bool sawAlpha = false;
    bool sawBeta = false;
    bool sawAnyFile = false;
    for (const auto& row : ctrl.rows()) {
        if (row.kind == BrowserRow::Kind::Entry) {
            if (!row.entry.isDirectory()) sawAnyFile = true;
            if (row.label == "ProjectAlpha") sawAlpha = true;
            if (row.label == "ProjectBeta") sawBeta = true;
        }
    }
    CHECK(sawAlpha);
    CHECK(sawBeta);
    CHECK(!sawAnyFile);

    CHECK(ctrl.selectTargetDirectory());
    CHECK(!chosenDir.empty());
}
