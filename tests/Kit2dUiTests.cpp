#include "BrowserTestSupport.hpp"
#include "../src/ui/view/Layout.hpp"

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
    using kit2d::countUtf8Codepoints;
    using kit2d::lookupGlyph5x7;
    using kit2d::truncateUtf8;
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

    BrowserConfig config;
    config.asyncOperations = false;
    auto stage = std::make_unique<BrowserStage>(app, fs, std::move(config));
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

KITFS_TEST(DesktopMousePopupTargetsScrolledRowsAndFitsNearEdges) {
    TempDir tmp;
    FileSystem fs;
    const auto root = fs.localResource(tmp.root);
    for (int i = 0; i < 12; ++i)
        CHECK(root.child("item_" + std::to_string(i) + ".txt").writeText("X").ok());

    gMockState = {};
    kit2d::Kit kit { kit2d::Flags::INIT_VIDEO };
    kit2d::Window window { "KitFS Mouse Test", 0, 0, 640, 720, 0 };
    kit2d::Graphics graphics;
    kit2d::SpriteBatch batch { 2048 };
    BrowserConfig config;
    config.asyncOperations = false;
    BrowserView view(fs, std::move(config));
    view.prepare();
    auto& ctrl = view.controller();
    CHECK(ctrl.openUri(root.uri()));
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Cancel, 0.0f, 0.0f });
    CHECK(!view.isPhoneLayout());
    view.handleInput(kit2d::PointerEvent { 100.0f, 208.0f, false, true, 0 });
    CHECK(ctrl.focusPane() == FocusPane::ActionsRail);
    ctrl.handleCommand(NavCommand::Left);

    view.setDesktopMouseMode(true);
    auto render = [&]() {
        batch.begin(graphics);
        view.render(batch, { 60, 40, 480, 640 });
        batch.end();
    };
    render();
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 180.0f, 400.0f, true });
    view.tick(0.6f);
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Move, 180.0f, 280.0f, true });
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 180.0f, 280.0f, true });
    CHECK_EQ(ctrl.scrollOffset(), 2);
    render();

    // Last visible row, close enough to both edges that the popup must open above and left.
    view.handleInput(kit2d::PointerEvent { 500.0f, 592.0f, false, true, 0 });
    CHECK(ctrl.contextMenu() && ctrl.contextMenu()->popupAnchor);
    CHECK_EQ(ctrl.contextMenu()->targetRowIndex, ctrl.scrollOffset() + ctrl.visibleRowCount() - 1);
    render();
    view.handleInput(kit2d::PointerEvent { 460.0f, 572.0f, false, false, 0 });
    CHECK_EQ(ctrl.contextMenu()->selectedIndex, static_cast<int>(ctrl.contextMenu()->items.size()) - 1);
    ctrl.handleCommand(NavCommand::Back);
    CHECK(!ctrl.contextMenu() && ctrl.currentDirectory() == root.uri());
}

KITFS_TEST(DeleteConfirmationConsumesOutsideClicksAndUsesTheSameButtonsForTouchAndMouse) {
    TempDir tmp;
    FileSystem fs;
    const auto file = fs.localResource(tmp.root / "delete-me.txt");
    CHECK(file.writeText("test fixture").ok());
    gMockState = {};
    kit2d::Kit kit {kit2d::Flags::INIT_VIDEO};
    kit2d::Window window {"Delete confirmation test", 0, 0, 1280, 720, 0};
    kit2d::Graphics graphics;
    kit2d::SpriteBatch batch {2048};
    BrowserConfig config;
    config.asyncOperations = false;
    config.autoDiscovery = false;
    config.desktopMouse = true;
    config.content.actions = Actions::DELETE;
    int opened = 0;
    config.callbacks.onOpenFile = [&](Resource) { ++opened; };
    BrowserView view(fs, config);
    view.prepare();
    auto& browser = view.controller();
    CHECK(browser.openUri(Uri::fromLocalPath(tmp.root)));
    browser.focusFileRow(1);
    const auto render = [&](kit2d::Rect bounds) {
        batch.begin(graphics);
        view.render(batch, bounds);
        batch.end();
    };
    const kit2d::Rect desktop {0, 0, 1280, 720};
    render(desktop);
    view.handleInput(kit2d::PointerEvent{100, 208, false, true});
    CHECK(browser.hasContextPopup());
    view.handleInput(kit2d::PointerEvent{110, 220, true, false});
    CHECK(browser.deleteConfirmation());
    render(desktop);
    view.handleInput(kit2d::PointerEvent{100, 208, true, false});
    CHECK(browser.deleteConfirmation());
    CHECK_EQ(opened, 0);
    CHECK(file.exists().value());
    const DeleteConfirmationLayout desktopDialog(desktop);
    const auto cancel = desktopDialog.choice(0);
    view.handleInput(kit2d::PointerEvent{cancel.x+10, cancel.y+10, true, false});
    CHECK(!browser.hasOverlay());
    CHECK(file.exists().value());

    const kit2d::Rect phone {0, 0, 480, 860};
    render(phone);
    browser.activateAction(ActionKind::DeletePermanently);
    render(phone);
    const auto remove = DeleteConfirmationLayout(phone).choice(1);
    view.handleInput(kit2d::TouchEvent{kit2d::TouchPhase::Down, remove.x+20, remove.y+20});
    view.handleInput(kit2d::TouchEvent{kit2d::TouchPhase::Up, remove.x+20, remove.y+20});
    CHECK(!file.exists().value());
    CHECK_EQ(opened, 0);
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

    BrowserConfig config;
    config.asyncOperations = false;
    BrowserView view(fs, std::move(config));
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
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 200.0f, rowCenterY(1) });
    view.tick(0.05f);
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 200.0f, rowCenterY(1) });
    CHECK_EQ(view.controller().currentDirectory().filename(), std::string("dest"));
    renderPhone();

    // 3. Tap Phone Header "< BACK" button (x=12..110, y=11..41) -> navigates back up to root!
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 50.0f, 25.0f });
    view.tick(0.03f);
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 50.0f, 25.0f });
    CHECK_EQ(view.controller().currentDirectory().toString(false), root.uriString());
    renderPhone();

    // 4. Tap on file "alpha.mkv" (slot 2) -> opens file immediately!
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 200.0f, rowCenterY(2) });
    view.tick(0.05f);
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 200.0f, rowCenterY(2) });
    CHECK_EQ(openedFile, std::string("alpha.mkv"));
    openedFile.clear();

    // 5. Finger drag-scroll: moving finger > rowH scrolls list AND cancels long-press + tap!
    CHECK_EQ(view.controller().scrollOffset(), 0);
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 200.0f, 500.0f });
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Move, 200.0f, 430.0f }); // -70px -> scrolls down 1 row
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Move, 200.0f, 360.0f }); // -140px -> scrolls down 2 rows
    view.tick(0.60f); // Even holding > 0.45s after dragging MUST NOT open ContextMenu!
    CHECK(view.controller().focusPane() == FocusPane::FileList);
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 200.0f, 360.0f });
    CHECK(openedFile.empty());
    CHECK(view.controller().scrollOffset() >= 2);

    // Scroll back to top so slot 2 is "alpha.mkv" again
    view.controller().scrollByRows(-view.controller().scrollOffset());
    CHECK_EQ(view.controller().scrollOffset(), 0);
    renderPhone();

    // 6. Long-press (hold finger >= 0.45s) over "alpha.mkv" -> opens Context Actions sheet!
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 200.0f, rowCenterY(2) });
    view.tick(0.20f);
    renderPhone(); // Renders hold progress bar on pressed row
    CHECK(view.controller().focusPane() == FocusPane::FileList); // Not yet!
    view.tick(0.30f); // Total 0.50s >= 0.45s -> opens ContextMenu!
    CHECK(view.controller().focusPane() == FocusPane::ContextMenu);
    CHECK(view.controller().contextMenu().has_value());
    CHECK_EQ(view.controller().contextMenu()->title, std::string("alpha.mkv"));
    renderPhone();

    // Lifting finger after long-press MUST NOT trigger a stray tap or open the file!
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 200.0f, rowCenterY(2) });
    CHECK(view.controller().focusPane() == FocusPane::ContextMenu);
    CHECK(openedFile.empty());

    // Tap dimmed backdrop at top of screen -> dismisses ContextMenu!
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 200.0f, 40.0f });
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 200.0f, 40.0f });
    CHECK(view.controller().focusPane() == FocusPane::FileList);

    // 7. Long-press "alpha.mkv" again -> tap "Copy" in ContextMenu -> enter "dest" -> tap "PASTE HERE (1)"!
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 200.0f, rowCenterY(2) });
    view.tick(0.50f);
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 200.0f, rowCenterY(2) });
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
    const ContextMenuLayout menuLayout(phoneBounds, menu);
    const float copyBtnY = menuLayout.itemY(copyItemIdx) + menuLayout.itemH / 2;
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 240.0f, copyBtnY });
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 240.0f, copyBtnY });

    CHECK(view.controller().focusPane() == FocusPane::FileList);
    CHECK_EQ(view.controller().clipboard().items.size(), static_cast<std::size_t>(1));

    // Tap folder "dest" (slot 1) -> bottom Paste bar appears -> tap left button ("PASTE HERE (1)")!
    renderPhone();
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 200.0f, rowCenterY(1) });
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 200.0f, rowCenterY(1) });
    CHECK_EQ(view.controller().currentDirectory().filename(), std::string("dest"));
    renderPhone();

    // Phone bottom bar sits at y = 860 - 44 - 58 = 758 .. 816, left button around x=120, y=787
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 120.0f, 787.0f });
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 120.0f, 787.0f });
    CHECK_EQ(targetDir.child("alpha.mkv").readText().value(), std::string("ALPHA_DATA"));

    // 8. Long-press -> Select Multiple pre-selects held item & tapping toggles additional items!
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 50.0f, 25.0f }); // Back to root
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 50.0f, 25.0f });
    renderPhone();
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 200.0f, rowCenterY(2) }); // Hold alpha.mkv
    view.tick(0.50f);
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 200.0f, rowCenterY(2) });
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
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 200.0f, rowCenterY(3) });
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 200.0f, rowCenterY(3) });
    CHECK_EQ(view.controller().selectedCount(), static_cast<std::size_t>(2));

    // Tap "EXIT SELECT" on right half of Phone bottom bar (x=360, y=787)
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Down, 360.0f, 787.0f });
    view.handleInput(kit2d::TouchEvent { kit2d::TouchPhase::Up, 360.0f, 787.0f });
    CHECK(!view.controller().isSelectMode());
    CHECK_EQ(view.controller().selectedCount(), static_cast<std::size_t>(0));
}

#endif // KITFS_TEST_EXTERNAL_BACKEND

int main() {
    return kitfs::test::runAll();
}
