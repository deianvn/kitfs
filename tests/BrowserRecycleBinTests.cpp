#include "BrowserTestSupport.hpp"

namespace {
    class TestRecycleBin final : public RecycleBin {
        struct Record {
            RecycledItem item;
            std::filesystem::path stored;
        };
        std::filesystem::path directory;
        std::map<std::string, Record> records;
        int nextId{0};

    public:
        RecycleBinCapabilities support{true, true};
        bool rejectRecycle{false};
        std::atomic<bool> blockRecycle{false};
        std::atomic<bool> enteredRecycle{false};

        explicit TestRecycleBin(std::filesystem::path path) : directory(std::move(path)) {
            std::filesystem::create_directory(directory);
        }
        RecycleBinCapabilities capabilities() const noexcept override { return support; }
        Result<void> recycle(const std::filesystem::path &path) override {
            if (rejectRecycle)
                return Error::make(ErrorCode::UnsupportedOperation, "This volume cannot recycle files");
            enteredRecycle.store(true);
            while (blockRecycle.load())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            const auto id = "opaque-native-item-" + std::to_string(++nextId);
            const auto stored = directory / id;
            std::error_code error;
            const bool folder = std::filesystem::is_directory(std::filesystem::symlink_status(path));
            std::filesystem::rename(path, stored, error);
            if (error)
                return Error::make(ErrorCode::IoError, error.message());
            records.emplace(id, Record{{id, path.filename().string(), path.string(), folder}, stored});
            return Result<void>::success();
        }
        Result<std::vector<RecycledItem>> list() override {
            std::vector<RecycledItem> result;
            for (const auto &[id, record] : records)
                result.push_back(record.item);
            return result;
        }
        Result<void> restore(const std::string &id) override {
            const auto item = records.find(id);
            if (item == records.end())
                return Error::make(ErrorCode::NotFound, "Native item disappeared");
            if (std::filesystem::exists(item->second.item.originalPath))
                return Error::make(ErrorCode::AlreadyExists, "Restore destination already exists");
            std::error_code error;
            std::filesystem::rename(item->second.stored, item->second.item.originalPath, error);
            if (error)
                return Error::make(ErrorCode::IoError, error.message());
            records.erase(item);
            return Result<void>::success();
        }
        Result<void> deletePermanently(const std::string &id) override {
            const auto item = records.find(id);
            if (item == records.end())
                return Error::make(ErrorCode::NotFound, "Native item disappeared");
            std::error_code error;
            std::filesystem::remove_all(item->second.stored, error);
            if (error)
                return Error::make(ErrorCode::IoError, error.message());
            records.erase(item);
            return Result<void>::success();
        }
    };

    struct BrowserFixture {
        TempDir temporary;
        std::shared_ptr<TestRecycleBin> bin{std::make_shared<TestRecycleBin>(temporary.root / "system-bin")};
        FileSystem fs{TextEncoding::Auto, bin};
        BrowserController browser{fs};
        Resource files{fs.localResource(temporary.root / "files")};

        BrowserFixture() {
            CHECK(files.mkdir().ok());
            browser.setAutoDiscoveryEnabled(false);
            CHECK(browser.openUri(files.uri()));
        }
        int row(std::string_view name) const {
            for (int i = 0; i < static_cast<int>(browser.rows().size()); ++i)
                if (browser.rows()[i].label == name)
                    return i;
            return -1;
        }
        void focus(std::string_view name) {
            const int index = row(name);
            CHECK(index >= 0);
            browser.focusFileRow(index);
        }
        void add(std::string_view name) { CHECK(files.child(name).writeText(name).ok()); }
    };

    void finishJobs(BrowserController &browser) {
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (browser.isBusy() && std::chrono::steady_clock::now() < limit) {
            browser.tick(0.01f);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(!browser.isBusy());
    }
} // namespace

KITFS_TEST(RecyclingMovesToNativeServiceWithoutConfirmationAndHonorsCapabilities) {
    BrowserFixture test;
    test.add("note.txt");
    CHECK(test.browser.refresh());
    test.focus("note.txt");
    CHECK(test.browser.isActionEnabled(ActionKind::MoveToRecycleBin));
    test.browser.activateAction(ActionKind::MoveToRecycleBin);
    CHECK(!test.browser.deleteConfirmation());
    CHECK(!test.files.child("note.txt").exists().value());
    CHECK_EQ(test.bin->list()->size(), std::size_t(1));
    CHECK(test.browser.toast()->severity == StatusToast::Severity::Success);
    CHECK(!test.fs.canMoveToRecycleBin(Uri::parse("smb://server/share/note.txt").value()));
    CHECK(!test.fs.canRemove(Uri::fromLocalPath("/")));

    test.add("read-only.txt");
    MountConfig readOnly;
    readOnly.id = "read-only";
    readOnly.label = "Read only";
    readOnly.rootUri = test.files.uriString();
    readOnly.readOnly = true;
    CHECK(test.fs.addMount(std::move(readOnly)).ok());
    CHECK(test.browser.refresh());
    test.focus("read-only.txt");
    CHECK(!test.browser.isActionEnabled(ActionKind::MoveToRecycleBin));
    CHECK(!test.browser.isActionEnabled(ActionKind::DeletePermanently));
    CHECK(!test.fs.moveToRecycleBin(test.files.child("read-only.txt").uri()).ok());

    test.bin->support = {true, false}; // macOS-like: trashing only, no private list.
    test.browser.openSourcesRoot();
    CHECK_EQ(test.row("Recycle Bin"), -1);
    CHECK(!test.browser.openRecycleBin());
    test.bin->support = {false, false};
    CHECK(!test.fs.canMoveToRecycleBin(test.files.child("read-only.txt").uri()));
    test.fs.removeMount("read-only");
    test.bin->support = {true, true};
    test.bin->rejectRecycle = true;
    CHECK(test.browser.openUri(test.files.uri()));
    test.focus("read-only.txt");
    test.browser.activateAction(ActionKind::MoveToRecycleBin);
    CHECK(test.browser.toast()->severity == StatusToast::Severity::Error);
    CHECK_EQ(test.files.child("read-only.txt").readText().value(), std::string("read-only.txt"));
}

KITFS_TEST(PermanentDeletionRequiresExplicitConfirmationAndPreservesSymlinkTargets) {
    BrowserFixture test;
    test.add("keep.txt");
    test.add("delete.txt");
    CHECK(test.browser.refresh());
    test.focus("delete.txt");
    test.browser.activateAction(ActionKind::DeletePermanently);
    CHECK(test.browser.focusPane() == FocusPane::DeleteConfirmation);
    CHECK_EQ(test.browser.deleteConfirmation()->targets.front(), std::string("delete.txt"));
    test.browser.handleCommand(NavCommand::Confirm); // Default is Cancel.
    CHECK(test.files.child("delete.txt").exists().value());
    test.browser.activateAction(ActionKind::DeletePermanently);
    test.browser.handleCommand(NavCommand::Back);
    CHECK(test.files.child("delete.txt").exists().value());
    test.browser.activateAction(ActionKind::DeletePermanently);
    test.browser.focusFileRow(test.row("keep.txt")); // Modal cannot change the confirmed target.
    test.browser.handleCommand(NavCommand::Down);
    test.browser.handleCommand(NavCommand::Confirm);
    CHECK(!test.files.child("delete.txt").exists().value());
    CHECK(test.files.child("keep.txt").exists().value());

    const auto outside = test.fs.localResource(test.temporary.root / "outside");
    CHECK(outside.mkdir().ok());
    CHECK(outside.child("untouched.txt").writeText("preserved").ok());
    const auto folder = test.files.child("folder");
    CHECK(folder.mkdir().ok());
    std::filesystem::create_directory_symlink(*outside.uri().toLocalPath(),
                                              *folder.child("link").uri().toLocalPath());
    CHECK(test.browser.refresh());
    test.focus("folder");
    test.browser.activateAction(ActionKind::DeletePermanently);
    test.browser.activateDeleteChoice(1);
    CHECK(!folder.exists().value());
    CHECK_EQ(outside.child("untouched.txt").readText().value(), std::string("preserved"));
    const auto dangling = *test.files.child("dangling").uri().toLocalPath();
    std::filesystem::create_symlink(test.temporary.root / "missing", dangling);
    CHECK(test.fs.remove(Uri::fromLocalPath(dangling), true).ok());
    CHECK(!std::filesystem::is_symlink(std::filesystem::symlink_status(dangling)));
}

KITFS_TEST(SystemRecycleBinRestoresAllItemsWithoutOverwritingAndDeletesOnlyConfirmedItems) {
    BrowserFixture test;
    test.add("first.txt");
    test.add("second.txt");
    test.add("third.txt");
    // Both items predate the browser's recycle workflow, like deletions by another app.
    CHECK(test.bin->recycle(*test.files.child("first.txt").uri().toLocalPath()).ok());
    CHECK(test.bin->recycle(*test.files.child("second.txt").uri().toLocalPath()).ok());
    CHECK(test.bin->recycle(*test.files.child("third.txt").uri().toLocalPath()).ok());
    test.browser.openSourcesRoot();
    CHECK(test.row("Recycle Bin") >= 0);
    test.browser.activateFileRow(test.row("Recycle Bin"));
    CHECK(test.browser.isInRecycleBin());
    test.browser.setFileFilter(Filter::VIDEO); // Bin is not a filtered file picker.
    CHECK(test.row("first.txt") >= 0 && test.row("second.txt") >= 0);
    test.focus("first.txt");
    CHECK(!test.browser.isActionEnabled(ActionKind::Copy));
    CHECK(!test.browser.isActionEnabled(ActionKind::MoveToRecycleBin));
    CHECK(!test.browser.isActionEnabled(ActionKind::CreateZip));
    test.browser.activateAction(ActionKind::Restore);
    CHECK(test.files.child("first.txt").exists().value());
    CHECK_EQ(test.bin->list()->size(), std::size_t(2));

    CHECK(test.files.child("second.txt").writeText("new file").ok());
    test.browser.activateAction(ActionKind::RestoreAll);
    CHECK(test.browser.toast()->severity == StatusToast::Severity::Error);
    CHECK_EQ(test.files.child("second.txt").readText().value(), std::string("new file"));
    CHECK_EQ(test.bin->list()->size(), std::size_t(2));
    CHECK(test.files.child("second.txt").remove().ok());
    test.browser.activateAction(ActionKind::RestoreAll);
    CHECK_EQ(test.files.child("second.txt").readText().value(), std::string("second.txt"));
    CHECK_EQ(test.files.child("third.txt").readText().value(), std::string("third.txt"));
    CHECK(test.bin->list()->empty());

    CHECK(test.bin->recycle(*test.files.child("first.txt").uri().toLocalPath()).ok());
    CHECK(test.browser.refresh());
    test.focus("first.txt");
    test.browser.activateAction(ActionKind::DeletePermanently);
    CHECK_EQ(test.bin->list()->size(), std::size_t(1));
    test.browser.activateDeleteChoice(0);
    CHECK_EQ(test.bin->list()->size(), std::size_t(1));
    test.browser.activateAction(ActionKind::DeletePermanently);
    test.browser.activateDeleteChoice(1);
    CHECK(test.bin->list()->empty());
    test.browser.handleCommand(NavCommand::Back);
    CHECK(test.browser.isAtSourcesRoot());
    test.browser.setActions(Actions::NONE);
    CHECK_EQ(test.row("Recycle Bin"), -1);
}

KITFS_TEST(AsyncRecyclingReportsPartialCancellationAndKeepsUnprocessedSelection) {
    BrowserFixture test;
    test.add("first.txt");
    test.add("second.txt");
    CHECK(test.browser.refresh());
    test.browser.activateAction(ActionKind::Select);
    test.browser.activateFileRow(test.row("first.txt"));
    test.browser.activateFileRow(test.row("second.txt"));
    CHECK_EQ(test.browser.selectedCount(), std::size_t(2));
    test.browser.setAsyncOperationsEnabled(true);
    test.bin->blockRecycle.store(true);
    test.browser.activateAction(ActionKind::MoveToRecycleBin);
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!test.bin->enteredRecycle.load() && std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const bool entered = test.bin->enteredRecycle.load();
    test.browser.cancelBusyOperation();
    test.bin->blockRecycle.store(false);
    CHECK(entered);
    finishJobs(test.browser);
    CHECK_EQ(test.bin->list()->size(), std::size_t(1));
    CHECK_EQ(test.browser.selectedCount(), std::size_t(1));
    CHECK(test.browser.toast()->severity == StatusToast::Severity::Warning);
    CHECK(test.files.child("second.txt").exists().value());
}
