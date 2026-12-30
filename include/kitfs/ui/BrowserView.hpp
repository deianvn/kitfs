#pragma once

#include <kit2d/core/Events.hpp>
#include <kit2d/core/Rect.hpp>
#include <kit2d/scene/Viewport.hpp>
#include <kit2d/sprite/SpriteBatch.hpp>

#include <array>
#include <string>
#include <utility>

#include "UiAtlas.hpp"
#include "BrowserConfig.hpp"
#include "BrowserController.hpp"

namespace kitfs::ui {

    // Embeddable kit2d UI widget that renders the adaptive TV & Phone file browser into any
    // kit2d::SpriteBatch and consumes kit2d::Input (keyboard, gamepad D-Pad/A/B, touch, mouse).
    // - On TV: D-Pad Up/Down navigates files, Right enters the Actions Rail.
    // - On Phone/Touch: Tap opens files/folders, vertical drag scrolls, holding a finger (~0.45s)
    //   over any file or folder opens the Context Actions bottom sheet with haptic feedback.
    class BrowserView {
    public:
        explicit BrowserView(FileSystem& fileSystem, BrowserConfig config = {});

        // Call once from Stage::prepare() on the graphics thread.
        void prepare();
        bool setFont(std::string path, float pixelScale = 2.0f) { return atlas.setFont(std::move(path), pixelScale); }
        bool usesSmoothFonts() const noexcept { return atlas.usesSmoothFonts(); }
        // Call when the Kit2D event frame reports a render reset.
        void rebuildGraphics() { atlas.build(); }

        // Adaptive TV / Phone layout configuration
        void setLayoutMode(LayoutMode mode) noexcept { layoutModeValue = mode; }
        LayoutMode layoutMode() const noexcept { return layoutModeValue; }
        bool isPhoneLayout() const noexcept;

        // Visual style flags (Flags::LOOK_MODERN for high-res fonts, Flags::LOOK_RETRO for pixel font)
        void setFlags(Flags flags);
        Flags flags() const noexcept { return flagsValue; }

        // Use a right-click popup in either layout, reserving long-press for real touch.
        void setDesktopMouseMode(bool enabled) noexcept { desktopMouseMode = enabled; }

        // Long-press threshold in seconds before opening the Context Actions sheet (default 0.45s).
        void setLongPressDuration(float seconds) noexcept;
        float longPressDuration() const noexcept { return longPressSeconds; }

        // Update input, key-repeat, touch long-press, focus animation, and toast timers.
        // Pass viewport so mouse/touch window coordinates unproject accurately into world space.
        void update(
            const kit2d::Input& input,
            float deltaTime,
            const kit2d::Viewport* viewport = nullptr
        );

        // Use this overload instead of the snapshot when the browser owns a manual frame.
        void update(const kit2d::EventFrame& frame, float deltaTime, const kit2d::Viewport* viewport = nullptr);

        // Advance animations, scroll momentum, long-press and toast timers for custom host event loops.
        void tick(float deltaTime);

        // Forward Kit2D events in arrival order. Omit the viewport for logical UI coordinates.
        void handleInput(const kit2d::PointerInput& event, const kit2d::Viewport* viewport = nullptr);

        // Render inside an active SpriteBatch pass.
        void render(
            kit2d::SpriteBatch& spriteBatch,
            const kit2d::Rect& bounds = { 0, 0, 1280, 720 }
        );

        BrowserController& controller() noexcept { return ctrl; }
        const BrowserController& controller() const noexcept { return ctrl; }

        Theme& theme() noexcept { return uiTheme; }
        const Theme& theme() const noexcept { return uiTheme; }

    private:
        using TouchPhase = kit2d::TouchPhase;

        void handleTouchInput(
            TouchPhase phase,
            float x,
            float y,
            const kit2d::Viewport* viewport = nullptr,
            bool fromMouse = false
        );

        // For mouse motion, pass both click flags false and scrollY zero.
        void handlePointerInput(
            float x,
            float y,
            bool leftClick,
            bool rightClick,
            int scrollY,
            const kit2d::Viewport* viewport = nullptr,
            float scrollDeltaY = 0.0f
        );

        struct RepeatState {
            bool held { false };
            float timer { 0.0f };
            bool repeating { false };
        };

        struct TouchGestureState {
            bool active { false };
            bool fromTouch { false };
            std::int64_t touchId { -1 };
            kit2d::Vec2 startPos { 0.0f, 0.0f };
            kit2d::Vec2 lastPos { 0.0f, 0.0f };
            float holdTimer { 0.0f };
            float lastMoveTime { 0.0f };
            float dragAccumY { 0.0f };
            bool interruptedScroll { false };
            bool dragging { false };
            bool longPressFired { false };
            int pressedRowIndex { -1 };
        };

        struct ComputedLayout;

        void syncScroll();
        void scrollByPixels(float pixels, float rowHeight);
        bool usesSmoothScroll() const noexcept { return hasFlag(flagsValue, Flags::SMOOTH_SCROLL); }
        float fractionalScroll() const noexcept { return (isPhoneLayout() || usesSmoothScroll()) ? scrollRemainder : 0.0f; }

        float fontScale(float preferred) const noexcept { return uiTheme.textScale > 0.0f ? uiTheme.textScale : preferred; }
        ComputedLayout computeLayout(const kit2d::Rect& bounds) const;
        int hitTestFileRow(const ComputedLayout& layout, float px, float py) const noexcept;
        void handleTapAtWorldPos(kit2d::Vec2 pos, bool isRightClick, bool fromTouch);
        void handleCredentialsTap(kit2d::Vec2 pos, bool openKeyboard);
        void handleListTap(kit2d::Vec2 pos, bool rightClick, bool fromTouch);

        void processRepeatableNav(bool pressed, bool justPressed, RepeatState& state, float dt, NavCommand cmd);
        void processKeyboardText(const kit2d::Input& input);
        void processPointer(const kit2d::Input& input, const kit2d::Viewport* viewport);

        void renderHeader(kit2d::SpriteBatch& batch, const kit2d::Rect& area, const ComputedLayout& layout) const;
        void renderFileList(kit2d::SpriteBatch& batch, const kit2d::Rect& area, const ComputedLayout& layout);
        void renderRow(kit2d::SpriteBatch& batch, int index, const ComputedLayout& layout,
                       float top, float width, float pulse) const;
        std::pair<Icon, kit2d::Color> rowIcon(const BrowserRow& row) const;
        kit2d::Color rowLabelColor(const BrowserRow& row, bool cut, bool focused, bool phone) const;
        void renderRowDetails(kit2d::SpriteBatch& batch, const BrowserRow& row, const ComputedLayout& layout,
                              float top, float right, bool cut) const;
        void renderActionPreview(kit2d::SpriteBatch& batch, const kit2d::Rect& area, float infoY) const;
        void renderActionsRail(kit2d::SpriteBatch& batch, const kit2d::Rect& area) const;
        void renderPhoneActionBar(kit2d::SpriteBatch& batch, const kit2d::Rect& area) const;
        void renderSettings(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds, const ComputedLayout& layout) const;
        void renderFooter(kit2d::SpriteBatch& batch, const kit2d::Rect& area, const ComputedLayout& layout) const;
        void renderContextMenu(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const;
        void renderConflictModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const;
        void renderDeleteConfirmation(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const;
        void renderCredentialsModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const;
        void renderNewFolderModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const;
        void renderKeyboard(kit2d::SpriteBatch& batch, float x, float y, float width, bool upper, int oskRow, int oskCol) const;
        void handleNewFolderTap(kit2d::Vec2 pos, bool openOskOnFieldTap);
        void renderBusyModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const;

        kit2d::Color protocolColor(Protocol proto) const noexcept;
        static std::string formatFileSize(std::uint64_t bytes);

        BrowserController ctrl;
        Theme uiTheme;
        UiAtlas atlas;

        LayoutMode layoutModeValue { LayoutMode::Auto };
        Flags flagsValue { Flags::LOOK_MODERN };
        bool desktopMouseMode { false };
        bool seenTouchInput { false };
        float longPressSeconds { 0.45f };
        TouchGestureState touchState {};
        float scrollRemainder { 0.0f };
        float scrollVelocity { 0.0f };
        int expectedScroll { 0 };
        int expectedFocus { 0 };
        std::size_t expectedRows { 0 };
        Uri scrollDirectory;
        bool scrollAtSources { true };
        bool scrollAtRecycleBin { false };

        kit2d::Rect lastBounds { 0, 0, 1280, 720 };
        float pulseTime { 0.0f };
        RepeatState repeatUp;
        RepeatState repeatDown;
    };

} // namespace kitfs::ui
