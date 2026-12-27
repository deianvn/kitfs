#include "BrowserTestSupport.hpp"
#include "../src/ui/view/Layout.hpp"
#include <kit2d/core/System.hpp>
#include <cmath>

#if KITFS_TEST_EXTERNAL_BACKEND

namespace {
    struct MockKit2dState {
        int drawGeometryCalls { 0 };
        int totalVertices { 0 };
        int presents { 0 };
        int frame { 0 };
        std::vector<std::array<kit2d::Vertex, 4>> quads;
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
            const kit2d::Vertex* vertices,
            int vertexCount,
            const int*,
            int indexCount,
            kit2d::BlendMode
        ) override {
            if (vertexCount > 0 && indexCount > 0) {
                ++gMockState.drawGeometryCalls;
                gMockState.totalVertices += vertexCount;
                for (int i = 0; i + 3 < vertexCount; i += 4)
                    gMockState.quads.push_back({vertices[i], vertices[i + 1], vertices[i + 2], vertices[i + 3]});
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

namespace kit2d {
    DeviceFormFactor deviceFormFactor() noexcept { return DeviceFormFactor::Desktop; }
} // namespace kit2d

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

KITFS_TEST(PhoneScrollMovesPixelsClipsRowsAndTargetsThePartiallyVisibleRow) {
    TempDir tmp;
    FileSystem fs;
    const auto root = fs.localResource(tmp.root);
    for (int i = 0; i < 40; ++i)
        CHECK(root.child("item_" + std::to_string(i) + ".txt").writeText("X").ok());
    gMockState = {};
    kit2d::Kit kit {kit2d::Flags::INIT_VIDEO};
    kit2d::Window window {"Smooth scroll test", 0, 0, 480, 860, 0};
    kit2d::Graphics graphics;
    kit2d::SpriteBatch batch {2048};
    BrowserConfig config;
    config.asyncOperations = false;
    config.autoDiscovery = false;
    config.layout = LayoutMode::Phone;
    std::string opened;
    config.callbacks.onOpenFile = [&](Resource file) { opened = file.displayName(); };
    BrowserView view(fs, config);
    view.prepare();
    CHECK(view.controller().openUri(root.uri()));
    const auto renderOffset = [&]() {
        gMockState.quads.clear();
        batch.begin(graphics);
        view.render(batch, {0, 0, 480, 860});
        batch.end();
        std::optional<float> secondRowTop;
        const float bottom = 132.0f + view.controller().visibleRowCount() * 56.0f;
        for (const auto& quad : gMockState.quads) {
            if (quad[0].x != 18.0f || quad[1].x - quad[0].x < 400.0f ||
                quad[3].y - quad[0].y <= 4.0f) continue;
            CHECK(quad[0].y >= 132.0f);
            CHECK(quad[3].y <= bottom);
            if (quad[0].y > 134.0f && quad[0].y <= 190.0f) secondRowTop = quad[0].y;
        }
        CHECK(secondRowTop.has_value());
        return view.controller().scrollOffset() * 56.0f + 190.0f - *secondRowTop;
    };
    CHECK(std::abs(renderOffset()) < 0.01f);
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 200, 500});
    view.tick(0.016f);
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Move, 200, 480});
    CHECK_EQ(view.controller().scrollOffset(), 0);
    CHECK(std::abs(renderOffset() - 20.0f) < 0.01f);
    view.tick(0.2f);
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 200, 480});
    view.tick(0.1f);
    CHECK(std::abs(renderOffset() - 20.0f) < 0.01f);
    CHECK(opened.empty());

    const auto expectedFile = view.controller().rows()[1].label;
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 200, 172});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 200, 172});
    CHECK_EQ(opened, expectedFile);
    opened.clear();
    CHECK(std::abs(renderOffset()) < 0.01f);
    view.controller().focusFileRow(0);
    CHECK(std::abs(renderOffset()) < 0.01f);

    const auto fling = [&]() {
        view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 200, 500});
        view.tick(0.016f);
        view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Move, 200, 460});
        view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 200, 460});
    };
    fling();
    const float released = renderOffset();
    view.tick(0.05f);
    const float firstStep = renderOffset() - released;
    view.tick(0.05f);
    const float secondStep = renderOffset() - released - firstStep;
    CHECK(firstStep > 0.0f && secondStep > 0.0f && secondStep < firstStep);
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 200, 400});
    const float stopped = renderOffset();
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 200, 400});
    view.tick(0.1f);
    CHECK(std::abs(renderOffset() - stopped) < 0.01f);
    CHECK(opened.empty());

    fling();
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Cancel});
    const float canceled = renderOffset();
    view.tick(0.1f);
    CHECK(std::abs(renderOffset() - canceled) < 0.01f);

    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 200, 500});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Move, 200, -100000});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 200, -100000});
    const float maximum = static_cast<float>(view.controller().rows().size() -
        view.controller().visibleRowCount()) * 56.0f;
    CHECK(std::abs(renderOffset() - maximum) < 0.01f);
    view.tick(1.0f);
    CHECK(std::abs(renderOffset() - maximum) < 0.01f);
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 200, 500});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Move, 200, 100000});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 200, 100000});
    CHECK(std::abs(renderOffset()) < 0.01f);
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 200, 100});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Move, 200, 20});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 200, 20});
    CHECK(std::abs(renderOffset()) < 0.01f);

    const auto travel = [&](int steps) {
        fling();
        const float initial = renderOffset();
        for (int i = 0; i < steps; ++i) view.tick(0.2f / steps);
        const float distance = renderOffset() - initial;
        view.controller().focusFileRow(0);
        CHECK(std::abs(renderOffset()) < 0.01f);
        return distance;
    };
    const float lowRateTravel = travel(6);
    const float highRateTravel = travel(24);
    CHECK(std::abs(lowRateTravel - highRateTravel) < 0.01f);

    fling();
    CHECK(root.child("empty").mkdir().ok());
    CHECK(view.controller().openUri(root.child("empty").uri()));
    view.tick(0.1f);
    CHECK_EQ(view.controller().scrollOffset(), 0);
    CHECK(opened.empty());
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

KITFS_TEST(SettingsSidebarUsesMouseOnTvAndTopRightTouchIconOnPhones) {
    FileSystem fs;
    gMockState = {};
    kit2d::Kit kit {kit2d::Flags::INIT_VIDEO};
    kit2d::Window window {"Settings", 0, 0, 1280, 720, 0};
    kit2d::Graphics graphics;
    kit2d::SpriteBatch batch {2048};
    BrowserConfig config;
    config.layout = LayoutMode::Tv;
    config.autoDiscovery = false;
    config.asyncOperations = false;
    BrowserView view(fs, config);
    view.prepare();
    auto render = [&](kit2d::Rect bounds) {
        batch.begin(graphics); view.render(batch, bounds); batch.end();
    };
    render({0, 0, 1280, 720});
    view.handleInput(kit2d::PointerEvent {60, 110, true, false, 0});
    CHECK(view.controller().focusPane() == FocusPane::SettingsRail);
    render({0, 0, 1280, 720});
    view.handleInput(kit2d::PointerEvent {60, 180, true, false, 0});
    CHECK(view.controller().showHiddenFiles());
    view.controller().handleCommand(NavCommand::Right);
    view.setLayoutMode(LayoutMode::Phone);
    render({0, 0, 480, 900});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 446, 32});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 446, 32});
    CHECK(view.controller().focusPane() == FocusPane::SettingsRail);
    render({0, 0, 480, 900});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 100, 150});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 100, 150});
    CHECK(!view.controller().showHiddenFiles());
    const auto encoding = fs.fallbackFilenameEncoding();
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 100, 240});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 100, 240});
    CHECK(fs.fallbackFilenameEncoding() != encoding);
    CHECK(view.controller().focusPane() == FocusPane::SettingsRail);
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Down, 479, 880});
    view.handleInput(kit2d::TouchEvent {kit2d::TouchPhase::Up, 479, 880});
    CHECK(view.controller().focusPane() == FocusPane::FileList);
}

#endif // KITFS_TEST_EXTERNAL_BACKEND

int main() {
    return kitfs::test::runAll();
}
