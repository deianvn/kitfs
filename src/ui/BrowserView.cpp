#include "kitfs/ui/BrowserView.hpp"

#include <kit2d/core/Haptics.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace kitfs::ui {

    namespace {

        bool pointInRect(float px, float py, float rx, float ry, float rw, float rh) noexcept {
            return px >= rx && px < rx + rw && py >= ry && py < ry + rh;
        }

        kit2d::Color lerpColor(kit2d::Color a, kit2d::Color b, float t) noexcept {
            t = std::clamp(t, 0.0f, 1.0f);
            auto mix = [t](std::uint8_t c0, std::uint8_t c1) -> std::uint8_t {
                return static_cast<std::uint8_t>(
                    static_cast<float>(c0) + (static_cast<float>(c1) - static_cast<float>(c0)) * t
                );
            };
            return { mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), mix(a.a, b.a) };
        }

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

        Icon iconForAction(ActionKind kind) noexcept {
            switch (kind) {
                case ActionKind::Copy: return Icon::Copy;
                case ActionKind::Cut: return Icon::Cut;
                case ActionKind::Paste: return Icon::Paste;
                case ActionKind::Select: return Icon::Select;
                case ActionKind::Favourite: return Icon::Star;
                case ActionKind::CopyPath: return Icon::Link;
                case ActionKind::Extract:
                case ActionKind::CreateZip:
                case ActionKind::ExtractAutoSubfolder: return Icon::Archive;
                case ActionKind::OpenWith: return Icon::ChevronRight;
                default: return Icon::File;
            }
        }

    } // namespace

    BrowserView::BrowserView(FileSystem& fileSystem, Theme theme, BrowserOptions options)
        : ctrl(fileSystem, std::move(options)), uiTheme(theme) {}

    void BrowserView::prepare() {
        if (!atlas.isReady()) (void)atlas.setFont();
        if (!atlas.isReady())
            atlas.build();
    }

    bool BrowserView::isPhoneLayout() const noexcept {
        if (layoutModeValue == LayoutMode::Phone)
            return true;
        if (layoutModeValue == LayoutMode::Tv)
            return false;
        // Auto: switch to Phone layout on portrait/narrow displays or once touch input is used.
        return seenTouchInput || lastBounds.height > lastBounds.width || lastBounds.width < 820;
    }

    void BrowserView::setLongPressDuration(float seconds) noexcept {
        longPressSeconds = std::clamp(seconds, 0.15f, 2.0f);
    }

    BrowserView::ComputedLayout BrowserView::computeLayout(const kit2d::Rect& bounds) const {
        ComputedLayout layout;
        const float bx = static_cast<float>(bounds.x);
        const float by = static_cast<float>(bounds.y);
        const float bw = static_cast<float>(bounds.width);
        const float bh = static_cast<float>(bounds.height);

        layout.phone = isPhoneLayout();
        layout.pad = layout.phone ? std::min(uiTheme.padding, 12.0f) : uiTheme.padding;
        layout.rowH = layout.phone ? std::max(uiTheme.rowHeight, 56.0f) : uiTheme.rowHeight;
        layout.headerH = uiTheme.headerHeight;
        layout.footerH = layout.phone ? std::min(uiTheme.footerHeight, 44.0f) : uiTheme.footerHeight;

        const bool showPhoneBar = layout.phone && !ctrl.isAtSourcesRoot() &&
            (ctrl.isSelectMode() || !ctrl.clipboard().empty());
        layout.phoneBarH = showPhoneBar ? 58.0f : 0.0f;

        layout.contentY = by + layout.headerH + layout.pad * 0.5f;
        layout.contentH = std::max(120.0f, bh - layout.headerH - layout.footerH - layout.phoneBarH - layout.pad);
        layout.railW = (layout.phone || ctrl.isAtSourcesRoot() || ctrl.visibleActions().empty()) ? 0.0f : uiTheme.actionRailWidth;
        layout.listX = bx + layout.pad;
        layout.listW = std::max(120.0f, bw - layout.pad * 2.0f - (layout.railW > 0.0f ? (layout.railW + layout.pad * 0.75f) : 0.0f));
        layout.listInnerY = layout.contentY + 42.0f;
        layout.listInnerH = std::max(40.0f, layout.contentH - 46.0f);

        layout.hasBackButton = layout.phone && !ctrl.isAtSourcesRoot();
        layout.backBtnX = bx + layout.pad;
        layout.backBtnY = by + 11.0f;
        layout.backBtnW = 98.0f;
        layout.backBtnH = 30.0f;
        return layout;
    }

    int BrowserView::hitTestFileRow(const ComputedLayout& layout, float px, float py) const noexcept {
        if (!pointInRect(px, py, layout.listX, layout.listInnerY, layout.listW, layout.listInnerH))
            return -1;
        const int relIdx = static_cast<int>((py - layout.listInnerY) / layout.rowH);
        const int rowIdx = ctrl.scrollOffset() + relIdx;
        if (rowIdx >= 0 && rowIdx < static_cast<int>(ctrl.rows().size()))
            return rowIdx;
        return -1;
    }

    kit2d::Color BrowserView::protocolColor(Protocol proto) const noexcept {
        switch (proto) {
            case Protocol::Local: return uiTheme.badgeLocal;
            case Protocol::WebDav:
            case Protocol::WebDavs: return uiTheme.badgeWebDav;
            case Protocol::Ftp:
            case Protocol::Ftps: return uiTheme.badgeFtp;
            case Protocol::Smb:
            case Protocol::Smbs: return uiTheme.badgeSmb;
            default: return uiTheme.accent;
        }
    }

    std::string BrowserView::formatFileSize(std::uint64_t bytes) {
        char buf[32] {};
        if (bytes < 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
        } else if (bytes < 1024ULL * 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
        } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        } else {
            std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
        }
        return buf;
    }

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

    void BrowserView::tick(float deltaTime) {
        pulseTime += deltaTime;
        ctrl.tick(deltaTime);

        // Long-press detection: holding a finger stationary over a file/folder row opens Context Actions!
        if (touchState.active && !touchState.dragging && !touchState.longPressFired &&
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

    void BrowserView::handleTouchInput(
        TouchPhase phase,
        float x,
        float y,
        const kit2d::Viewport* viewport
    ) {
        seenTouchInput = true;
        kit2d::Vec2 pos { x, y };
        if (viewport)
            pos = viewport->unproject(pos);

        const ComputedLayout layout = computeLayout(lastBounds);
        constexpr float kDragThresholdPx = 14.0f;

        switch (phase) {
            case TouchPhase::Down: {
                touchState = {};
                touchState.active = true;
                touchState.fromTouch = true;
                touchState.startPos = pos;
                touchState.lastPos = pos;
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
                if (touchState.dragging && ctrl.focusPane() == FocusPane::FileList) {
                    touchState.dragAccumY += (pos.y - touchState.lastPos.y);
                    while (touchState.dragAccumY <= -layout.rowH) {
                        ctrl.scrollByRows(+1);
                        touchState.dragAccumY += layout.rowH;
                    }
                    while (touchState.dragAccumY >= layout.rowH) {
                        ctrl.scrollByRows(-1);
                        touchState.dragAccumY -= layout.rowH;
                    }
                }
                touchState.lastPos = pos;
                break;
            }
            case TouchPhase::Up: {
                if (!touchState.active)
                    return;
                const bool wasDragging = touchState.dragging;
                const bool wasLongPress = touchState.longPressFired;
                touchState = {};
                if (!wasDragging && !wasLongPress) {
                    handleTapAtWorldPos(pos, false, /*openOskOnFieldTap=*/true);
                }
                break;
            }
            case TouchPhase::Cancel:
                touchState = {};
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

        // 2. Desktop mouse input: in Phone mode also supports mouse press-and-hold for long-press!
        const float mx = static_cast<float>(input.mouse.position.x);
        const float my = static_cast<float>(input.mouse.position.y);
        const bool leftJust = input.mouse.isJustPressed(kit2d::MouseButton::Primary);
        const bool leftHeld = input.mouse.isPressed(kit2d::MouseButton::Primary);
        const bool leftRel = input.mouse.isJustReleased(kit2d::MouseButton::Primary);
        const bool rightJust = input.mouse.isJustPressed(kit2d::MouseButton::Secondary);

        if (input.mouse.scrollY != 0) {
            handlePointerInput(mx, my, false, false, input.mouse.scrollY, viewport);
        }
        if (rightJust) {
            handlePointerInput(mx, my, false, true, 0, viewport);
        }

        if (isPhoneLayout()) {
            kit2d::Vec2 pos { mx, my };
            if (viewport)
                pos = viewport->unproject(pos);
            const ComputedLayout layout = computeLayout(lastBounds);
            constexpr float kDragThresholdPx = 14.0f;

            if (leftJust) {
                touchState = {};
                touchState.active = true;
                touchState.fromTouch = false;
                touchState.startPos = pos;
                touchState.lastPos = pos;
                if (ctrl.focusPane() == FocusPane::FileList) {
                    touchState.pressedRowIndex = hitTestFileRow(layout, pos.x, pos.y);
                }
                if (leftRel) {
                    touchState = {};
                    handleTapAtWorldPos(pos, false, /*openOskOnFieldTap=*/true);
                }
            } else if (touchState.active && !touchState.fromTouch) {
                if (leftRel || !leftHeld) {
                    const bool wasDragging = touchState.dragging;
                    const bool wasLongPress = touchState.longPressFired;
                    touchState = {};
                    if (!wasDragging && !wasLongPress) {
                        handleTapAtWorldPos(pos, false, /*openOskOnFieldTap=*/true);
                    }
                } else {
                    const float dx = pos.x - touchState.startPos.x;
                    const float dy = pos.y - touchState.startPos.y;
                    if (!touchState.dragging && !touchState.longPressFired &&
                        (dx * dx + dy * dy) > (kDragThresholdPx * kDragThresholdPx)) {
                        touchState.dragging = true;
                    }
                    if (touchState.dragging && ctrl.focusPane() == FocusPane::FileList) {
                        touchState.dragAccumY += (pos.y - touchState.lastPos.y);
                        while (touchState.dragAccumY <= -layout.rowH) {
                            ctrl.scrollByRows(+1);
                            touchState.dragAccumY += layout.rowH;
                        }
                        while (touchState.dragAccumY >= layout.rowH) {
                            ctrl.scrollByRows(-1);
                            touchState.dragAccumY -= layout.rowH;
                        }
                    }
                    touchState.lastPos = pos;
                }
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
        const kit2d::Viewport* viewport
    ) {
        if (scrollY != 0 && ctrl.focusPane() == FocusPane::FileList) {
            ctrl.handleCommand(scrollY > 0 ? NavCommand::Up : NavCommand::Down);
        }

        if (!leftClick && !rightClick)
            return;

        kit2d::Vec2 pos { x, y };
        if (viewport)
            pos = viewport->unproject(pos);

        handleTapAtWorldPos(pos, rightClick && !leftClick, /*openOskOnFieldTap=*/isPhoneLayout());
    }

    void BrowserView::handleTapAtWorldPos(kit2d::Vec2 pos, bool isRightClick, bool openOskOnFieldTap) {
        const float bx = static_cast<float>(lastBounds.x);
        const float by = static_cast<float>(lastBounds.y);
        const float bw = static_cast<float>(lastBounds.width);
        const float bh = static_cast<float>(lastBounds.height);
        const ComputedLayout layout = computeLayout(lastBounds);

        // Modal tap handling
        if (ctrl.focusPane() == FocusPane::BusyModal && ctrl.busyDialog()) {
            const auto& dlg = *ctrl.busyDialog();
            const float mw = std::min(680.0f, bw - 48.0f);
            const float mh = dlg.determinate ? 250.0f : 210.0f;
            const float mx = bx + (bw - mw) * 0.5f;
            const float my = by + (bh - mh) * 0.5f;
            const float btnW = std::min(240.0f, mw - 48.0f);
            const float btnX = mx + (mw - btnW) * 0.5f;
            const float btnY = my + mh - 62.0f;
            if (dlg.cancellable && !isRightClick && pointInRect(pos.x, pos.y, btnX, btnY, btnW, 42.0f)) {
                ctrl.cancelBusyOperation();
            }
            return;
        }

        if (ctrl.focusPane() == FocusPane::ContextMenu && ctrl.contextMenu()) {
            const auto& menu = *ctrl.contextMenu();
            const float mw = std::min(560.0f, bw - 32.0f);
            const bool compact = menu.items.size() > 6;
            const float headerPart = compact ? 80.0f : 88.0f;
            const float itemH = compact ? 44.0f : 50.0f;
            const float itemGap = compact ? 6.0f : 8.0f;
            const float cancelH = compact ? 44.0f : 48.0f;
            constexpr float bottomPad = 18.0f;
            const float mh = std::min(
                bh - 32.0f,
                headerPart + static_cast<float>(menu.items.size()) * (itemH + itemGap) + 8.0f + cancelH + bottomPad
            );
            const float mx = bx + (bw - mw) * 0.5f;
            const float my = by + bh - mh - 16.0f;

            if (!pointInRect(pos.x, pos.y, mx, my, mw, mh)) {
                ctrl.closeContextMenu();
                return;
            }
            for (int i = 0; i < static_cast<int>(menu.items.size()); ++i) {
                const float iy = my + headerPart + static_cast<float>(i) * (itemH + itemGap);
                if (pointInRect(pos.x, pos.y, mx + 18.0f, iy, mw - 36.0f, itemH)) {
                    ctrl.activateContextMenuItem(i);
                    return;
                }
            }
            const float cancelY = my + headerPart + static_cast<float>(menu.items.size()) * (itemH + itemGap) + 8.0f;
            if (pointInRect(pos.x, pos.y, mx + 18.0f, cancelY, mw - 36.0f, cancelH)) {
                ctrl.closeContextMenu();
            }
            return;
        }

        if (ctrl.focusPane() == FocusPane::ConflictModal && ctrl.conflictDialog()) {
            const auto& dlg = *ctrl.conflictDialog();
            const float mw = std::min(680.0f, bw - 48.0f);
            const float mh = 150.0f + static_cast<float>(dlg.choices.size()) * 58.0f;
            const float mx = bx + (bw - mw) * 0.5f;
            const float my = by + (bh - mh) * 0.5f;
            for (int i = 0; i < static_cast<int>(dlg.choices.size()); ++i) {
                const float cy = my + 122.0f + static_cast<float>(i) * 58.0f;
                if (pointInRect(pos.x, pos.y, mx + 24.0f, cy, mw - 48.0f, 48.0f)) {
                    ctrl.activateConflictChoice(i);
                    return;
                }
            }
            return;
        }

        if (ctrl.focusPane() == FocusPane::CredentialsModal && ctrl.credentialsDialog()) {
            const auto& dlg = *ctrl.credentialsDialog();
            const float mw = std::min(uiTheme.textScale > 0 ? 1080.0f : 740.0f, bw - 36.0f);
            float baseH = 292.0f;
            if (dlg.showDomain) baseH += 54.0f;
            if (dlg.showSaveCredentials) baseH += 46.0f;
            const float mh = dlg.oskOpen ? (baseH + 220.0f) : baseH;
            const float mx = bx + (bw - mw) * 0.5f;
            const float my = std::max(by + 12.0f, by + (bh - mh) * 0.5f);
            const float labelW = std::min(uiTheme.textScale > 0 ? 260.0f : 146.0f, mw * 0.30f);
            const float fieldX = mx + 24.0f + labelW;
            const float fieldW = mw - 48.0f - labelW;

            float curY = my + 94.0f;
            if (pointInRect(pos.x, pos.y, fieldX, curY, fieldW, 40.0f)) {
                ctrl.focusCredentialField(CredentialsDialogState::Field::Username, openOskOnFieldTap);
                return;
            }
            curY += 54.0f;
            if (pointInRect(pos.x, pos.y, fieldX, curY, fieldW, 40.0f)) {
                ctrl.focusCredentialField(CredentialsDialogState::Field::Password, openOskOnFieldTap);
                return;
            }
            curY += 54.0f;
            if (dlg.showDomain) {
                if (pointInRect(pos.x, pos.y, fieldX, curY, fieldW, 40.0f)) {
                    ctrl.focusCredentialField(CredentialsDialogState::Field::Domain, openOskOnFieldTap);
                    return;
                }
                curY += 54.0f;
            }
            if (dlg.showSaveCredentials) {
                if (pointInRect(pos.x, pos.y, mx + 24.0f, curY, mw - 48.0f, 38.0f)) {
                    ctrl.toggleSaveCredentials();
                    return;
                }
                curY += 46.0f;
            }
            const float btnW = (mw - 68.0f) * 0.5f;
            if (pointInRect(pos.x, pos.y, mx + 24.0f, curY + 8.0f, btnW, 46.0f)) {
                ctrl.confirmCredentialsModal();
                return;
            }
            if (pointInRect(pos.x, pos.y, mx + 44.0f + btnW, curY + 8.0f, btnW, 46.0f)) {
                ctrl.cancelCredentialsModal();
                return;
            }

            // Touch / pointer hit-testing for the On-Screen Keyboard keys
            if (dlg.oskOpen) {
                const float oskY = curY + 72.0f;
                const auto& rows = BrowserController::oskRows(dlg.oskUpper);
                const float keyH = uiTheme.textScale > 0 ? 42.0f : 34.0f;
                constexpr float keyGap = 4.0f;
                for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
                    const auto& rowStr = rows[static_cast<std::size_t>(r)];
                    const float keyW = (mw - 48.0f - keyGap * static_cast<float>(rowStr.size() - 1)) /
                        static_cast<float>(rowStr.size());
                    for (int c = 0; c < static_cast<int>(rowStr.size()); ++c) {
                        const float kx = mx + 24.0f + static_cast<float>(c) * (keyW + keyGap);
                        const float ky = oskY + static_cast<float>(r) * (keyH + keyGap);
                        if (pointInRect(pos.x, pos.y, kx, ky, keyW, keyH)) {
                            ctrl.tapCredentialsOskKey(r, c);
                            return;
                        }
                    }
                }
                const int utilRow = static_cast<int>(rows.size());
                const float utilW = (mw - 48.0f - keyGap * 3.0f) / 4.0f;
                const float utilY = oskY + static_cast<float>(utilRow) * (keyH + keyGap);
                for (int c = 0; c < 4; ++c) {
                    const float kx = mx + 24.0f + static_cast<float>(c) * (utilW + keyGap);
                    if (pointInRect(pos.x, pos.y, kx, utilY, utilW, keyH)) {
                        ctrl.tapCredentialsOskKey(utilRow, c);
                        return;
                    }
                }
            }
            return;
        }

        // Phone header Back button
        if (layout.hasBackButton && !isRightClick &&
            pointInRect(pos.x, pos.y, layout.backBtnX, layout.backBtnY, layout.backBtnW, layout.backBtnH)) {
            ctrl.handleCommand(NavCommand::Back);
            return;
        }

        // Phone floating Bottom Action Bar (Select Mode / Paste Clipboard)
        if (layout.phoneBarH > 0.0f && !isRightClick) {
            const float barY = by + bh - layout.footerH - layout.phoneBarH;
            if (pointInRect(pos.x, pos.y, bx, barY, bw, layout.phoneBarH)) {
                const float btnW = (bw - layout.pad * 3.0f) * 0.5f;
                const float leftX = bx + layout.pad;
                const float rightX = bx + layout.pad * 2.0f + btnW;
                if (pointInRect(pos.x, pos.y, leftX, barY + 7.0f, btnW, 44.0f)) {
                    if (ctrl.isSelectMode()) {
                        (void)ctrl.openContextMenuForRow(-1);
                    } else {
                        ctrl.activateAction(ActionKind::Paste);
                    }
                } else if (pointInRect(pos.x, pos.y, rightX, barY + 7.0f, btnW, 44.0f)) {
                    if (ctrl.isSelectMode()) {
                        ctrl.exitSelectMode();
                    } else {
                        ctrl.clearClipboard();
                    }
                }
                return;
            }
        }

        // Check file list rows
        const int rowIdx = hitTestFileRow(layout, pos.x, pos.y);
        if (rowIdx >= 0) {
            if (isRightClick) {
                if (layout.phone) {
                    (void)ctrl.openContextMenuForRow(rowIdx);
                } else {
                    ctrl.rightClickFileRow(rowIdx);
                }
            } else {
                ctrl.activateFileRow(rowIdx);
            }
            return;
        }

        // Check TV Actions Rail buttons
        if (layout.railW > 0.0f) {
            const auto actions = ctrl.visibleActions();
            const bool compact = actions.size() > 6;
            const float railX = layout.listX + layout.listW + layout.pad * 0.75f;
            const float btnStartY = layout.contentY + 48.0f;
            const float btnH = compact ? 40.0f : 48.0f;
            const float btnGap = compact ? 5.0f : 8.0f;
            for (int i = 0; i < static_cast<int>(actions.size()); ++i) {
                const float btnY = btnStartY + static_cast<float>(i) * (btnH + btnGap);
                if (pointInRect(pos.x, pos.y, railX + 16.0f, btnY, layout.railW - 32.0f, btnH)) {
                    ctrl.activateAction(actions[static_cast<std::size_t>(i)]);
                    return;
                }
            }
        }
    }

    void BrowserView::update(
        const kit2d::Input& input,
        float deltaTime,
        const kit2d::Viewport* viewport
    ) {
        tick(deltaTime);

        // When typing into the credentials modal without OSK open, accept hardware keyboard text
        const bool typingCreds = ctrl.focusPane() == FocusPane::CredentialsModal &&
            ctrl.credentialsDialog() && !ctrl.credentialsDialog()->oskOpen &&
            (ctrl.credentialsDialog()->focusedField == CredentialsDialogState::Field::Username ||
             ctrl.credentialsDialog()->focusedField == CredentialsDialogState::Field::Password ||
             ctrl.credentialsDialog()->focusedField == CredentialsDialogState::Field::Domain);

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

    void BrowserView::render(kit2d::SpriteBatch& spriteBatch, const kit2d::Rect& bounds) {
        if (!atlas.isReady())
            return;

        lastBounds = bounds;
        const float bx = static_cast<float>(bounds.x);
        const float by = static_cast<float>(bounds.y);
        const float bw = static_cast<float>(bounds.width);
        const float bh = static_cast<float>(bounds.height);
        const ComputedLayout layout = computeLayout(bounds);

        // Background
        atlas.drawRect(spriteBatch, bx, by, bw, bh, uiTheme.background);

        // Header
        const kit2d::Rect headerRect {
            bounds.x, bounds.y, bounds.width, static_cast<int>(layout.headerH)
        };
        renderHeader(spriteBatch, headerRect, layout);

        // Main content: Full-width File List (Phone / Sources) or File List + Actions Rail (TV)
        const int fitRows = std::max(1, static_cast<int>(layout.listInnerH / layout.rowH));
        ctrl.setVisibleRowCount(fitRows);

        renderFileList(
            spriteBatch,
            kit2d::Rect {
                static_cast<int>(layout.listX), static_cast<int>(layout.contentY),
                static_cast<int>(layout.listW), static_cast<int>(layout.contentH)
            },
            layout
        );

        if (layout.railW > 0.0f) {
            const float railX = layout.listX + layout.listW + layout.pad * 0.75f;
            renderActionsRail(
                spriteBatch,
                kit2d::Rect {
                    static_cast<int>(railX), static_cast<int>(layout.contentY),
                    static_cast<int>(layout.railW), static_cast<int>(layout.contentH)
                }
            );
        }

        // Phone bottom quick-action bar (when Select Mode or Clipboard is active)
        if (layout.phoneBarH > 0.0f) {
            renderPhoneActionBar(
                spriteBatch,
                kit2d::Rect {
                    bounds.x,
                    bounds.y + bounds.height - static_cast<int>(layout.footerH + layout.phoneBarH),
                    bounds.width,
                    static_cast<int>(layout.phoneBarH)
                }
            );
        }

        // Footer
        renderFooter(
            spriteBatch,
            kit2d::Rect {
                bounds.x, bounds.y + bounds.height - static_cast<int>(layout.footerH),
                bounds.width, static_cast<int>(layout.footerH)
            },
            layout
        );

        // Active modal overlay (Busy Progress, Context Actions Sheet, Conflict, or Credentials)
        if (ctrl.focusPane() == FocusPane::BusyModal && ctrl.busyDialog()) {
            renderBusyModal(spriteBatch, bounds);
        } else if (ctrl.focusPane() == FocusPane::ContextMenu && ctrl.contextMenu()) {
            renderContextMenuModal(spriteBatch, bounds);
        } else if (ctrl.focusPane() == FocusPane::ConflictModal && ctrl.conflictDialog()) {
            renderConflictModal(spriteBatch, bounds);
        } else if (ctrl.focusPane() == FocusPane::CredentialsModal && ctrl.credentialsDialog()) {
            renderCredentialsModal(spriteBatch, bounds);
        }
    }

    void BrowserView::renderHeader(
        kit2d::SpriteBatch& batch,
        const kit2d::Rect& area,
        const ComputedLayout& layout
    ) const {
        const float x = static_cast<float>(area.x);
        const float y = static_cast<float>(area.y);
        const float w = static_cast<float>(area.width);
        const float h = static_cast<float>(area.height);

        atlas.drawRect(batch, x, y, w, h, uiTheme.headerBg);
        atlas.drawRect(batch, x, y + h - 2.0f, w, 2.0f, uiTheme.panelBorder);

        const float pad = layout.pad;
        float titleStartX = x + pad;

        // Tap-friendly Back button on Phones when inside a directory
        if (layout.hasBackButton) {
            atlas.drawRect(batch, layout.backBtnX, layout.backBtnY, layout.backBtnW, layout.backBtnH, uiTheme.actionIdle);
            atlas.drawBorder(batch, layout.backBtnX, layout.backBtnY, layout.backBtnW, layout.backBtnH, 1.5f, uiTheme.accent);
            atlas.drawText(batch, "< BACK", layout.backBtnX + 12.0f, layout.backBtnY + 8.0f, fontScale(2.0f), uiTheme.accent);
            titleStartX = layout.backBtnX + layout.backBtnW + 12.0f;
        }

        const std::string& title = ctrl.headerTitle();
        const std::size_t titleLen = countUtf8Codepoints(title);
        const float titleScale = layout.phone ? 2.2f : ((titleLen <= 10) ? 3.0f : 2.2f);
        const float titleY = (titleScale > 2.5f) ? (y + 14.0f) : (y + 17.0f);
        const float rightReserve = layout.phone ? 120.0f : 420.0f;
        const float maxTitleW = std::max(90.0f, (x + w - pad - rightReserve) - titleStartX);
        atlas.drawText(batch, title, titleStartX, titleY, fontScale(titleScale), uiTheme.accent, maxTitleW);

        // Protocol & Location Badge
        const Protocol proto = ctrl.isAtSourcesRoot() ? Protocol::Unknown : ctrl.currentDirectory().protocol();
        const std::string badgeText = ctrl.isAtSourcesRoot() ? "SOURCES" : std::string(protocolBadge(proto));
        const kit2d::Color badgeCol = ctrl.isAtSourcesRoot() ? uiTheme.accent : protocolColor(proto);
        const float measuredTitleW = std::min(maxTitleW, atlas.measureTextWidth(title, fontScale(titleScale)));
        const float badgeX = titleStartX + measuredTitleW + 14.0f;
        const float badgeW = atlas.measureTextWidth(badgeText, fontScale(1.8f)) + 18.0f;
        if (badgeX + badgeW < x + w - pad) {
            atlas.drawRect(batch, badgeX, y + 13.0f, badgeW, std::max(24.0f, 7.0f * fontScale(1.8f) + 10.0f), badgeCol);
            atlas.drawText(batch, badgeText, badgeX + 9.0f, y + 19.0f, fontScale(1.8f), uiTheme.background);
        }

        // Current path / breadcrumb
        const std::string location = ctrl.isAtSourcesRoot()
            ? (layout.phone ? "Tap a source to browse" : "Select a storage source (Local / WebDAV / FTP / SMB)")
            : ctrl.fileSystem().displayPathForUri(ctrl.currentDirectory());
        const float locMaxW = layout.phone ? (w - pad * 2.0f) : (w - pad * 2.0f - 280.0f);
        atlas.drawText(batch, location, x + pad, y + 52.0f, fontScale(layout.phone ? 1.8f : 2.0f), uiTheme.textPrimary, locMaxW);

        // Right-side status pills: Select Mode and Clipboard (TV mode; Phone uses bottom bar)
        if (!layout.phone) {
            float pillRight = x + w - pad;

            if (!ctrl.clipboard().empty()) {
                const bool isCut = ctrl.clipboard().mode == ClipboardMode::Cut;
                const std::string clipText = (isCut ? "CUT: " : "COPY: ") +
                    std::to_string(ctrl.clipboard().items.size());
                const float pw = atlas.measureTextWidth(clipText, fontScale(2.0f)) + 22.0f;
                pillRight -= pw;
                const kit2d::Color pillBg = isCut ? uiTheme.accentWarm : uiTheme.accent;
                atlas.drawRect(batch, pillRight, y + 13.0f, pw, std::max(26.0f, 7.0f * fontScale(2.0f) + 10.0f), pillBg);
                atlas.drawText(batch, clipText, pillRight + 11.0f, y + 19.0f, fontScale(2.0f), uiTheme.background);
                pillRight -= 10.0f;
            }

            if (ctrl.isSelectMode()) {
                const std::string selText = "SELECT MODE: " + std::to_string(ctrl.selectedCount());
                const float pw = atlas.measureTextWidth(selText, fontScale(2.0f)) + 22.0f;
                pillRight -= pw;
                atlas.drawRect(batch, pillRight, y + 13.0f, pw, std::max(26.0f, 7.0f * fontScale(2.0f) + 10.0f), uiTheme.success);
                atlas.drawText(batch, selText, pillRight + 11.0f, y + 19.0f, fontScale(2.0f), uiTheme.background);
            }
        }
    }

    void BrowserView::renderFileList(
        kit2d::SpriteBatch& batch,
        const kit2d::Rect& area,
        const ComputedLayout& layout
    ) const {
        const float x = static_cast<float>(area.x);
        const float y = static_cast<float>(area.y);
        const float w = static_cast<float>(area.width);
        const float h = static_cast<float>(area.height);

        const bool paneFocused = (ctrl.focusPane() == FocusPane::FileList);
        atlas.drawRect(batch, x, y, w, h, uiTheme.panelBg);
        atlas.drawBorder(
            batch, x, y, w, h, paneFocused ? 2.0f : 1.0f,
            paneFocused ? uiTheme.panelBorderFocused : uiTheme.panelBorder
        );

        // Subheader bar inside file panel
        atlas.drawRect(batch, x + 2.0f, y + 2.0f, w - 4.0f, 36.0f, uiTheme.headerBg);
        const std::string listHeading = ctrl.isAtSourcesRoot()
            ? "STORAGE SOURCES (" + std::to_string(ctrl.rows().size()) + ")"
            : ctrl.currentMountLabel() + "  (" + std::to_string(ctrl.rows().size()) + " items)";
        atlas.drawText(
            batch, listHeading, x + 14.0f, y + (uiTheme.textScale > 0 ? 6.0f : 13.0f), fontScale(layout.phone ? 1.8f : 2.0f),
            uiTheme.textSecondary, w - (layout.phone ? 130.0f : 180.0f)
        );

        if (ctrl.isSelectMode()) {
            const std::string selHint = layout.phone ? "TAP TO SELECT" : "CLICK ITEMS TO TOGGLE";
            const float shw = atlas.measureTextWidth(selHint, fontScale(layout.phone ? 1.6f : 2.0f));
            atlas.drawText(
                batch, selHint, x + w - shw - 14.0f, y + 14.0f, fontScale(layout.phone ? 1.6f : 2.0f), uiTheme.success
            );
        }

        const float listTop = y + 42.0f;
        const float rowH = layout.rowH;
        const int total = static_cast<int>(ctrl.rows().size());

        if (total == 0) {
            const std::string emptyMsg = ctrl.isAtSourcesRoot()
                ? "No mounts configured"
                : (layout.phone
                    ? "Empty folder  (Tap PASTE below or Back)"
                    : "Empty directory  (Press RIGHT for Paste / Actions)");
            atlas.drawText(batch, emptyMsg, x + 20.0f, listTop + 28.0f, fontScale(2.0f), uiTheme.textMuted, w - 40.0f);
            return;
        }

        const float pulse = 0.5f + 0.5f * std::sin(pulseTime * 5.0f);
        const int start = ctrl.scrollOffset();
        const int visible = ctrl.visibleRowCount();
        const int end = std::min(total, start + visible);
        const float scrollbarReserve = total > visible ? 14.0f : 4.0f;

        for (int i = start; i < end; ++i) {
            const auto& row = ctrl.rows()[static_cast<std::size_t>(i)];
            const float ry = listTop + static_cast<float>(i - start) * rowH;
            const bool isFocused = (i == ctrl.focusedRowIndex());
            const bool isHolding = touchState.active && !touchState.dragging && !touchState.longPressFired &&
                touchState.pressedRowIndex == i;
            const bool isSelected = row.selectable && ctrl.isUriSelected(row.uri);
            const bool isCut = row.selectable && ctrl.isUriInCutClipboard(row.uri);

            kit2d::Color bg = ((i % 2) == 0) ? uiTheme.rowIdle : uiTheme.rowAlt;
            if (row.kind == BrowserRow::Kind::SelectCurrentDirectory) {
                bg = (isFocused && paneFocused) ? uiTheme.rowSelectedFocused : uiTheme.rowSelected;
            } else if (isSelected && isFocused && paneFocused)
                bg = uiTheme.rowSelectedFocused;
            else if (isSelected)
                bg = uiTheme.rowSelected;
            else if (isHolding)
                bg = uiTheme.rowFocused;
            else if (isFocused && paneFocused && !layout.phone)
                bg = uiTheme.rowFocused;
            else if (isFocused)
                bg = lerpColor(uiTheme.rowIdle, uiTheme.rowFocused, layout.phone ? 0.30f : 0.45f);

            const float rowW = w - 12.0f - scrollbarReserve;
            atlas.drawRect(batch, x + 6.0f, ry + 2.0f, rowW, rowH - 4.0f, bg);

            if (isFocused && (!layout.phone || isHolding)) {
                const kit2d::Color edge = paneFocused
                    ? lerpColor(uiTheme.accent, uiTheme.textPrimary, pulse * 0.35f)
                    : uiTheme.panelBorder;
                atlas.drawRect(batch, x + 6.0f, ry + 2.0f, 5.0f, rowH - 4.0f, edge);
                if (paneFocused) {
                    atlas.drawBorder(batch, x + 6.0f, ry + 2.0f, rowW, rowH - 4.0f, 2.0f, edge);
                }
            }

            // Visual long-press hold progress bar along bottom edge of pressed row
            if (isHolding && touchState.holdTimer > 0.08f) {
                const float frac = std::clamp(
                    (touchState.holdTimer - 0.08f) / std::max(0.05f, longPressSeconds - 0.08f),
                    0.0f,
                    1.0f
                );
                atlas.drawRect(batch, x + 6.0f, ry + rowH - 6.0f, rowW * frac, 4.0f, uiTheme.accent);
            }

            float cursorX = x + (layout.phone ? 16.0f : 22.0f);

            // Multi-select checkbox when in Select mode (or when item is selected)
            if ((ctrl.isSelectMode() || isSelected) && row.selectable) {
                atlas.drawIcon(
                    batch, isSelected ? Icon::CheckFilled : Icon::CheckEmpty,
                    cursorX, ry + (rowH - 22.0f) * 0.5f, 22.0f,
                    isSelected ? uiTheme.success : uiTheme.textSecondary
                );
                cursorX += 32.0f;
            }

            // Row icon
            Icon icon = Icon::File;
            kit2d::Color iconCol = uiTheme.textSecondary;
            if (row.kind == BrowserRow::Kind::FavouriteFolder) {
                icon = Icon::Star;
                iconCol = uiTheme.accentWarm;
            } else if (row.kind == BrowserRow::Kind::MountRoot ||
                       row.kind == BrowserRow::Kind::DiscoveredServer) {
                icon = Icon::Server;
                iconCol = protocolColor(row.protocol);
            } else if (row.kind == BrowserRow::Kind::ScanNetworkAction) {
                icon = Icon::Server;
                iconCol = uiTheme.accentWarm;
            } else if (row.kind == BrowserRow::Kind::AddSourceAction) {
                icon = Icon::Plus;
                iconCol = uiTheme.accent;
            } else if (row.kind == BrowserRow::Kind::SelectCurrentDirectory) {
                icon = Icon::CheckFilled;
                iconCol = uiTheme.success;
            } else if (row.kind == BrowserRow::Kind::ParentLink) {
                icon = Icon::ParentUp;
                iconCol = uiTheme.accent;
            } else if (row.entry.isDirectory()) {
                icon = Icon::Folder;
                iconCol = uiTheme.accentWarm;
            } else if (row.kind == BrowserRow::Kind::Entry &&
                       isSupportedArchiveName(row.entry.name.empty() ? row.label : row.entry.name)) {
                icon = Icon::Archive;
                iconCol = uiTheme.accent;
            }
            if (isCut)
                iconCol = uiTheme.rowCutTint;

            atlas.drawIcon(batch, icon, cursorX, ry + (rowH - 24.0f) * 0.5f, 24.0f, iconCol);
            cursorX += 34.0f;

            // Row primary label
            const kit2d::Color labelCol = isCut ? uiTheme.rowCutTint
                : (row.kind == BrowserRow::Kind::SelectCurrentDirectory) ? uiTheme.success
                : (row.kind == BrowserRow::Kind::FavouriteFolder)        ? (isFocused ? uiTheme.textPrimary : uiTheme.accentWarm)
                : (row.kind == BrowserRow::Kind::ScanNetworkAction)      ? uiTheme.accentWarm
                : (row.kind == BrowserRow::Kind::AddSourceAction)        ? uiTheme.accent
                : (isFocused || layout.phone)   ? uiTheme.textPrimary
                                                : uiTheme.textSecondary;
            const float rightMetaW = layout.phone
                ? ((row.kind == BrowserRow::Kind::FavouriteFolder ||
                    row.kind == BrowserRow::Kind::MountRoot ||
                    row.kind == BrowserRow::Kind::DiscoveredServer) ? 130.0f : 96.0f)
                : ((row.kind == BrowserRow::Kind::FavouriteFolder ||
                    row.kind == BrowserRow::Kind::MountRoot ||
                    row.kind == BrowserRow::Kind::DiscoveredServer) ? 310.0f : 190.0f);
            std::string displayLabel = row.label;
            if (!layout.phone && row.kind == BrowserRow::Kind::DiscoveredServer && row.discoveredServer.has_value()) {
                const std::string addr = row.discoveredServer->displayAddress();
                if (!addr.empty() && addr != row.label) {
                    displayLabel += "  (" + addr + ")";
                }
            }
            atlas.drawText(
                batch, displayLabel, cursorX, ry + (rowH - 7.0f * fontScale(2.0f)) * 0.5f, fontScale(2.0f), labelCol,
                std::max(80.0f, (x + w - scrollbarReserve - rightMetaW) - cursorX)
            );

            // Right metadata column (size / DIR / protocol badge / FAV / LAN / SAVED)
            if (row.kind == BrowserRow::Kind::FavouriteFolder ||
                row.kind == BrowserRow::Kind::MountRoot ||
                row.kind == BrowserRow::Kind::DiscoveredServer) {
                float rightEdge = x + w - scrollbarReserve - 16.0f;

                const std::string badge(protocolBadge(row.protocol));
                const float bwTag = atlas.measureTextWidth(badge, fontScale(1.8f)) + 14.0f;
                rightEdge -= bwTag;
                const float badgeY = ry + (rowH - 24.0f) * 0.5f;
                atlas.drawRect(batch, rightEdge, badgeY, bwTag, 24.0f, protocolColor(row.protocol));
                atlas.drawText(batch, badge, rightEdge + 7.0f, badgeY + 6.0f, fontScale(1.8f), uiTheme.background);
                rightEdge -= 8.0f;

                if (!layout.phone) {
                    if (row.kind == BrowserRow::Kind::FavouriteFolder) {
                        const std::string favTag = "FAV";
                        const float fwTag = atlas.measureTextWidth(favTag, fontScale(1.8f)) + 14.0f;
                        rightEdge -= fwTag;
                        atlas.drawRect(batch, rightEdge, badgeY, fwTag, 24.0f, uiTheme.accentWarm);
                        atlas.drawText(batch, favTag, rightEdge + 7.0f, badgeY + 6.0f, fontScale(1.8f), uiTheme.background);
                        rightEdge -= 8.0f;
                    } else if (row.kind == BrowserRow::Kind::DiscoveredServer) {
                        const std::string lanTag = "LAN";
                        const float lwTag = atlas.measureTextWidth(lanTag, fontScale(1.8f)) + 14.0f;
                        rightEdge -= lwTag;
                        atlas.drawRect(batch, rightEdge, badgeY, lwTag, 24.0f, uiTheme.accentWarm);
                        atlas.drawText(batch, lanTag, rightEdge + 7.0f, badgeY + 6.0f, fontScale(1.8f), uiTheme.background);
                        rightEdge -= 8.0f;
                    }

                    if (row.hasSavedCredentials) {
                        const std::string savedTag = "SAVED";
                        const float swTag = atlas.measureTextWidth(savedTag, fontScale(1.8f)) + 14.0f;
                        rightEdge -= swTag;
                        atlas.drawRect(batch, rightEdge, badgeY, swTag, 24.0f, uiTheme.success);
                        atlas.drawText(batch, savedTag, rightEdge + 7.0f, badgeY + 6.0f, fontScale(1.8f), uiTheme.background);
                    }
                }
            } else if (row.kind == BrowserRow::Kind::ScanNetworkAction) {
                const std::string badge = ctrl.fileSystem().discovery().isScanning() ? "SCANNING" : "SCAN LAN";
                const float bwTag = atlas.measureTextWidth(badge, fontScale(1.8f)) + 14.0f;
                const float tagX = x + w - scrollbarReserve - bwTag - 16.0f;
                const float badgeY = ry + (rowH - 24.0f) * 0.5f;
                atlas.drawRect(batch, tagX, badgeY, bwTag, 24.0f, uiTheme.accentWarm);
                atlas.drawText(batch, badge, tagX + 7.0f, badgeY + 6.0f, fontScale(1.8f), uiTheme.background);
            } else if (row.kind == BrowserRow::Kind::AddSourceAction) {
                const std::string badge = "ADD";
                const float bwTag = atlas.measureTextWidth(badge, fontScale(1.8f)) + 14.0f;
                const float tagX = x + w - scrollbarReserve - bwTag - 16.0f;
                const float badgeY = ry + (rowH - 24.0f) * 0.5f;
                atlas.drawRect(batch, tagX, badgeY, bwTag, 24.0f, uiTheme.accent);
                atlas.drawText(batch, badge, tagX + 7.0f, badgeY + 6.0f, fontScale(1.8f), uiTheme.background);
            } else if (row.kind == BrowserRow::Kind::SelectCurrentDirectory) {
                const std::string badge = "SET FOLDER";
                const float bwTag = atlas.measureTextWidth(badge, fontScale(1.8f)) + 14.0f;
                const float tagX = x + w - scrollbarReserve - bwTag - 16.0f;
                const float badgeY = ry + (rowH - 24.0f) * 0.5f;
                atlas.drawRect(batch, tagX, badgeY, bwTag, 24.0f, uiTheme.success);
                atlas.drawText(batch, badge, tagX + 7.0f, badgeY + 6.0f, fontScale(1.8f), uiTheme.background);
            } else if (row.kind == BrowserRow::Kind::Entry) {
                std::string meta = row.entry.isDirectory() ? "DIR" : formatFileSize(row.entry.size);
                if (isCut)
                    meta = "[CUT] " + meta;
                const float scaleMeta = fontScale(layout.phone ? 1.8f : 2.0f);
                const float mw = atlas.measureTextWidth(meta, fontScale(scaleMeta));
                const float metaX = x + w - scrollbarReserve - mw - 18.0f;
                atlas.drawText(
                    batch, meta, metaX,
                    ry + (rowH - 7.0f * scaleMeta) * 0.5f, fontScale(scaleMeta),
                    isCut ? uiTheme.rowCutTint : uiTheme.textMuted
                );
                if (row.isFavourite) {
                    atlas.drawIcon(
                        batch, Icon::Star, metaX - 26.0f,
                        ry + (rowH - 20.0f) * 0.5f, 20.0f, uiTheme.accentWarm
                    );
                }
            } else if (row.kind == BrowserRow::Kind::ParentLink) {
                const float mw = atlas.measureTextWidth("UP", fontScale(2.0f));
                atlas.drawText(
                    batch, "UP", x + w - scrollbarReserve - mw - 18.0f,
                    ry + (rowH - 7.0f * fontScale(2.0f)) * 0.5f, fontScale(2.0f), uiTheme.textMuted
                );
            }
        }

        // Scrollbar track & thumb when list scrolls
        if (total > visible) {
            const float trackX = x + w - 12.0f;
            const float trackY = listTop + 4.0f;
            const float trackH = static_cast<float>(visible) * rowH - 8.0f;
            atlas.drawRect(batch, trackX, trackY, 6.0f, trackH, uiTheme.headerBg);
            const float thumbH = std::max(28.0f, trackH * (static_cast<float>(visible) / static_cast<float>(total)));
            const float ratio = static_cast<float>(start) / static_cast<float>(std::max(1, total - visible));
            const float thumbY = trackY + ratio * (trackH - thumbH);
            atlas.drawRect(batch, trackX, thumbY, 6.0f, thumbH, uiTheme.accent);
        }
    }

    void BrowserView::renderActionsRail(kit2d::SpriteBatch& batch, const kit2d::Rect& area) const {
        const float x = static_cast<float>(area.x);
        const float y = static_cast<float>(area.y);
        const float w = static_cast<float>(area.width);
        const float h = static_cast<float>(area.height);

        const bool railFocused = (ctrl.focusPane() == FocusPane::ActionsRail);
        atlas.drawRect(batch, x, y, w, h, uiTheme.panelBg);
        atlas.drawBorder(
            batch, x, y, w, h, railFocused ? 2.0f : 1.0f,
            railFocused ? uiTheme.panelBorderFocused : uiTheme.panelBorder
        );

        atlas.drawRect(batch, x + 2.0f, y + 2.0f, w - 4.0f, 36.0f, uiTheme.headerBg);
        atlas.drawText(
            batch, "ACTIONS", x + 16.0f, y + (uiTheme.textScale > 0 ? 6.0f : 13.0f), fontScale(2.0f),
            railFocused ? uiTheme.accent : uiTheme.textSecondary
        );
        atlas.drawIcon(
            batch, Icon::ChevronRight, x + w - 28.0f, y + 10.0f, 18.0f,
            railFocused ? uiTheme.accent : uiTheme.textMuted
        );

        const auto actions = ctrl.visibleActions();
        const bool compact = actions.size() > 6;
        const float btnStartY = y + 48.0f;
        const float btnH = compact ? 40.0f : 48.0f;
        const float btnGap = compact ? 5.0f : 8.0f;
        const bool favSaved = ctrl.isFavouriteTargetSaved();

        for (int i = 0; i < static_cast<int>(actions.size()); ++i) {
            const auto kind = actions[static_cast<std::size_t>(i)];
            const bool focused = railFocused && (ctrl.focusedAction() == kind);
            const bool enabled = ctrl.isActionEnabled(kind);
            const bool activeToggle = (kind == ActionKind::Select && ctrl.isSelectMode()) ||
                (kind == ActionKind::Favourite && favSaved);

            const float bx = x + 16.0f;
            const float by = btnStartY + static_cast<float>(i) * (btnH + btnGap);
            const float bw = w - 32.0f;

            kit2d::Color bg = uiTheme.actionIdle;
            if (!enabled)
                bg = uiTheme.actionDisabled;
            else if (focused)
                bg = uiTheme.actionFocused;
            else if (activeToggle)
                bg = uiTheme.actionActive;

            const kit2d::Color activeCol = (kind == ActionKind::Favourite) ? uiTheme.accentWarm : uiTheme.success;
            atlas.drawRect(batch, bx, by, bw, btnH, bg);
            atlas.drawBorder(
                batch, bx, by, bw, btnH, focused ? 2.0f : 1.0f,
                focused      ? uiTheme.accent
                : activeToggle ? activeCol
                               : uiTheme.panelBorder
            );

            const kit2d::Color fg = !enabled ? uiTheme.textDisabled
                : focused                    ? uiTheme.textPrimary
                : activeToggle               ? activeCol
                                             : uiTheme.textSecondary;

            const float iconSize = compact ? 20.0f : 22.0f;
            atlas.drawIcon(batch, iconForAction(kind), bx + 14.0f, by + (btnH - iconSize) * 0.5f, iconSize, fg);

            std::string label(ctrl.actionText(kind));
            if (kind == ActionKind::Select && ctrl.isSelectMode())
                label = "Select [ON]";
            else if (kind == ActionKind::Paste && !ctrl.clipboard().empty())
                label = "Paste (" + std::to_string(ctrl.clipboard().items.size()) + ")";
            else if (kind == ActionKind::Favourite)
                label = favSaved ? "Unfavourite" : "Favourite";

            const float textScale = fontScale(compact ? 1.85f : 2.0f);
            atlas.drawText(
                batch, label, bx + 44.0f, by + (btnH - 7.0f * textScale) * 0.5f, fontScale(textScale), fg, bw - 52.0f
            );
        }

        // Context target preview box at bottom of Actions Rail (Extract / Favourite / Copy Path / Paste target)
        const float infoY = btnStartY + static_cast<float>(actions.size()) * (btnH + btnGap) + 8.0f;
        if (infoY + (uiTheme.textScale > 0 ? 132.0f : 76.0f) < y + h) {
            atlas.drawRect(batch, x + 16.0f, infoY, w - 32.0f, y + h - infoY - 14.0f, uiTheme.inputBg);
            atlas.drawBorder(batch, x + 16.0f, infoY, w - 32.0f, y + h - infoY - 14.0f, 1.0f, uiTheme.panelBorder);

            if (railFocused && ctrl.focusedAction() == ActionKind::Extract) {
                atlas.drawText(batch, "EXTRACT HERE", x + 26.0f, infoY + 12.0f, fontScale(1.5f), uiTheme.accent);
                atlas.drawText(batch, "Current folder:", x + 26.0f, infoY + (uiTheme.textScale > 0 ? 46.0f : 32.0f), fontScale(1.5f), uiTheme.textMuted);
                const std::string dirName = ctrl.currentDirectory().filename().empty()
                    ? "/"
                    : ctrl.currentDirectory().filename();
                atlas.drawText(batch, dirName, x + 26.0f, infoY + (uiTheme.textScale > 0 ? 80.0f : 52.0f), fontScale(1.8f), uiTheme.textPrimary, w - 52.0f);
            } else if (railFocused && ctrl.focusedAction() == ActionKind::ExtractAutoSubfolder) {
                atlas.drawText(batch, "AUTO SUBFOLDER", x + 26.0f, infoY + 12.0f, fontScale(1.5f), uiTheme.accent);
                atlas.drawText(batch, "Smart folder:", x + 26.0f, infoY + (uiTheme.textScale > 0 ? 46.0f : 32.0f), fontScale(1.5f), uiTheme.textMuted);
                std::string stem = "archive/";
                if (const auto* row = ctrl.focusedRow(); row != nullptr) {
                    stem = archiveStemName(row->entry.name.empty() ? row->label : row->entry.name) + "/";
                }
                atlas.drawText(batch, stem, x + 26.0f, infoY + (uiTheme.textScale > 0 ? 80.0f : 52.0f), fontScale(1.8f), uiTheme.textPrimary, w - 52.0f);
            } else if (railFocused && ctrl.focusedAction() == ActionKind::OpenWith) {
                atlas.drawText(batch, "OPEN WITH APP", x + 26.0f, infoY + 12.0f, fontScale(1.5f), uiTheme.accent);
                atlas.drawText(batch, "Choose app for:", x + 26.0f, infoY + (uiTheme.textScale > 0 ? 46.0f : 32.0f), fontScale(1.5f), uiTheme.textMuted);
                if (const auto* row = ctrl.focusedRow(); row != nullptr) {
                    atlas.drawText(batch, row->label, x + 26.0f, infoY + (uiTheme.textScale > 0 ? 80.0f : 52.0f), fontScale(1.8f), uiTheme.textPrimary, w - 52.0f);
                }
            } else if (railFocused && ctrl.focusedAction() == ActionKind::Favourite) {
                atlas.drawText(
                    batch, favSaved ? "REMOVE FAVOURITE" : "ADD TO PAGE 1",
                    x + 26.0f, infoY + 12.0f, fontScale(1.5f), uiTheme.accentWarm
                );
                if (auto target = ctrl.previewFavouriteTarget(); target.has_value()) {
                    atlas.drawText(
                        batch, "Folder:", x + 26.0f, infoY + (uiTheme.textScale > 0 ? 46.0f : 32.0f), fontScale(1.5f), uiTheme.textMuted
                    );
                    const std::string name = target->filename().empty()
                        ? target->displayString()
                        : target->filename();
                    atlas.drawText(
                        batch, name, x + 26.0f, infoY + (uiTheme.textScale > 0 ? 80.0f : 52.0f), fontScale(2.0f), uiTheme.textPrimary, w - 52.0f
                    );
                }
            } else if (railFocused && ctrl.focusedAction() == ActionKind::CopyPath) {
                atlas.drawText(batch, "COPY PATH", x + 26.0f, infoY + 12.0f, fontScale(1.5f), uiTheme.accent);
                if (auto target = ctrl.previewCopyPathTarget(); target.has_value()) {
                    atlas.drawText(
                        batch, "Selected path:", x + 26.0f, infoY + (uiTheme.textScale > 0 ? 46.0f : 32.0f), fontScale(1.5f), uiTheme.textMuted
                    );
                    atlas.drawText(
                        batch, *target, x + 26.0f, infoY + (uiTheme.textScale > 0 ? 80.0f : 52.0f), fontScale(1.6f), uiTheme.textPrimary, w - 52.0f
                    );
                }
            } else {
                atlas.drawText(batch, "PASTE TARGET", x + 26.0f, infoY + 12.0f, fontScale(1.5f), uiTheme.textMuted);

                if (auto target = ctrl.previewPasteDestination(); target.has_value()) {
                    const bool overDir = ctrl.focusedRow() &&
                        ctrl.focusedRow()->kind == BrowserRow::Kind::Entry &&
                        ctrl.focusedRow()->entry.isDirectory();
                    atlas.drawText(
                        batch, overDir ? "Inside folder:" : "Current folder:",
                        x + 26.0f, infoY + (uiTheme.textScale > 0 ? 46.0f : 32.0f), fontScale(1.5f), uiTheme.accent
                    );
                    atlas.drawText(
                        batch, target->filename().empty() ? "/" : target->filename(),
                        x + 26.0f, infoY + (uiTheme.textScale > 0 ? 80.0f : 52.0f), fontScale(2.0f), uiTheme.textPrimary, w - 52.0f
                    );
                }
            }
        }
    }

    void BrowserView::renderPhoneActionBar(kit2d::SpriteBatch& batch, const kit2d::Rect& area) const {
        const float x = static_cast<float>(area.x);
        const float y = static_cast<float>(area.y);
        const float w = static_cast<float>(area.width);
        const float h = static_cast<float>(area.height);
        const float pad = std::min(uiTheme.padding, 12.0f);

        atlas.drawRect(batch, x, y, w, h, uiTheme.panelBg);
        atlas.drawRect(batch, x, y, w, 2.0f, uiTheme.panelBorder);

        const float btnW = (w - pad * 3.0f) * 0.5f;
        const float leftX = x + pad;
        const float rightX = x + pad * 2.0f + btnW;
        const float btnY = y + 7.0f;
        constexpr float btnH = 44.0f;

        if (ctrl.isSelectMode()) {
            const std::string actLabel = "ACTIONS (" + std::to_string(ctrl.selectedCount()) + ")";
            atlas.drawRect(batch, leftX, btnY, btnW, btnH, uiTheme.actionFocused);
            atlas.drawBorder(batch, leftX, btnY, btnW, btnH, 1.5f, uiTheme.accent);
            const float lw = atlas.measureTextWidth(actLabel, fontScale(2.0f));
            atlas.drawText(batch, actLabel, leftX + (btnW - lw) * 0.5f, btnY + 15.0f, fontScale(2.0f), uiTheme.textPrimary);

            const std::string doneLabel = "EXIT SELECT";
            atlas.drawRect(batch, rightX, btnY, btnW, btnH, uiTheme.actionIdle);
            atlas.drawBorder(batch, rightX, btnY, btnW, btnH, 1.5f, uiTheme.panelBorder);
            const float rw = atlas.measureTextWidth(doneLabel, fontScale(2.0f));
            atlas.drawText(batch, doneLabel, rightX + (btnW - rw) * 0.5f, btnY + 15.0f, fontScale(2.0f), uiTheme.textSecondary);
        } else if (!ctrl.clipboard().empty()) {
            const bool isCut = ctrl.clipboard().mode == ClipboardMode::Cut;
            const std::string pasteLabel = (isCut ? "MOVE HERE (" : "PASTE HERE (") +
                std::to_string(ctrl.clipboard().items.size()) + ")";
            atlas.drawRect(batch, leftX, btnY, btnW, btnH, uiTheme.actionActive);
            atlas.drawBorder(batch, leftX, btnY, btnW, btnH, 1.5f, isCut ? uiTheme.accentWarm : uiTheme.success);
            const float lw = atlas.measureTextWidth(pasteLabel, fontScale(2.0f));
            atlas.drawText(batch, pasteLabel, leftX + (btnW - lw) * 0.5f, btnY + 15.0f, fontScale(2.0f), uiTheme.textPrimary);

            const std::string clrLabel = "CLEAR";
            atlas.drawRect(batch, rightX, btnY, btnW, btnH, uiTheme.actionIdle);
            atlas.drawBorder(batch, rightX, btnY, btnW, btnH, 1.5f, uiTheme.panelBorder);
            const float rw = atlas.measureTextWidth(clrLabel, fontScale(2.0f));
            atlas.drawText(batch, clrLabel, rightX + (btnW - rw) * 0.5f, btnY + 15.0f, fontScale(2.0f), uiTheme.textSecondary);
        }
    }

    void BrowserView::renderFooter(
        kit2d::SpriteBatch& batch,
        const kit2d::Rect& area,
        const ComputedLayout& layout
    ) const {
        const float x = static_cast<float>(area.x);
        const float y = static_cast<float>(area.y);
        const float w = static_cast<float>(area.width);
        const float h = static_cast<float>(area.height);

        atlas.drawRect(batch, x, y, w, h, uiTheme.headerBg);
        atlas.drawRect(batch, x, y, w, 2.0f, uiTheme.panelBorder);

        const float pad = layout.pad;
        const float scale = fontScale(layout.phone ? 1.8f : 2.0f);
        const float textY = y + (h - 7.0f * scale) * 0.5f;
        if (ctrl.toast()) {
            kit2d::Color col = uiTheme.textPrimary;
            switch (ctrl.toast()->severity) {
                case StatusToast::Severity::Success: col = uiTheme.success; break;
                case StatusToast::Severity::Warning: col = uiTheme.accentWarm; break;
                case StatusToast::Severity::Error: col = uiTheme.danger; break;
                case StatusToast::Severity::Info: col = uiTheme.accent; break;
            }
            atlas.drawText(batch, ctrl.toast()->text, x + pad, textY, fontScale(scale), col, w - pad * 2.0f);
            return;
        }

        const char* legend = layout.phone
            ? (ctrl.isSelectMode()
                ? "Tap items to select  |  Tap ACTIONS below"
                : "Tap to open  |  Hold item for Actions  |  Drag to scroll")
            : (ctrl.focusPane() == FocusPane::ActionsRail)
                ? "UP/DOWN/RIGHT Step Actions   |   OK Execute   |   LEFT Return to Files"
                : ctrl.isAtSourcesRoot()
                    ? "UP/DOWN Move   |   OK Open Source / Add Source   |   BACK Close"
                    : ctrl.isSelectMode()
                        ? "UP/DOWN Move   |   OK Toggle Select   |   RIGHT Actions   |   BACK Exit Select"
                        : (ctrl.mode() == BrowserMode::SelectDirectory)
                            ? "UP/DOWN Move   |   OK Set Folder / Enter Dir   |   RIGHT Actions   |   BACK Up"
                            : "UP/DOWN Move   |   OK Open   |   RIGHT Actions   |   BACK Up";
        atlas.drawText(batch, legend, x + pad, textY, fontScale(scale), uiTheme.textSecondary, w - pad * 2.0f);
    }

    void BrowserView::renderContextMenuModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const {
        const auto& menu = *ctrl.contextMenu();
        const float bx = static_cast<float>(bounds.x);
        const float by = static_cast<float>(bounds.y);
        const float bw = static_cast<float>(bounds.width);
        const float bh = static_cast<float>(bounds.height);

        atlas.drawRect(batch, bx, by, bw, bh, uiTheme.modalScrim);

        const float mw = std::min(560.0f, bw - 32.0f);
        const bool compact = menu.items.size() > 6;
        const float headerPart = compact ? 80.0f : 88.0f;
        const float itemH = compact ? 44.0f : 50.0f;
        const float itemGap = compact ? 6.0f : 8.0f;
        const float cancelH = compact ? 44.0f : 48.0f;
        constexpr float bottomPad = 18.0f;
        const float mh = std::min(
            bh - 32.0f,
            headerPart + static_cast<float>(menu.items.size()) * (itemH + itemGap) + 8.0f + cancelH + bottomPad
        );
        const float mx = bx + (bw - mw) * 0.5f;
        const float my = by + bh - mh - 16.0f;

        atlas.drawRect(batch, mx, my, mw, mh, uiTheme.modalBg);
        atlas.drawBorder(batch, mx, my, mw, mh, 2.0f, uiTheme.accent);

        // Mobile bottom-sheet handle pill
        atlas.drawRect(batch, mx + (mw - 56.0f) * 0.5f, my + 10.0f, 56.0f, 4.0f, uiTheme.panelBorder);

        atlas.drawText(batch, menu.title, mx + 22.0f, my + 24.0f, fontScale(2.2f), uiTheme.textPrimary, mw - 44.0f);
        if (!menu.subtitle.empty()) {
            atlas.drawText(batch, menu.subtitle, mx + 22.0f, my + (compact ? 52.0f : 56.0f), fontScale(1.7f), uiTheme.textSecondary, mw - 44.0f);
        }

        const float textScale = fontScale(compact ? 1.85f : 2.0f);
        for (int i = 0; i < static_cast<int>(menu.items.size()); ++i) {
            const auto& item = menu.items[static_cast<std::size_t>(i)];
            const bool focused = (i == menu.selectedIndex);
            const float iy = my + headerPart + static_cast<float>(i) * (itemH + itemGap);

            const kit2d::Color bg = focused ? uiTheme.actionFocused
                : item.activeToggle         ? uiTheme.actionActive
                                            : uiTheme.actionIdle;
            const kit2d::Color activeCol = (item.action == ActionKind::Favourite)
                ? uiTheme.accentWarm
                : uiTheme.success;
            atlas.drawRect(batch, mx + 18.0f, iy, mw - 36.0f, itemH, bg);
            atlas.drawBorder(
                batch, mx + 18.0f, iy, mw - 36.0f, itemH, focused ? 2.0f : 1.0f,
                focused ? uiTheme.accent : (item.activeToggle ? activeCol : uiTheme.panelBorder)
            );
            const kit2d::Color fg = focused ? uiTheme.textPrimary
                : item.activeToggle         ? activeCol
                                            : uiTheme.textPrimary;
            atlas.drawIcon(batch, iconForAction(item.action), mx + 34.0f, iy + (itemH - 22.0f) * 0.5f, 22.0f, fg);
            atlas.drawText(
                batch, item.label, mx + 68.0f, iy + (itemH - 7.0f * textScale) * 0.5f, fontScale(textScale), fg, mw - 104.0f
            );
        }

        const float cancelY = my + headerPart + static_cast<float>(menu.items.size()) * (itemH + itemGap) + 8.0f;
        atlas.drawRect(batch, mx + 18.0f, cancelY, mw - 36.0f, cancelH, uiTheme.inputBg);
        atlas.drawBorder(batch, mx + 18.0f, cancelY, mw - 36.0f, cancelH, 1.0f, uiTheme.panelBorder);
        const float cw = atlas.measureTextWidth("CANCEL", fontScale(2.0f));
        atlas.drawText(batch, "CANCEL", mx + (mw - cw) * 0.5f, cancelY + (cancelH - 14.0f) * 0.5f, fontScale(2.0f), uiTheme.textSecondary);
    }

    void BrowserView::renderConflictModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const {
        const auto& dlg = *ctrl.conflictDialog();
        const float bx = static_cast<float>(bounds.x);
        const float by = static_cast<float>(bounds.y);
        const float bw = static_cast<float>(bounds.width);
        const float bh = static_cast<float>(bounds.height);

        atlas.drawRect(batch, bx, by, bw, bh, uiTheme.modalScrim);

        const float mw = std::min(700.0f, bw - 48.0f);
        const float mh = 152.0f + static_cast<float>(dlg.choices.size()) * 58.0f;
        const float mx = bx + (bw - mw) * 0.5f;
        const float my = by + (bh - mh) * 0.5f;

        atlas.drawRect(batch, mx, my, mw, mh, uiTheme.modalBg);
        atlas.drawBorder(batch, mx, my, mw, mh, 2.0f, uiTheme.accentWarm);

        atlas.drawText(batch, "PASTE CONFLICT DETECTED", mx + 24.0f, my + 20.0f, fontScale(2.5f), uiTheme.accentWarm);
        const std::string summary = std::to_string(dlg.conflicts.size()) +
            " item(s) already exist in " + dlg.destinationDirectory.displayString();
        atlas.drawText(batch, summary, mx + 24.0f, my + 56.0f, fontScale(2.0f), uiTheme.textPrimary, mw - 48.0f);

        if (!dlg.conflicts.empty()) {
            atlas.drawText(
                batch, "First conflict: " + dlg.conflicts.front().name,
                mx + 24.0f, my + 84.0f, fontScale(1.8f), uiTheme.textSecondary, mw - 48.0f
            );
        }

        for (int i = 0; i < static_cast<int>(dlg.choices.size()); ++i) {
            const auto& choice = dlg.choices[static_cast<std::size_t>(i)];
            const bool focused = (i == dlg.selectedIndex);
            const float cy = my + 122.0f + static_cast<float>(i) * 58.0f;
            atlas.drawRect(
                batch, mx + 24.0f, cy, mw - 48.0f, 48.0f,
                focused ? uiTheme.actionFocused : uiTheme.actionIdle
            );
            atlas.drawBorder(
                batch, mx + 24.0f, cy, mw - 48.0f, 48.0f, focused ? 2.0f : 1.0f,
                focused ? uiTheme.accent : uiTheme.panelBorder
            );
            atlas.drawText(
                batch, choice.label, mx + 38.0f, cy + 8.0f, fontScale(2.0f),
                focused ? uiTheme.textPrimary : uiTheme.textSecondary
            );
            atlas.drawText(
                batch, choice.description, mx + 38.0f, cy + 28.0f, fontScale(1.5f), uiTheme.textMuted, mw - 84.0f
            );
        }
    }

    void BrowserView::renderCredentialsModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const {
        const auto& dlg = *ctrl.credentialsDialog();
        const float bx = static_cast<float>(bounds.x);
        const float by = static_cast<float>(bounds.y);
        const float bw = static_cast<float>(bounds.width);
        const float bh = static_cast<float>(bounds.height);

        atlas.drawRect(batch, bx, by, bw, bh, uiTheme.modalScrim);

        const float mw = std::min(uiTheme.textScale > 0 ? 1080.0f : 740.0f, bw - 36.0f);
        float baseH = 292.0f;
        if (dlg.showDomain) baseH += 54.0f;
        if (dlg.showSaveCredentials) baseH += 46.0f;
        const float mh = dlg.oskOpen ? (baseH + 220.0f) : baseH;
        const float mx = bx + (bw - mw) * 0.5f;
        const float my = std::max(by + 12.0f, by + (bh - mh) * 0.5f);
        const float labelW = std::min(uiTheme.textScale > 0 ? 260.0f : 146.0f, mw * 0.30f);

        atlas.drawRect(batch, mx, my, mw, mh, uiTheme.modalBg);
        atlas.drawBorder(batch, mx, my, mw, mh, 2.0f, uiTheme.accent);

        atlas.drawIcon(batch, Icon::Lock, mx + 24.0f, my + 18.0f, 24.0f, uiTheme.accent);
        atlas.drawText(batch, dlg.title, mx + 58.0f, my + 22.0f, fontScale(2.2f), uiTheme.accent, mw - 82.0f);
        atlas.drawText(batch, dlg.message, mx + 24.0f, my + 56.0f, fontScale(1.8f), uiTheme.textSecondary, mw - 48.0f);

        auto drawField = [&](float fy, const char* label, const std::string& val, bool masked,
                             CredentialsDialogState::Field field) {
            const bool focused = !dlg.oskOpen && dlg.focusedField == field;
            atlas.drawText(batch, label, mx + 24.0f, fy + 12.0f, fontScale(2.0f), uiTheme.textSecondary, labelW - 8.0f);
            const float fx = mx + 24.0f + labelW;
            const float fw = mw - 48.0f - labelW;
            atlas.drawRect(batch, fx, fy, fw, 40.0f, uiTheme.inputBg);
            atlas.drawBorder(
                batch, fx, fy, fw, 40.0f, focused ? 2.0f : 1.0f,
                focused ? uiTheme.accent : uiTheme.panelBorder
            );
            std::string display = masked ? std::string(val.size(), '*') : val;
            if (focused)
                display.push_back('_');
            atlas.drawText(batch, display, fx + 12.0f, fy + (uiTheme.textScale > 0 ? 6.0f : 13.0f), fontScale(2.0f), uiTheme.textPrimary, fw - 24.0f);
        };

        float curY = my + 94.0f;
        drawField(curY, "Username", dlg.username, false, CredentialsDialogState::Field::Username);
        curY += 54.0f;
        drawField(curY, "Password", dlg.password, true, CredentialsDialogState::Field::Password);
        curY += 54.0f;
        if (dlg.showDomain) {
            drawField(curY, "Domain", dlg.domain, false, CredentialsDialogState::Field::Domain);
            curY += 54.0f;
        }
        if (dlg.showSaveCredentials) {
            const bool focused = !dlg.oskOpen &&
                dlg.focusedField == CredentialsDialogState::Field::SaveCredentials;
            atlas.drawRect(
                batch, mx + 24.0f, curY, mw - 48.0f, 38.0f,
                focused ? uiTheme.actionFocused : uiTheme.inputBg
            );
            atlas.drawBorder(
                batch, mx + 24.0f, curY, mw - 48.0f, 38.0f, focused ? 2.0f : 1.0f,
                focused ? uiTheme.accent : (dlg.saveCredentials ? uiTheme.success : uiTheme.panelBorder)
            );
            atlas.drawIcon(
                batch, dlg.saveCredentials ? Icon::CheckFilled : Icon::CheckEmpty,
                mx + 36.0f, curY + 8.0f, 22.0f,
                dlg.saveCredentials ? uiTheme.success : uiTheme.textSecondary
            );
            atlas.drawText(
                batch,
                dlg.saveCredentials
                    ? (uiTheme.textScale > 0 ? "SAVE LOGIN [ON]" : "Save credentials for automatic reconnect  [ON]")
                    : (uiTheme.textScale > 0 ? "SAVE LOGIN [OFF]" : "Save credentials for automatic reconnect  [OFF]"),
                mx + 68.0f, curY + 12.0f, fontScale(1.8f),
                focused ? uiTheme.textPrimary : (dlg.saveCredentials ? uiTheme.success : uiTheme.textSecondary),
                mw - 104.0f
            );
            curY += 46.0f;
        }

        // Connect / Cancel buttons
        const float btnW = (mw - 68.0f) * 0.5f;
        const bool connectFocus = !dlg.oskOpen && dlg.focusedField == CredentialsDialogState::Field::Connect;
        const bool cancelFocus = !dlg.oskOpen && dlg.focusedField == CredentialsDialogState::Field::Cancel;

        atlas.drawRect(batch, mx + 24.0f, curY + 8.0f, btnW, 46.0f,
            connectFocus ? uiTheme.actionFocused : uiTheme.actionIdle);
        atlas.drawBorder(batch, mx + 24.0f, curY + 8.0f, btnW, 46.0f, connectFocus ? 2.0f : 1.0f,
            connectFocus ? uiTheme.success : uiTheme.panelBorder);
        atlas.drawText(batch, "CONNECT & RETRY", mx + 44.0f, curY + (uiTheme.textScale > 0 ? 17.0f : 23.0f), fontScale(2.0f),
            connectFocus ? uiTheme.success : uiTheme.textPrimary);

        atlas.drawRect(batch, mx + 44.0f + btnW, curY + 8.0f, btnW, 46.0f,
            cancelFocus ? uiTheme.actionFocused : uiTheme.actionIdle);
        atlas.drawBorder(batch, mx + 44.0f + btnW, curY + 8.0f, btnW, 46.0f, cancelFocus ? 2.0f : 1.0f,
            cancelFocus ? uiTheme.danger : uiTheme.panelBorder);
        atlas.drawText(batch, "CANCEL", mx + 64.0f + btnW, curY + (uiTheme.textScale > 0 ? 17.0f : 23.0f), fontScale(2.0f),
            cancelFocus ? uiTheme.danger : uiTheme.textSecondary);

        // Optional TV On-Screen Keyboard
        if (dlg.oskOpen) {
            const float oskY = curY + 72.0f;
            const auto& rows = BrowserController::oskRows(dlg.oskUpper);
            const float keyH = uiTheme.textScale > 0 ? 42.0f : 34.0f;
            constexpr float keyGap = 4.0f;

            for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
                const auto& rowStr = rows[static_cast<std::size_t>(r)];
                const float keyW = (mw - 48.0f - keyGap * static_cast<float>(rowStr.size() - 1)) /
                    static_cast<float>(rowStr.size());
                for (int c = 0; c < static_cast<int>(rowStr.size()); ++c) {
                    const bool kf = (dlg.oskRow == r && dlg.oskCol == c);
                    const float kx = mx + 24.0f + static_cast<float>(c) * (keyW + keyGap);
                    const float ky = oskY + static_cast<float>(r) * (keyH + keyGap);
                    atlas.drawRect(batch, kx, ky, keyW, keyH, kf ? uiTheme.actionFocused : uiTheme.inputBg);
                    atlas.drawBorder(batch, kx, ky, keyW, keyH, kf ? 2.0f : 1.0f,
                        kf ? uiTheme.accent : uiTheme.panelBorder);
                    std::string ch(1, rowStr[static_cast<std::size_t>(c)]);
                    atlas.drawText(batch, ch, kx + (keyW - atlas.measureTextWidth(ch, fontScale(2.0f))) * 0.5f, ky + (uiTheme.textScale > 0 ? 7.0f : 10.0f), fontScale(2.0f),
                        kf ? uiTheme.textPrimary : uiTheme.textSecondary);
                }
            }

            // Utility key row
            constexpr std::array<const char*, 4> utilLabels { "SHIFT", "SPACE", "BKSP", "DONE" };
            const int utilRow = static_cast<int>(rows.size());
            const float utilW = (mw - 48.0f - keyGap * 3.0f) / 4.0f;
            const float utilY = oskY + static_cast<float>(utilRow) * (keyH + keyGap);
            for (int c = 0; c < 4; ++c) {
                const bool kf = (dlg.oskRow == utilRow && dlg.oskCol == c);
                const float kx = mx + 24.0f + static_cast<float>(c) * (utilW + keyGap);
                atlas.drawRect(batch, kx, utilY, utilW, keyH, kf ? uiTheme.actionFocused : uiTheme.actionIdle);
                atlas.drawBorder(batch, kx, utilY, utilW, keyH, kf ? 2.0f : 1.0f,
                    kf ? uiTheme.accent : uiTheme.panelBorder);
                atlas.drawText(batch, utilLabels[static_cast<std::size_t>(c)], kx + 14.0f, utilY + 10.0f, fontScale(2.0f), kf ? uiTheme.textPrimary : uiTheme.textSecondary);
            }
        }
    }

    void BrowserView::renderBusyModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const {
        const auto& dlg = *ctrl.busyDialog();

        // Avoid flashing a spinner on instant (<80ms) local folder opens; always show immediately for copy/move.
        if (!dlg.determinate && dlg.elapsedSeconds < 0.08f) {
            return;
        }

        const float bx = static_cast<float>(bounds.x);
        const float by = static_cast<float>(bounds.y);
        const float bw = static_cast<float>(bounds.width);
        const float bh = static_cast<float>(bounds.height);

        atlas.drawRect(batch, bx, by, bw, bh, uiTheme.modalScrim);

        const float mw = std::min(680.0f, bw - 48.0f);
        const float mh = dlg.determinate ? 250.0f : 210.0f;
        const float mx = bx + (bw - mw) * 0.5f;
        const float my = by + (bh - mh) * 0.5f;

        atlas.drawRect(batch, mx, my, mw, mh, uiTheme.modalBg);
        atlas.drawBorder(batch, mx, my, mw, mh, 2.0f, uiTheme.accent);

        atlas.drawText(batch, dlg.title, mx + 26.0f, my + 22.0f, fontScale(2.4f), uiTheme.accent, mw - 120.0f);

        if (dlg.determinate) {
            const int pct = std::clamp(static_cast<int>(dlg.progress01 * 100.0f + 0.5f), 0, 100);
            const std::string pctText = std::to_string(pct) + "%";
            const float pw = atlas.measureTextWidth(pctText, fontScale(2.4f));
            atlas.drawText(batch, pctText, mx + mw - 26.0f - pw, my + 22.0f, fontScale(2.4f), uiTheme.textPrimary);
        } else {
            char secBuf[24] {};
            std::snprintf(secBuf, sizeof(secBuf), "%.1fs", dlg.elapsedSeconds);
            const float sw = atlas.measureTextWidth(secBuf, fontScale(2.0f));
            atlas.drawText(batch, secBuf, mx + mw - 26.0f - sw, my + 25.0f, fontScale(2.0f), uiTheme.textMuted);
        }

        if (!dlg.targetLabel.empty()) {
            atlas.drawText(batch, dlg.targetLabel, mx + 26.0f, my + 58.0f, fontScale(1.8f), uiTheme.textSecondary, mw - 52.0f);
        }
        if (!dlg.currentItem.empty()) {
            atlas.drawText(batch, dlg.currentItem, mx + 26.0f, my + 84.0f, fontScale(1.8f), uiTheme.textPrimary, mw - 52.0f);
        }

        // Progress bar track
        const float barX = mx + 26.0f;
        const float barY = my + 116.0f;
        const float barW = mw - 52.0f;
        constexpr float barH = 22.0f;
        atlas.drawRect(batch, barX, barY, barW, barH, uiTheme.inputBg);
        atlas.drawBorder(batch, barX, barY, barW, barH, 1.0f, uiTheme.panelBorder);

        if (dlg.determinate) {
            const float fillW = std::clamp(dlg.progress01, 0.0f, 1.0f) * (barW - 4.0f);
            if (fillW > 1.0f) {
                atlas.drawRect(batch, barX + 2.0f, barY + 2.0f, fillW, barH - 4.0f, uiTheme.accent);
            }
            // File count & Bytes transferred row
            std::string filesStr;
            if (dlg.totalFiles > 0) {
                const std::uint64_t shownFile = std::min(dlg.filesCompleted + (dlg.filesCompleted < dlg.totalFiles ? 1 : 0), dlg.totalFiles);
                filesStr = "File " + std::to_string(shownFile) + " of " + std::to_string(dlg.totalFiles);
            }
            if (!filesStr.empty()) {
                atlas.drawText(batch, filesStr, barX, barY + 32.0f, fontScale(1.8f), uiTheme.textSecondary);
            }
            if (dlg.totalBytes > 0) {
                const std::string bytesStr = formatFileSize(dlg.bytesCompleted) + " / " + formatFileSize(dlg.totalBytes);
                const float bwBytes = atlas.measureTextWidth(bytesStr, fontScale(1.8f));
                atlas.drawText(batch, bytesStr, barX + barW - bwBytes, barY + 32.0f, fontScale(1.8f), uiTheme.textSecondary);
            }
        } else {
            // Smooth animated indeterminate progress indicator (glides continuously at 60 FPS)
            const float segW = barW * 0.28f;
            const float travel = std::max(1.0f, (barW - 4.0f) - segW);
            const float phase = 0.5f - 0.5f * std::cos(pulseTime * 3.6f);
            atlas.drawRect(batch, barX + 2.0f + phase * travel, barY + 2.0f, segW, barH - 4.0f, uiTheme.accent);
        }

        // Focused Cancel button
        if (dlg.cancellable) {
            const float btnW = std::min(240.0f, mw - 48.0f);
            const float btnX = mx + (mw - btnW) * 0.5f;
            const float btnY = my + mh - 62.0f;
            atlas.drawRect(batch, btnX, btnY, btnW, 42.0f, uiTheme.actionFocused);
            atlas.drawBorder(batch, btnX, btnY, btnW, 42.0f, 2.0f, uiTheme.danger);
            const std::string btnText = dlg.cancelRequested
                ? "CANCELLING..."
                : (dlg.kind == BusyOperationKind::Extracting
                    ? "CANCEL EXTRACT"
                    : (dlg.determinate ? "CANCEL TRANSFER" : "CANCEL"));
            const float tw = atlas.measureTextWidth(btnText, fontScale(2.0f));
            atlas.drawText(batch, btnText, btnX + (btnW - tw) * 0.5f, btnY + 14.0f, fontScale(2.0f), uiTheme.textPrimary);
        }
    }

} // namespace kitfs::ui
