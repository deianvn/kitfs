#pragma once

#include "kitfs/ui/BrowserView.hpp"

#include <algorithm>

namespace kitfs::ui {

    struct BrowserView::ComputedLayout {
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

    inline bool pointInRect(float px, float py, float rx, float ry, float rw, float rh) noexcept {
        return px >= rx && px < rx + rw && py >= ry && py < ry + rh;
    }

    struct Bounds {
        float x, y, width, height;

        bool contains(kit2d::Vec2 point) const noexcept {
            return pointInRect(point.x, point.y, x, y, width, height);
        }
    };

    inline Bounds centered(const kit2d::Rect& area, float width, float height) {
        return {area.x + (area.width - width) * 0.5f, area.y + (area.height - height) * 0.5f, width, height};
    }

    inline Bounds conflictBounds(const kit2d::Rect& area, const ConflictDialogState& dialog) {
        return centered(area, std::min(700.0f, area.width - 48.0f), 152.0f + dialog.choices.size() * 58.0f);
    }

    struct DeleteConfirmationLayout {
        Bounds panel;
        explicit DeleteConfirmationLayout(const kit2d::Rect& area)
            : panel(centered(area, std::min(700.0f, area.width - 32.0f), 330.0f)) {}
        Bounds choice(int index) const {
            return {panel.x + 24, panel.y + 196 + index * 58.0f, panel.width - 48, 48};
        }
    };

    inline Bounds busyBounds(const kit2d::Rect& area, const BusyDialogState& dialog) {
        return centered(area, std::min(680.0f, area.width - 48.0f), dialog.determinate ? 250.0f : 210.0f);
    }

    inline Bounds credentialsBounds(const kit2d::Rect& area, const CredentialsDialogState& dialog, const Theme& theme) {
        const float width = std::min(theme.textScale > 0 ? 1080.0f : 740.0f, area.width - 36.0f);
        float height = 292.0f;
        if (dialog.showDomain) height += 46.0f + (dialog.advancedOpen ? 54.0f : 0.0f);
        if (dialog.showSaveCredentials) height += 46.0f;
        if (dialog.oskOpen) height += 220.0f;
        auto panel = centered(area, width, height);
        panel.y = std::max(area.y + 12.0f, panel.y);
        return panel;
    }

    inline float credentialLabelWidth(const Theme& theme, float width) {
        return std::min(theme.textScale > 0 ? 260.0f : 146.0f, width * 0.30f);
    }

    struct CredentialsLayout {
        Bounds panel, username, password, connect, cancel, save, advanced, domain;
        float keyboardY;

        CredentialsLayout(const kit2d::Rect& area, const CredentialsDialogState& dialog, const Theme& theme)
            : panel(credentialsBounds(area, dialog, theme)) {
            const float labelW = credentialLabelWidth(theme, panel.width);
            username = {panel.x + 24 + labelW, panel.y + 94, panel.width - 48 - labelW, 40};
            password = username;
            password.y += 54;
            const float buttonW = (panel.width - 68) * 0.5f;
            connect = {panel.x + 24, panel.y + 210, buttonW, 46};
            cancel = {panel.x + 44 + buttonW, connect.y, buttonW, 46};
            float y = panel.y + 264;
            save = {panel.x + 24, y, panel.width - 48, 38};
            if (dialog.showSaveCredentials) y += 46;
            advanced = {panel.x + 24, y, panel.width - 48, 38};
            if (dialog.showDomain) y += 46;
            domain = {username.x, y, username.width, 40};
            if (dialog.showDomain && dialog.advancedOpen) y += 54;
            keyboardY = y + 8;
        }
    };

    struct NewFolderLayout {
        Bounds panel, nameField, createBtn, cancelBtn;
        float keyboardY;

        NewFolderLayout(const kit2d::Rect& area, const NewFolderDialogState& dialog, const Theme& theme) {
            const float maxWidth = std::max(300.0f, static_cast<float>(area.width) - 24.0f);
            const float width = std::min(maxWidth, 640.0f);
            const float baseHeight = dialog.errorMessage.empty() ? 228.0f : 256.0f;
            const float oskHeight = dialog.oskOpen ? (theme.textScale > 0 ? 250.0f : 210.0f) : 0.0f;
            const float height = std::min(static_cast<float>(area.height) - 24.0f, baseHeight + oskHeight);
            panel = {area.x + (area.width - width) * 0.5f, area.y + (area.height - height) * 0.5f, width, height};
            nameField = {panel.x + 24.0f, panel.y + 92.0f, panel.width - 48.0f, 44.0f};
            const float btnY = dialog.errorMessage.empty() ? (panel.y + 154.0f) : (panel.y + 182.0f);
            const float btnW = (panel.width - 68.0f) * 0.5f;
            createBtn = {panel.x + 24.0f, btnY, btnW, 46.0f};
            cancelBtn = {panel.x + 44.0f + btnW, btnY, btnW, 46.0f};
            keyboardY = btnY + 58.0f;
        }
    };

    struct KeyboardLayout {
        float left, top, width, keyHeight;
        const std::vector<std::string>& rows;
        static constexpr std::array<const char*, 4> commands {"SHIFT", "SPACE", "BKSP", "DONE"};

        KeyboardLayout(float x, float y, float w, const Theme& theme, bool oskUpper)
            : left(x + 24.0f), top(y), width(w - 48.0f), keyHeight(theme.textScale > 0 ? 42.0f : 34.0f),
              rows(BrowserController::oskRows(oskUpper)) {}

        KeyboardLayout(float x, float y, float w, const Theme& theme, const CredentialsDialogState& dialog)
            : KeyboardLayout(x, y, w, theme, dialog.oskUpper) {}

        int commandRow() const { return static_cast<int>(rows.size()); }
        int columns(int row) const {
            return row == commandRow() ? static_cast<int>(commands.size()) : static_cast<int>(rows[row].size());
        }
        Bounds key(int row, int col) const {
            constexpr float gap = 4.0f;
            const float pitch = (width + gap) / columns(row);
            return {left + col * pitch, top + row * (keyHeight + gap), pitch - gap, keyHeight};
        }
        std::optional<std::pair<int, int>> hitTest(kit2d::Vec2 pos) const {
            for (int r = 0; r <= commandRow(); ++r)
                for (int c = 0; c < columns(r); ++c)
                    if (key(r, c).contains(pos)) return std::pair {r, c};
            return std::nullopt;
        }
    };

    inline Bounds settingsBounds(const kit2d::Rect& area, bool phone) {
        return {static_cast<float>(area.x) + 12, static_cast<float>(area.y) + (phone ? 70 : 94),
                std::min(phone ? 520.f : 420.f, static_cast<float>(area.width) - 24),
                std::min(124.f + BrowserController::settingCount * 88.f, static_cast<float>(area.height) - (phone ? 130 : 154))};
    }

    struct ContextMenuLayout {
        float x, y, width, height;
        float inset, headerH, itemH, itemGap, cancelH;
        int count;

        ContextMenuLayout(const kit2d::Rect& bounds, const ContextMenuState& menu)
            : count(static_cast<int>(menu.items.size())) {
            const float bw = static_cast<float>(bounds.width);
            const float bh = static_cast<float>(bounds.height);
            if (menu.popupAnchor) {
                inset = headerH = 4.0f;
                itemGap = cancelH = 0.0f;
                width = std::min(316.0f, bw);
                height = std::min(2.0f * inset + count * 34.0f, bh);
                itemH = (height - 2.0f * inset) / count;
                auto place = [](float anchor, float start, float available, float size) {
                    const float last = start + available - size;
                    if (anchor > last && anchor - size >= start) return anchor - size;
                    return std::clamp(anchor, start, last);
                };
                x = place(menu.popupAnchor->x, bounds.x, bw, width);
                y = place(menu.popupAnchor->y, bounds.y, bh, height);
            } else {
                const bool compact = count > 6;
                inset = 18.0f;
                headerH = compact ? 80.0f : 88.0f;
                itemH = compact ? 44.0f : 50.0f;
                itemGap = compact ? 6.0f : 8.0f;
                cancelH = compact ? 44.0f : 48.0f;
                width = std::min(560.0f, bw - 32.0f);
                height = std::min(bh - 32.0f, headerH + count * (itemH + itemGap) + 8.0f + cancelH + inset);
                itemH = std::min(itemH,
                    (height - headerH - 8.0f - cancelH - inset) / std::max(1, count) - itemGap);
                x = bounds.x + (bw - width) * 0.5f;
                y = bounds.y + bh - height - 16.0f;
            }
        }

        float itemX() const noexcept { return x + inset; }
        float itemY(int i) const noexcept { return y + headerH + i * (itemH + itemGap); }
        float itemWidth() const noexcept { return width - 2.0f * inset; }
        float cancelY() const noexcept { return itemY(count) + 8.0f; }
        bool contains(kit2d::Vec2 pos) const noexcept {
            return pointInRect(pos.x, pos.y, x, y, width, height);
        }
        int itemAt(kit2d::Vec2 pos) const noexcept {
            for (int i = 0; i < count; ++i) {
                if (pointInRect(pos.x, pos.y, itemX(), itemY(i), itemWidth(), itemH)) return i;
            }
            return -1;
        }
    };

    struct ActionsRailLayout {
        float startY, itemH, gap;
        ActionsRailLayout(float y, float height, std::size_t count) {
            startY = y + 48.0f;
            gap = count > 6 ? 5.0f : 8.0f;
            itemH = std::min(count > 6 ? 40.0f : 48.0f,
                            (height - 56.0f) / std::max<std::size_t>(1, count) - gap);
        }
        float itemY(int index) const { return startY + index * (itemH + gap); }
    };

    inline Icon iconForAction(ActionKind kind) noexcept {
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
            case ActionKind::MoveToRecycleBin:
            case ActionKind::DeletePermanently: return Icon::Trash;
            case ActionKind::Restore:
            case ActionKind::RestoreAll: return Icon::Restore;
            case ActionKind::NewFolder: return Icon::Folder;
            default: return Icon::File;
        }
    }

} // namespace kitfs::ui
