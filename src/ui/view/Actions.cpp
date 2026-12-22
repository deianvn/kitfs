#include "kitfs/ui/BrowserView.hpp"
#include "Layout.hpp"

namespace kitfs::ui {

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
        const ActionsRailLayout layout(y, h, actions.size());
        const float btnH = layout.itemH;
        const bool favSaved = ctrl.isFavouriteTargetSaved();

        for (int i = 0; i < static_cast<int>(actions.size()); ++i) {
            const auto kind = actions[static_cast<std::size_t>(i)];
            const bool focused = railFocused && (ctrl.focusedAction() == kind);
            const bool enabled = ctrl.isActionEnabled(kind);
            const bool activeToggle = (kind == ActionKind::Select && ctrl.isSelectMode()) ||
                (kind == ActionKind::Favourite && favSaved);

            const float bx = x + 16.0f;
            const float by = layout.itemY(i);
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
                : kind == ActionKind::DeletePermanently ? uiTheme.danger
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

            const float textScale = std::min(fontScale(compact ? 1.85f : 2.0f), (btnH - 8.0f) / 7.0f);
            atlas.drawText(
                batch, label, bx + 44.0f, by + (btnH - 7.0f * textScale) * 0.5f, textScale, fg, bw - 52.0f
            );
        }

        // Context target preview box at bottom of Actions Rail (Extract / Favourite / Copy Path / Paste target)
        const float infoY = layout.itemY(static_cast<int>(actions.size())) + 8.0f;
        renderActionPreview(batch, area, infoY);
    }

    void BrowserView::renderActionPreview(kit2d::SpriteBatch& batch, const kit2d::Rect& area, float infoY) const {
        const float x = area.x, y = area.y, w = area.width, h = area.height;
        const bool railFocused = ctrl.focusPane() == FocusPane::ActionsRail;
        const bool favSaved = ctrl.isFavouriteTargetSaved();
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

    void BrowserView::renderContextMenu(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const {
        const auto& menu = *ctrl.contextMenu();
        const ContextMenuLayout layout(bounds, menu);
        const bool popup = menu.popupAnchor.has_value();
        const bool compact = layout.count > 6;
        if (popup) {
            atlas.drawRect(batch, layout.x + 3.0f, layout.y + 4.0f, layout.width, layout.height, { 0, 0, 0, 100 });
        } else {
            atlas.drawRect(batch, bounds.x, bounds.y, bounds.width, bounds.height, uiTheme.modalScrim);
        }
        atlas.drawRect(batch, layout.x, layout.y, layout.width, layout.height, uiTheme.modalBg);
        atlas.drawBorder(batch, layout.x, layout.y, layout.width, layout.height, popup ? 1.0f : 2.0f, uiTheme.accent);

        if (!popup) {
            atlas.drawRect(batch, layout.x + (layout.width - 56.0f) * 0.5f, layout.y + 10.0f, 56.0f, 4.0f, uiTheme.panelBorder);
            atlas.drawText(batch, menu.title, layout.x + 22.0f, layout.y + 24.0f, fontScale(2.2f), uiTheme.textPrimary, layout.width - 44.0f);
            if (!menu.subtitle.empty()) {
                atlas.drawText(batch, menu.subtitle, layout.x + 22.0f, layout.y + (compact ? 52.0f : 56.0f),
                               fontScale(1.7f), uiTheme.textSecondary, layout.width - 44.0f);
            }
        }

        const float textScale = std::min(fontScale(popup ? 1.75f : compact ? 1.85f : 2.0f),
                                         (layout.itemH - 6.0f) / 7.0f);
        const float iconSize = popup ? std::min(18.0f, layout.itemH) : 22.0f;
        const float ix = layout.itemX(), iw = layout.itemWidth(), ih = layout.itemH;
        for (int i = 0; i < layout.count; ++i) {
            const auto& item = menu.items[static_cast<std::size_t>(i)];
            const bool focused = (i == menu.selectedIndex);
            const float iy = layout.itemY(i);

            const kit2d::Color bg = focused ? uiTheme.actionFocused
                : item.activeToggle         ? uiTheme.actionActive
                                            : uiTheme.actionIdle;
            const kit2d::Color activeCol = (item.action == ActionKind::Favourite)
                ? uiTheme.accentWarm
                : uiTheme.success;
            if (!popup || focused || item.activeToggle)
                atlas.drawRect(batch, ix, iy, iw, ih, bg);
            if (!popup) {
                atlas.drawBorder(
                    batch, ix, iy, iw, ih, focused ? 2.0f : 1.0f,
                    focused ? uiTheme.accent : (item.activeToggle ? activeCol : uiTheme.panelBorder)
                );
            }
            const kit2d::Color fg = item.action == ActionKind::DeletePermanently ? uiTheme.danger
                : focused ? uiTheme.textPrimary
                : item.activeToggle         ? activeCol
                                            : uiTheme.textPrimary;
            atlas.drawIcon(batch, iconForAction(item.action), ix + (popup ? 8.0f : 16.0f), iy + (ih - iconSize) * 0.5f, iconSize, fg);
            atlas.drawText(
                batch, item.label, ix + (popup ? 36.0f : 50.0f), iy + (ih - 7.0f * textScale) * 0.5f,
                textScale, fg, iw - (popup ? 44.0f : 68.0f)
            );
        }

        if (!popup) {
            const float cancelY = layout.cancelY();
            atlas.drawRect(batch, ix, cancelY, iw, layout.cancelH, uiTheme.inputBg);
            atlas.drawBorder(batch, ix, cancelY, iw, layout.cancelH, 1.0f, uiTheme.panelBorder);
            const float cw = atlas.measureTextWidth("CANCEL", fontScale(2.0f));
            atlas.drawText(batch, "CANCEL", layout.x + (layout.width - cw) * 0.5f, cancelY + (layout.cancelH - 14.0f) * 0.5f,
                           fontScale(2.0f), uiTheme.textSecondary);
        }
    }

} // namespace kitfs::ui
