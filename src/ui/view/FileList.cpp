#include "Layout.hpp"
#include <algorithm>
#include <cmath>

namespace kitfs::ui {

    namespace {

        kit2d::Color lerpColor(kit2d::Color a, kit2d::Color b, float t) noexcept {
            t = std::clamp(t, 0.0f, 1.0f);
            auto mix = [t](std::uint8_t c0, std::uint8_t c1) -> std::uint8_t {
                return static_cast<std::uint8_t>(
                    static_cast<float>(c0) + (static_cast<float>(c1) - static_cast<float>(c0)) * t
                );
            };
            return { mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), mix(a.a, b.a) };
        }

    } // namespace

    void BrowserView::renderFileList(
        kit2d::SpriteBatch& batch,
        const kit2d::Rect& area,
        const ComputedLayout& layout
    ) {
        const float x = static_cast<float>(area.x);
        const float y = static_cast<float>(area.y);
        const float w = static_cast<float>(area.width);
        const float h = static_cast<float>(area.height);

        const bool popupOpen = ctrl.hasContextPopup();
        const bool paneFocused = ctrl.focusPane() == FocusPane::FileList || popupOpen;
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
        if (!layout.phone) {
            atlas.drawRect(batch, x + 6, y + 4, 134, 30, uiTheme.actionIdle);
            atlas.drawText(batch, "SETTINGS", x + 14, y + 11, fontScale(1.8f), uiTheme.accent, 122);
        }
        atlas.drawText(
            batch, listHeading, x + (layout.phone ? 14.f : 154.f), y + (uiTheme.textScale > 0 ? 6.0f : 13.0f), fontScale(layout.phone ? 1.8f : 2.0f),
            uiTheme.textSecondary, w - (layout.phone ? 130.0f : 320.0f)
        );

        if (ctrl.isSelectMode()) {
            const std::string selHint = layout.phone
                ? (desktopMouseMode ? "CLICK TO SELECT" : "TAP TO SELECT")
                : "CLICK ITEMS TO TOGGLE";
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
        const float fraction = fractionalScroll();
        const int end = std::min(total, start + visible + (fraction > 0.0f ? 1 : 0));
        const float scrollbarReserve = total > visible ? 14.0f : 4.0f;

        {
            const UiAtlas::VerticalClip clip(atlas, listTop, listTop + static_cast<float>(visible) * rowH);
            for (int i = start; i < end; ++i) {
                const float top = listTop + static_cast<float>(i - start) * rowH - fraction;
                renderRow(batch, i, layout, top, w - scrollbarReserve, pulse);
            }
            if (ctrl.isInRecycleBin() && total == 1)
                atlas.drawText(batch, "Recycle Bin is empty", x + 20, listTop + rowH + 12,
                               fontScale(2), uiTheme.textMuted, w - 40);
        }

        // Scrollbar track & thumb when list scrolls
        if (total > visible) {
            const float trackX = x + w - 12.0f;
            const float trackY = listTop + 4.0f;
            const float trackH = static_cast<float>(visible) * rowH - 8.0f;
            atlas.drawRect(batch, trackX, trackY, 6.0f, trackH, uiTheme.headerBg);
            const float thumbH = std::max(28.0f, trackH * (static_cast<float>(visible) / static_cast<float>(total)));
            const float ratio = (static_cast<float>(start) + fraction / rowH) /
                static_cast<float>(std::max(1, total - visible));
            const float thumbY = trackY + ratio * (trackH - thumbH);
            atlas.drawRect(batch, trackX, thumbY, 6.0f, thumbH, uiTheme.accent);
        }
    }

    std::pair<Icon, kit2d::Color> BrowserView::rowIcon(const BrowserRow& row) const {
        using Kind = BrowserRow::Kind;
        switch (row.kind) {
            case Kind::FavouriteFolder: return {Icon::Star, uiTheme.accentWarm};
            case Kind::MountRoot:
            case Kind::DiscoveredServer: return {Icon::Server, protocolColor(row.protocol)};
            case Kind::ScanNetworkAction: return {Icon::Server, uiTheme.accentWarm};
            case Kind::AddSourceAction: return {Icon::Plus, uiTheme.accent};
            case Kind::SelectCurrentDirectory: return {Icon::CheckFilled, uiTheme.success};
            case Kind::ParentLink: return {Icon::ParentUp, uiTheme.accent};
            case Kind::RecycleBin: return {Icon::Trash, uiTheme.accentWarm};
            case Kind::RecycledItem:
            case Kind::Entry:
                if (row.entry.isDirectory()) return {Icon::Folder, uiTheme.accentWarm};
                if (isSupportedArchiveName(row.entry.name.empty() ? row.label : row.entry.name))
                    return {Icon::Archive, uiTheme.accent};
                break;
        }
        return {Icon::File, uiTheme.textSecondary};
    }

    kit2d::Color BrowserView::rowLabelColor(const BrowserRow& row, bool cut, bool focused, bool phone) const {
        if (cut) return uiTheme.rowCutTint;
        switch (row.kind) {
            case BrowserRow::Kind::SelectCurrentDirectory: return uiTheme.success;
            case BrowserRow::Kind::FavouriteFolder: return focused ? uiTheme.textPrimary : uiTheme.accentWarm;
            case BrowserRow::Kind::ScanNetworkAction: return uiTheme.accentWarm;
            case BrowserRow::Kind::AddSourceAction: return uiTheme.accent;
            default: return focused || phone ? uiTheme.textPrimary : uiTheme.textSecondary;
        }
    }

    void BrowserView::renderRow(kit2d::SpriteBatch& batch, int i, const ComputedLayout& layout,
                                float ry, float width, float pulse) const {
        const float x = layout.listX;
        const float rowH = layout.rowH;
        const bool popupOpen = ctrl.hasContextPopup();
        const bool paneFocused = ctrl.focusPane() == FocusPane::FileList || popupOpen;
        const auto& row = ctrl.rows()[static_cast<std::size_t>(i)];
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
        else if (isFocused && paneFocused && (!layout.phone || popupOpen))
            bg = uiTheme.rowFocused;
        else if (isFocused)
            bg = lerpColor(uiTheme.rowIdle, uiTheme.rowFocused, layout.phone ? 0.30f : 0.45f);

        const float rowW = width - 12.0f;
        atlas.drawRect(batch, x + 6.0f, ry + 2.0f, rowW, rowH - 4.0f, bg);

        if (isFocused && (!layout.phone || isHolding || popupOpen)) {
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

        const auto [icon, color] = rowIcon(row);
        atlas.drawIcon(batch, icon, cursorX, ry + (rowH - 24.0f) * 0.5f, 24.0f, isCut ? uiTheme.rowCutTint : color);
        cursorX += 34.0f;

        const auto labelCol = rowLabelColor(row, isCut, isFocused, layout.phone);
        const bool source = row.kind == BrowserRow::Kind::FavouriteFolder ||
            row.kind == BrowserRow::Kind::MountRoot || row.kind == BrowserRow::Kind::DiscoveredServer;
        const bool recycled = row.kind == BrowserRow::Kind::RecycledItem;
        const float rightMetaW = recycled ? 16.0f :
            layout.phone ? (source ? 130.0f : 96.0f) : (source ? 310.0f : 190.0f);
        std::string displayLabel = row.label;
        if (!layout.phone && row.kind == BrowserRow::Kind::DiscoveredServer && row.discoveredServer.has_value()) {
            const std::string addr = row.discoveredServer->displayAddress();
            if (!addr.empty() && addr != row.label) {
                displayLabel += "  (" + addr + ")";
            }
        }
        const float labelWidth = std::max(80.0f, (x + width - rightMetaW) - cursorX);
        const float labelScale = recycled ? std::min(fontScale(2.0f), rowH * 0.4f / 7) : fontScale(2.0f);
        atlas.drawText(batch, displayLabel, cursorX,
                       recycled ? ry + 5 : ry + (rowH - 7.0f * labelScale) * 0.5f,
                       labelScale, labelCol, labelWidth);
        if (recycled)
            atlas.drawText(batch, row.subtitle, cursorX, ry + rowH * 0.55f,
                           std::min(fontScale(1.5f), rowH * 0.3f / 7), uiTheme.textMuted, labelWidth);

        renderRowDetails(batch, row, layout, ry, x + width, isCut);
    }

    void BrowserView::renderRowDetails(kit2d::SpriteBatch& batch, const BrowserRow& row, const ComputedLayout& layout,
                                       float top, float right, bool cut) const {
        const float centerY = top + layout.rowH * 0.5f;
        float edge = right - 16.0f;
        auto badge = [&](std::string_view label, kit2d::Color color) {
            const float scale = fontScale(1.8f);
            const float width = atlas.measureTextWidth(label, scale) + 14.0f;
            edge -= width;
            atlas.drawRect(batch, edge, centerY - 12.0f, width, 24.0f, color);
            atlas.drawText(batch, label, edge + 7.0f, centerY - 6.0f, scale, uiTheme.background);
            edge -= 8.0f;
        };

        using Kind = BrowserRow::Kind;
        switch (row.kind) {
            case Kind::FavouriteFolder:
            case Kind::MountRoot:
            case Kind::DiscoveredServer:
                badge(protocolBadge(row.protocol), protocolColor(row.protocol));
                if (layout.phone) return;
                if (row.kind == Kind::FavouriteFolder) badge("FAV", uiTheme.accentWarm);
                if (row.kind == Kind::DiscoveredServer) badge("LAN", uiTheme.accentWarm);
                if (row.hasSavedCredentials) badge("SAVED", uiTheme.success);
                return;
            case Kind::ScanNetworkAction:
                badge(ctrl.fileSystem().discovery().isScanning() ? "SCANNING" : "SCAN LAN", uiTheme.accentWarm);
                return;
            case Kind::AddSourceAction: badge("ADD", uiTheme.accent); return;
            case Kind::RecycleBin: badge("SYSTEM", uiTheme.accentWarm); return;
            case Kind::RecycledItem: return;
            case Kind::SelectCurrentDirectory: badge("SET FOLDER", uiTheme.success); return;
            case Kind::ParentLink:
            case Kind::Entry: break;
        }

        const bool parent = row.kind == Kind::ParentLink;
        std::string label = parent ? "UP" : row.entry.isDirectory() ? "DIR" : formatFileSize(row.entry.size);
        if (cut) label = "[CUT] " + label;
        const float scale = fontScale(layout.phone && !parent ? 1.8f : 2.0f);
        const float x = right - atlas.measureTextWidth(label, scale) - 18.0f;
        atlas.drawText(batch, label, x, centerY - 3.5f * scale, scale, cut ? uiTheme.rowCutTint : uiTheme.textMuted);
        if (row.isFavourite)
            atlas.drawIcon(batch, Icon::Star, x - 26.0f, centerY - 10.0f, 20.0f, uiTheme.accentWarm);
    }

} // namespace kitfs::ui
