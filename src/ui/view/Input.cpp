#include "kitfs/ui/BrowserView.hpp"
#include "Layout.hpp"
#include <kit2d/core/Haptics.hpp>
#include <algorithm>
#include <cmath>

namespace kitfs::ui {

    namespace {

        bool isAnyControllerPressed(const kit2d::Input& input, kit2d::ControllerButton btn) {
            for (std::size_t i = 0; i < kit2d::Input::maxControllers; ++i) {
                if (input.controller(i).isPressed(btn))
                    return true;
            }
            return false;
        }

        bool isAnyControllerJustPressed(const kit2d::Input& input, kit2d::ControllerButton btn) {
            for (std::size_t i = 0; i < kit2d::Input::maxControllers; ++i) {
                if (input.controller(i).isJustPressed(btn))
                    return true;
            }
            return false;
        }

    } // namespace

    void BrowserView::processRepeatableNav(
        bool pressed,
        bool justPressed,
        RepeatState& state,
        float dt,
        NavCommand cmd
    ) {
        constexpr float initialDelay = 0.35f;
        constexpr float repeatInterval = 0.085f;

        if (justPressed) {
            ctrl.handleCommand(cmd);
            state.held = true;
            state.repeating = false;
            state.timer = 0.0f;
            return;
        }
        if (!pressed) {
            state.held = false;
            state.repeating = false;
            state.timer = 0.0f;
            return;
        }
        if (state.held) {
            state.timer += dt;
            const float threshold = state.repeating ? repeatInterval : initialDelay;
            if (state.timer >= threshold) {
                state.timer -= threshold;
                state.repeating = true;
                ctrl.handleCommand(cmd);
            }
        }
    }

    void BrowserView::processKeyboardText(const kit2d::Input& input) {
        const bool shift = input.keys.isPressed(kit2d::Key::ShiftLeft) ||
            input.keys.isPressed(kit2d::Key::ShiftRight);

        if (input.keys.isJustPressed(kit2d::Key::Backspace)) {
            ctrl.handleTextBackspace();
            return;
        }

        // Letters A..Z
        for (int i = 0; i < 26; ++i) {
            const auto key = static_cast<kit2d::Key>(static_cast<int>(kit2d::Key::A) + i);
            if (input.keys.isJustPressed(key)) {
                ctrl.handleTextInput(static_cast<char>((shift ? 'A' : 'a') + i));
            }
        }
        // Digits 0..9 (and shifted symbols)
        constexpr char shiftedDigits[10] = { ')', '!', '@', '#', '$', '%', '^', '&', '*', '(' };
        for (int i = 0; i < 10; ++i) {
            const auto key = static_cast<kit2d::Key>(static_cast<int>(kit2d::Key::Num0) + i);
            if (input.keys.isJustPressed(key)) {
                ctrl.handleTextInput(shift ? shiftedDigits[i] : static_cast<char>('0' + i));
            }
        }
        if (input.keys.isJustPressed(kit2d::Key::Space))
            ctrl.handleTextInput(' ');
    }

    void BrowserView::syncScroll() {
        if ((!isPhoneLayout() && !usesSmoothScroll()) ||
            expectedScroll != ctrl.scrollOffset() ||
            (ctrl.focusPane() == FocusPane::FileList && expectedFocus != ctrl.focusedRowIndex()) ||
            expectedRows != ctrl.rows().size() || scrollDirectory != ctrl.currentDirectory() ||
            scrollAtSources != ctrl.isAtSourcesRoot() || scrollAtRecycleBin != ctrl.isInRecycleBin()) {
            scrollRemainder = 0.0f;
            scrollVelocity = 0.0f;
        }
        if (ctrl.focusPane() != FocusPane::FileList) scrollVelocity = 0.0f;
        expectedScroll = ctrl.scrollOffset();
        expectedFocus = ctrl.focusedRowIndex();
        expectedRows = ctrl.rows().size();
        scrollDirectory = ctrl.currentDirectory();
        scrollAtSources = ctrl.isAtSourcesRoot();
        scrollAtRecycleBin = ctrl.isInRecycleBin();
    }

    void BrowserView::scrollByPixels(float pixels, float rowHeight) {
        const int maxRows = std::max(0, static_cast<int>(ctrl.rows().size()) - ctrl.visibleRowCount());
        const float maximum = static_cast<float>(maxRows) * rowHeight;
        const float offset = std::clamp(
            static_cast<float>(ctrl.scrollOffset()) * rowHeight + scrollRemainder + pixels, 0.0f, maximum);
        const int row = static_cast<int>(offset / rowHeight);
        ctrl.scrollByRows(row - ctrl.scrollOffset());
        scrollRemainder = offset - static_cast<float>(ctrl.scrollOffset()) * rowHeight;
        expectedScroll = ctrl.scrollOffset();
        expectedFocus = ctrl.focusedRowIndex();
        if (offset <= 0.0f || offset >= maximum) scrollVelocity = 0.0f;
    }

    void BrowserView::tick(float deltaTime) {
        pulseTime += deltaTime;
        ctrl.tick(deltaTime);
        syncScroll();
        if (!touchState.active && scrollVelocity != 0.0f && deltaTime > 0.0f) {
            constexpr float friction = 7.0f;
            const float decay = std::exp(-friction * deltaTime);
            scrollByPixels(scrollVelocity * (1.0f - decay) / friction, computeLayout(lastBounds).rowH);
            scrollVelocity *= decay;
            if (std::abs(scrollVelocity) < 5.0f) scrollVelocity = 0.0f;
        }

        // Long-press detection: holding a finger stationary over a file/folder row opens Context Actions!
        if (touchState.active && (touchState.fromTouch || !desktopMouseMode) &&
            !touchState.dragging && !touchState.longPressFired &&
            ctrl.focusPane() == FocusPane::FileList && touchState.pressedRowIndex >= 0 &&
            deltaTime > 0.0f) {
            touchState.holdTimer += deltaTime;
            if (touchState.holdTimer >= longPressSeconds) {
                touchState.longPressFired = true;
                if (ctrl.openContextMenuForRow(touchState.pressedRowIndex)) {
                    (void)kit2d::playHapticFeedback(kit2d::HapticEffect::Impact);
                }
            }
        }
    }

    void BrowserView::handleInput(const kit2d::PointerInput& event, const kit2d::Viewport* viewport) {
        if (const auto* touch = std::get_if<kit2d::TouchEvent>(&event)) {
            handleTouchInput(touch->phase, touch->x, touch->y, viewport, touch->fromMouse);
        } else {
            const auto& mouse = std::get<kit2d::PointerEvent>(event);
            handlePointerInput(mouse.x, mouse.y, mouse.leftClick, mouse.rightClick, mouse.scrollY, viewport, mouse.scrollDeltaY);
        }
    }

    void BrowserView::handleTouchInput(
        TouchPhase phase,
        float x,
        float y,
        const kit2d::Viewport* viewport,
        bool fromMouse
    ) {
        if (phase == TouchPhase::Down && !fromMouse)
            seenTouchInput = true;
        kit2d::Vec2 pos { x, y };
        if (viewport)
            pos = viewport->unproject(pos);

        syncScroll();
        const ComputedLayout layout = computeLayout(lastBounds);
        constexpr float kDragThresholdPx = 14.0f;

        switch (phase) {
            case TouchPhase::Down: {
                const bool interrupted = std::abs(scrollVelocity) > 5.0f;
                scrollVelocity = 0.0f;
                touchState = {};
                touchState.active = true;
                touchState.fromTouch = !fromMouse;
                touchState.startPos = pos;
                touchState.lastPos = pos;
                touchState.lastMoveTime = pulseTime;
                touchState.interruptedScroll = interrupted;
                if (ctrl.focusPane() == FocusPane::FileList) {
                    touchState.pressedRowIndex = hitTestFileRow(layout, pos.x, pos.y);
                }
                break;
            }
            case TouchPhase::Move: {
                if (!touchState.active)
                    return;
                const float dx = pos.x - touchState.startPos.x;
                const float dy = pos.y - touchState.startPos.y;
                if (!touchState.dragging && !touchState.longPressFired &&
                    (dx * dx + dy * dy) > (kDragThresholdPx * kDragThresholdPx)) {
                    touchState.dragging = true;
                }
                if (touchState.dragging && ctrl.focusPane() == FocusPane::FileList &&
                    touchState.pressedRowIndex >= 0) {
                    const float pixels = touchState.lastPos.y - pos.y;
                    if (layout.phone) {
                        if (pixels != 0.0f) {
                            const float elapsed = std::max(1.0f / 120.0f, pulseTime - touchState.lastMoveTime);
                            const float velocity = std::clamp(pixels / elapsed, -4000.0f, 4000.0f);
                            scrollVelocity = scrollVelocity * 0.35f + velocity * 0.65f;
                            scrollByPixels(pixels, layout.rowH);
                            touchState.lastMoveTime = pulseTime;
                        }
                    } else {
                        touchState.dragAccumY += pixels;
                        const int rows = static_cast<int>(touchState.dragAccumY / layout.rowH);
                        ctrl.scrollByRows(rows);
                        touchState.dragAccumY -= static_cast<float>(rows) * layout.rowH;
                        expectedScroll = ctrl.scrollOffset();
                        expectedFocus = ctrl.focusedRowIndex();
                    }
                }
                touchState.lastPos = pos;
                break;
            }
            case TouchPhase::Up: {
                if (!touchState.active)
                    return;
                const bool wasDragging = touchState.dragging || touchState.interruptedScroll;
                const bool wasLongPress = touchState.longPressFired;
                const bool fromTouch = touchState.fromTouch;
                if (!touchState.dragging || pulseTime - touchState.lastMoveTime > 0.1f ||
                    !fromTouch || !layout.phone) scrollVelocity = 0.0f;
                touchState = {};
                if (!wasDragging && !wasLongPress) {
                    handleTapAtWorldPos(pos, false, fromTouch);
                }
                break;
            }
            case TouchPhase::Cancel:
                touchState = {};
                scrollVelocity = 0.0f;
                if (ctrl.hasContextPopup())
                    ctrl.closeContextMenu();
                break;
        }
    }

    void BrowserView::processPointer(const kit2d::Input& input, const kit2d::Viewport* viewport) {
        // 1. Prioritize real touchscreens (phones / tablets) and suppress synthesized mouse clicks.
        const kit2d::Touch* activeTouch = nullptr;
        if (touchState.active && touchState.fromTouch) {
            for (std::size_t i = 0; i < kit2d::Input::maxTouches; ++i) {
                const auto& t = input.touch(i);
                if (t.id == touchState.touchId && (t.active || t.justReleased || t.canceled)) {
                    activeTouch = &t;
                    break;
                }
            }
        }
        bool anyTouchEvent = (activeTouch != nullptr);
        if (!activeTouch) {
            for (std::size_t i = 0; i < kit2d::Input::maxTouches; ++i) {
                const auto& t = input.touch(i);
                if (t.justPressed) {
                    activeTouch = &t;
                    anyTouchEvent = true;
                    break;
                }
                if (t.active || t.justReleased) {
                    anyTouchEvent = true;
                }
            }
        }

        if (activeTouch) {
            const float tx = static_cast<float>(activeTouch->position.x);
            const float ty = static_cast<float>(activeTouch->position.y);
            if (activeTouch->canceled) {
                handleTouchInput(TouchPhase::Cancel, tx, ty, viewport);
            } else if (activeTouch->justPressed) {
                handleTouchInput(TouchPhase::Down, tx, ty, viewport);
                touchState.touchId = activeTouch->id;
                if (activeTouch->justReleased) {
                    handleTouchInput(TouchPhase::Up, tx, ty, viewport);
                }
            } else if (activeTouch->justReleased) {
                handleTouchInput(TouchPhase::Up, tx, ty, viewport);
            } else if (activeTouch->active) {
                handleTouchInput(TouchPhase::Move, tx, ty, viewport);
            }
            return;
        }
        if (anyTouchEvent) {
            return;
        }

        // 2. Mouse input, including drag-scrolling in the phone layout.
        const float mx = static_cast<float>(input.mouse.position.x);
        const float my = static_cast<float>(input.mouse.position.y);
        const bool leftJust = input.mouse.isJustPressed(kit2d::MouseButton::Primary);
        const bool leftHeld = input.mouse.isPressed(kit2d::MouseButton::Primary);
        const bool leftRel = input.mouse.isJustReleased(kit2d::MouseButton::Primary);
        const bool rightJust = input.mouse.isJustPressed(kit2d::MouseButton::Secondary);

        if (input.mouse.scrollY != 0) {
            handlePointerInput(mx, my, false, false, input.mouse.scrollY, viewport);
        }
        if (input.mouse.delta.x != 0 || input.mouse.delta.y != 0) {
            handlePointerInput(mx, my, false, false, 0, viewport);
        }
        if (rightJust) {
            handlePointerInput(mx, my, false, true, 0, viewport);
            if (desktopMouseMode) return;
        }

        if (isPhoneLayout()) {
            if (leftJust) {
                handleTouchInput(TouchPhase::Down, mx, my, viewport, /*fromMouse=*/true);
                if (leftRel)
                    handleTouchInput(TouchPhase::Up, mx, my, viewport, /*fromMouse=*/true);
            } else if (touchState.active && !touchState.fromTouch) {
                const auto phase = (leftRel || !leftHeld) ? TouchPhase::Up : TouchPhase::Move;
                handleTouchInput(phase, mx, my, viewport, /*fromMouse=*/true);
            }
            return;
        }

        if (leftJust) {
            handlePointerInput(mx, my, true, false, 0, viewport);
        }
    }

    void BrowserView::handlePointerInput(
        float x,
        float y,
        bool leftClick,
        bool rightClick,
        int scrollY,
        const kit2d::Viewport* viewport,
        float scrollDeltaY
    ) {
        const bool hasWheel = (scrollY != 0) || (std::fabs(scrollDeltaY) > 1e-4f);
        if (hasWheel && ctrl.focusPane() == FocusPane::FileList) {
            if (usesSmoothScroll()) {
                syncScroll();
                const float rowH = std::max(24.0f, computeLayout(lastBounds).rowH);
                const float raw = (std::fabs(scrollDeltaY) > 1e-4f) ? scrollDeltaY : static_cast<float>(scrollY);
                const float deltaPx = -raw * rowH * 0.85f;
                scrollByPixels(deltaPx * 0.65f, rowH);
                scrollVelocity = std::clamp(scrollVelocity * 0.55f + deltaPx * 7.5f, -2400.0f, 2400.0f);
            } else if (scrollY != 0) {
                scrollRemainder = 0.0f;
                scrollVelocity = 0.0f;
                ctrl.handleCommand(scrollY > 0 ? NavCommand::Up : NavCommand::Down);
            }
        }

        const bool motion = !leftClick && !rightClick;
        if (motion && (hasWheel || !ctrl.hasContextPopup()))
            return;

        kit2d::Vec2 pos { x, y };
        if (viewport)
            pos = viewport->unproject(pos);

        if (motion) {
            const ContextMenuLayout menu(lastBounds, *ctrl.contextMenu());
            ctrl.focusContextMenuItem(menu.itemAt(pos));
            return;
        }
        if (desktopMouseMode && rightClick && !leftClick) {
            touchState = {};
            if (ctrl.contextMenu()) {
                const ContextMenuLayout menu(lastBounds, *ctrl.contextMenu());
                ctrl.closeContextMenu();
                if (menu.contains(pos)) return;
            }
            if (ctrl.focusPane() == FocusPane::FileList || ctrl.focusPane() == FocusPane::ActionsRail) {
                const int row = hitTestFileRow(computeLayout(lastBounds), pos.x, pos.y);
                if (row >= 0) (void)ctrl.openContextMenuForRow(row, pos);
            }
            return;
        }

        handleTapAtWorldPos(pos, rightClick && !leftClick, /*fromTouch=*/false);
    }

    void BrowserView::update(
        const kit2d::Input& input,
        float deltaTime,
        const kit2d::Viewport* viewport
    ) {
        tick(deltaTime);

        const bool typingCreds = ctrl.wantsTextInput();

        if (typingCreds) {
            processKeyboardText(input);
        }

        const bool upPressed = input.keys.isPressed(kit2d::Key::Up) ||
            (!typingCreds && input.keys.isPressed(kit2d::Key::W)) ||
            isAnyControllerPressed(input, kit2d::ControllerButton::DPadUp);
        const bool upJust = input.keys.isJustPressed(kit2d::Key::Up) ||
            (!typingCreds && input.keys.isJustPressed(kit2d::Key::W)) ||
            isAnyControllerJustPressed(input, kit2d::ControllerButton::DPadUp);

        const bool downPressed = input.keys.isPressed(kit2d::Key::Down) ||
            (!typingCreds && input.keys.isPressed(kit2d::Key::S)) ||
            isAnyControllerPressed(input, kit2d::ControllerButton::DPadDown);
        const bool downJust = input.keys.isJustPressed(kit2d::Key::Down) ||
            (!typingCreds && input.keys.isJustPressed(kit2d::Key::S)) ||
            isAnyControllerJustPressed(input, kit2d::ControllerButton::DPadDown);

        processRepeatableNav(upPressed, upJust, repeatUp, deltaTime, NavCommand::Up);
        processRepeatableNav(downPressed, downJust, repeatDown, deltaTime, NavCommand::Down);

        const bool rightJust = input.keys.isJustPressed(kit2d::Key::Right) ||
            (!typingCreds && input.keys.isJustPressed(kit2d::Key::D)) ||
            isAnyControllerJustPressed(input, kit2d::ControllerButton::DPadRight);
        if (rightJust)
            ctrl.handleCommand(NavCommand::Right);

        const bool leftJust = input.keys.isJustPressed(kit2d::Key::Left) ||
            (!typingCreds && input.keys.isJustPressed(kit2d::Key::A)) ||
            isAnyControllerJustPressed(input, kit2d::ControllerButton::DPadLeft);
        if (leftJust)
            ctrl.handleCommand(NavCommand::Left);

        const bool confirmJust = input.keys.isJustPressed(kit2d::Key::Enter) ||
            (!typingCreds && input.keys.isJustPressed(kit2d::Key::Space)) ||
            isAnyControllerJustPressed(input, kit2d::ControllerButton::A);
        if (confirmJust)
            ctrl.handleCommand(NavCommand::Confirm);

        const bool backJust = input.keys.isJustPressed(kit2d::Key::Escape) ||
            (!typingCreds && input.keys.isJustPressed(kit2d::Key::Backspace)) ||
            isAnyControllerJustPressed(input, kit2d::ControllerButton::B);
        if (backJust)
            ctrl.handleCommand(NavCommand::Back);

        if (input.keys.isJustPressed(kit2d::Key::Tab) && ctrl.focusPane() == FocusPane::CredentialsModal)
            ctrl.handleCommand(NavCommand::Down);

        processPointer(input, viewport);
    }

} // namespace kitfs::ui
