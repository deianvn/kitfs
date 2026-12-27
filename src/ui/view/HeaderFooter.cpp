#include "Layout.hpp"
#include <algorithm>
#include <kit2d/core/BitmapFont.hpp>

namespace kitfs::ui {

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
        const std::size_t titleLen = kit2d::countUtf8Codepoints(title);
        const float titleScale = layout.phone ? 2.2f : ((titleLen <= 10) ? 3.0f : 2.2f);
        const float titleY = (titleScale > 2.5f) ? (y + 14.0f) : (y + 17.0f);
        const float rightReserve = layout.phone ? 76.0f : 420.0f;
        const float maxTitleW = std::max(90.0f, (x + w - pad - rightReserve) - titleStartX);
        atlas.drawText(batch, title, titleStartX, titleY, fontScale(titleScale), uiTheme.accent, maxTitleW);

        if (layout.phone) {
            const float sx = x + w - pad - 44;
            atlas.drawRect(batch, sx, y + 10, 44, 44, uiTheme.actionIdle);
            // Three sliders form a compact, font-independent settings icon.
            for (int i = 0; i < 3; ++i) {
                const float sy = y + 21 + i * 10;
                atlas.drawRect(batch, sx + 10, sy, 24, 2, uiTheme.accent);
                atlas.drawRect(batch, sx + (i == 1 ? 25 : 15), sy - 3, 4, 8, uiTheme.accent);
            }
            // Quick "+ Folder" button on Phone when inside any writable directory
            if (ctrl.isActionEnabled(ActionKind::NewFolder)) {
                const float nx = sx - 52;
                atlas.drawRect(batch, nx, y + 10, 44, 44, uiTheme.actionIdle);
                atlas.drawBorder(batch, nx, y + 10, 44, 44, 1.5f, uiTheme.accent);
                atlas.drawText(batch, "+", nx + 15, y + 18, fontScale(2.8f), uiTheme.accent);
            }
        }

        // Protocol & Location Badge
        const Protocol proto = ctrl.isAtSourcesRoot() ? Protocol::Unknown : ctrl.currentDirectory().protocol();
        const std::string badgeText = ctrl.isAtSourcesRoot() ? "SOURCES" :
            ctrl.isInRecycleBin() ? "RECYCLE BIN" : std::string(protocolBadge(proto));
        const kit2d::Color badgeCol = ctrl.isAtSourcesRoot() ? uiTheme.accent : protocolColor(proto);
        const float measuredTitleW = std::min(maxTitleW, atlas.measureTextWidth(title, fontScale(titleScale)));
        const float badgeX = titleStartX + measuredTitleW + 14.0f;
        const float badgeW = atlas.measureTextWidth(badgeText, fontScale(1.8f)) + 18.0f;
        if (badgeX + badgeW < x + w - pad - (layout.phone ? 56 : 0)) {
            atlas.drawRect(batch, badgeX, y + 13.0f, badgeW, std::max(24.0f, 7.0f * fontScale(1.8f) + 10.0f), badgeCol);
            atlas.drawText(batch, badgeText, badgeX + 9.0f, y + 19.0f, fontScale(1.8f), uiTheme.background);
        }

        // Current path / breadcrumb
        const std::string location = ctrl.isAtSourcesRoot()
            ? (layout.phone ? "Tap a source to browse" : "Select a storage source (Local / WebDAV / FTP / SMB)")
            : ctrl.isInRecycleBin() ? "System Recycle Bin - original locations shown below" :
              ctrl.fileSystem().displayPathForUri(ctrl.currentDirectory());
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

    void BrowserView::renderSettings(kit2d::SpriteBatch& batch, const kit2d::Rect& area, const ComputedLayout& layout) const {
        const auto panel = settingsBounds(area, layout.phone);
        atlas.drawRect(batch, panel.x, panel.y, panel.width, panel.height, uiTheme.headerBg);
        atlas.drawBorder(batch, panel.x, panel.y, panel.width, panel.height, 2, uiTheme.accent);
        atlas.drawText(batch, "SETTINGS", panel.x + 18, panel.y + 16, fontScale(2.4f), uiTheme.accent);
        const float rowH = std::min(88.f, (panel.height - 98) / BrowserController::settingCount);
        for (int i = 0; i < BrowserController::settingCount; ++i) {
            const float y = panel.y + 60 + i * rowH;
            atlas.drawRect(batch, panel.x + 12, y, panel.width - 24, rowH - 6,
                           ctrl.focusedSetting() == i ? uiTheme.actionFocused : uiTheme.actionIdle);
            atlas.drawText(batch, ctrl.settingLabel(i), panel.x + 24, y + 8, fontScale(2), uiTheme.textPrimary, panel.width - 48);
            atlas.drawText(batch, ctrl.settingValue(i), panel.x + 24, y + 34, fontScale(1.8f), uiTheme.accent, panel.width - 48);
        }
        atlas.drawText(batch, "RIGHT / BACK: CLOSE", panel.x + 18, panel.y + panel.height - 28, fontScale(1.5f), uiTheme.textSecondary, panel.width - 36);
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

        const char* legend = ctrl.focusPane() == FocusPane::SettingsRail
            ? "UP/DOWN Select   |   OK Change   |   RIGHT / BACK Close"
            : layout.phone
            ? (ctrl.isSelectMode()
                ? "Tap items to select  |  Tap ACTIONS below"
                : "Tap to open  |  Hold item for Actions  |  Drag to scroll")
            : (ctrl.focusPane() == FocusPane::ActionsRail)
                ? "UP/DOWN/RIGHT Step Actions   |   OK Execute   |   LEFT Return to Files"
                : ctrl.isAtSourcesRoot()
                    ? "LEFT Settings   |   UP/DOWN Move   |   OK Open Source / Add Source   |   BACK Close"
                    : ctrl.isSelectMode()
                        ? "UP/DOWN Move   |   OK Toggle Select   |   RIGHT Actions   |   BACK Exit Select"
                        : (ctrl.mode() == BrowserMode::SelectDirectory)
                            ? "UP/DOWN Move   |   OK Set Folder / Enter Dir   |   RIGHT Actions   |   BACK Up"
                            : "LEFT Settings   |   UP/DOWN Move   |   OK Open   |   RIGHT Actions   |   BACK Up";
        if (desktopMouseMode && ctrl.focusPane() != FocusPane::ActionsRail && ctrl.focusPane() != FocusPane::SettingsRail) {
            if (layout.phone) {
                legend = ctrl.isSelectMode()
                    ? "Click to select | Right-click for actions"
                    : "Click to open | Right-click for actions";
            } else if (ctrl.isAtSourcesRoot()) {
                legend = "Click / OK Open Source   |   Right-click for actions   |   BACK Close";
            } else {
                legend = ctrl.isSelectMode()
                    ? "Click / OK Toggle   |   Right-click for actions   |   RIGHT Actions Rail   |   BACK Exit Select"
                    : "Click / OK Open   |   Right-click for actions   |   RIGHT Actions Rail   |   BACK Up";
            }
        }
        atlas.drawText(batch, legend, x + pad, textY, fontScale(scale), uiTheme.textSecondary, w - pad * 2.0f);
    }

} // namespace kitfs::ui
