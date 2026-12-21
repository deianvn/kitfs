#pragma once

#include <kit2d/core/Input.hpp>
#include <kit2d/core/Rect.hpp>
#include <kit2d/scene/Viewport.hpp>
#include <kit2d/sprite/SpriteBatch.hpp>

#include <array>
#include <string>

#include "BitmapFont.hpp"
#include "BrowserController.hpp"
#include "Theme.hpp"

namespace kitfs::ui {

    enum class LayoutMode {
        Auto,  // Phone layout on portrait/narrow bounds or after touch input; TV layout on wide screens
        Tv,    // 10-foot TV layout: File List + persistent Actions Rail on the right
        Phone  // Mobile touch layout: full-width File List, tap Back button, hold item for Actions sheet
    };

    enum class TouchPhase {
        Down,
        Move,
        Up,
        Cancel
    };

    // Embeddable kit2d UI widget that renders the adaptive TV & Phone file browser into any
    // kit2d::SpriteBatch and consumes kit2d::Input (keyboard, gamepad D-Pad/A/B, touch, mouse).
    // - On TV: D-Pad Up/Down navigates files, Right enters the Actions Rail.
    // - On Phone/Touch: Tap opens files/folders, vertical drag scrolls, holding a finger (~0.45s)
    //   over any file or folder opens the Context Actions bottom sheet with haptic feedback.
    class BrowserView {
    public:
        explicit BrowserView(FileSystem& fileSystem, Theme theme = {}, BrowserOptions options = {});

        // Call once from Stage::prepare() on the graphics thread.
        void prepare();
        bool setFont(std::string path, float pixelScale = 2.0f) { return atlas.setFont(std::move(path), pixelScale); }
        bool usesSmoothFonts() const noexcept { return atlas.usesSmoothFonts(); }
        // Rebuild GPU glyph/icon atlas after SDL_EVENT_RENDER_TARGETS_RESET / DEVICE_RESET.
        void rebuildGraphics() { atlas.build(); }

        // Adaptive TV / Phone layout configuration
        void setLayoutMode(LayoutMode mode) noexcept { layoutModeValue = mode; }
        LayoutMode layoutMode() const noexcept { return layoutModeValue; }
        bool isPhoneLayout() const noexcept;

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

        // Advance animations, long-press hold timer, and toast timers for custom host event loops.
        void tick(float deltaTime);

        // Direct finger/touch event API (window/screen coordinates, unprojected through viewport).
        // Supports tap to navigate, vertical drag to scroll, and holding finger over a row for Actions.
        void handleTouchInput(
            TouchPhase phase,
            float x,
            float y,
            const kit2d::Viewport* viewport = nullptr
        );

        // Pointer/scroll hit-testing in window/screen coordinates for custom host event loops.
        void handlePointerInput(
            float x,
            float y,
            bool leftClick,
            bool rightClick,
            int scrollY,
            const kit2d::Viewport* viewport = nullptr
        );

        // Render inside an active SpriteBatch pass (e.g. from Stage::render(spriteBatch)).
        void render(
            kit2d::SpriteBatch& spriteBatch,
            const kit2d::Rect& bounds = { 0, 0, 1280, 720 }
        );

        BrowserController& controller() noexcept { return ctrl; }
        const BrowserController& controller() const noexcept { return ctrl; }

        Theme& theme() noexcept { return uiTheme; }
        const Theme& theme() const noexcept { return uiTheme; }

    private:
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
            float dragAccumY { 0.0f };
            bool dragging { false };
            bool longPressFired { false };
            int pressedRowIndex { -1 };
        };

        struct ComputedLayout {
            bool phone { false };
            float pad { 20.0f };
            float rowH { 48.0f };
            float headerH { 84.0f };
            float footerH { 52.0f };
            float phoneBarH { 0.0f };
            float contentY { 0.0f };
            float contentH { 0.0f };
            float railW { 0.0f };
            float listX { 0.0f };
            float listW { 0.0f };
            float listInnerY { 0.0f };
            float listInnerH { 0.0f };
            bool hasBackButton { false };
            float backBtnX { 0.0f };
            float backBtnY { 0.0f };
            float backBtnW { 0.0f };
            float backBtnH { 0.0f };
        };

        float fontScale(float preferred) const noexcept { return uiTheme.textScale > 0.0f ? uiTheme.textScale : preferred; }
        ComputedLayout computeLayout(const kit2d::Rect& bounds) const;
        int hitTestFileRow(const ComputedLayout& layout, float px, float py) const noexcept;
        void handleTapAtWorldPos(kit2d::Vec2 pos, bool isRightClick, bool openOskOnFieldTap);

        void processRepeatableNav(bool pressed, bool justPressed, RepeatState& state, float dt, NavCommand cmd);
        void processKeyboardText(const kit2d::Input& input);
        void processPointer(const kit2d::Input& input, const kit2d::Viewport* viewport);

        void renderHeader(kit2d::SpriteBatch& batch, const kit2d::Rect& area, const ComputedLayout& layout) const;
        void renderFileList(kit2d::SpriteBatch& batch, const kit2d::Rect& area, const ComputedLayout& layout) const;
        void renderActionsRail(kit2d::SpriteBatch& batch, const kit2d::Rect& area) const;
        void renderPhoneActionBar(kit2d::SpriteBatch& batch, const kit2d::Rect& area) const;
        void renderFooter(kit2d::SpriteBatch& batch, const kit2d::Rect& area, const ComputedLayout& layout) const;
        void renderContextMenuModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const;
        void renderConflictModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const;
        void renderCredentialsModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const;
        void renderBusyModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const;

        kit2d::Color protocolColor(Protocol proto) const noexcept;
        static std::string formatFileSize(std::uint64_t bytes);

        BrowserController ctrl;
        Theme uiTheme;
        UiAtlas atlas;

        LayoutMode layoutModeValue { LayoutMode::Auto };
        bool seenTouchInput { false };
        float longPressSeconds { 0.45f };
        TouchGestureState touchState {};

        kit2d::Rect lastBounds { 0, 0, 1280, 720 };
        float pulseTime { 0.0f };
        RepeatState repeatUp;
        RepeatState repeatDown;
    };

} // namespace kitfs::ui
