#include "BrowserTestSupport.hpp"

#if KITFS_TEST_EXTERNAL_BACKEND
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

    kit2d::Kit kit { kit2d::Flags::INIT_VIDEO };
    kit2d::Window window { "KitFS Archive UI Test", 0, 0, 1280, 720, 0 };
    kit2d::Graphics graphics;
    kit2d::SpriteBatch batch { 2048 };

    BrowserConfig config;
    config.asyncOperations = false;
    BrowserView view(fs, std::move(config));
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
    const auto normalActions = ctrl.visibleActions();
    CHECK(std::find(normalActions.begin(), normalActions.end(), ActionKind::Extract) == normalActions.end());
    CHECK(std::find(normalActions.begin(), normalActions.end(), ActionKind::DeletePermanently) != normalActions.end());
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
    CHECK_EQ(actions.size(), normalActions.size() + 2);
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

    kit2d::Kit kit { kit2d::Flags::INIT_VIDEO };
    kit2d::Window window { "KitFS OpenWith Test", 0, 0, 1280, 720, 0 };
    kit2d::Graphics graphics;
    kit2d::SpriteBatch batch { 2048 };

    BrowserConfig config;
    config.asyncOperations = false;
    BrowserView view(fs, std::move(config));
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

#endif
