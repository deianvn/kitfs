#include "Layout.hpp"

namespace kitfs::ui {

    void BrowserView::renderDeleteConfirmation(kit2d::SpriteBatch &batch, const kit2d::Rect &bounds) const {
        const auto &dialog = *ctrl.deleteConfirmation();
        const DeleteConfirmationLayout layout(bounds);
        const auto [x, y, w, h] = layout.panel;
        atlas.drawRect(batch, bounds.x, bounds.y, bounds.width, bounds.height, uiTheme.modalScrim);
        atlas.drawRect(batch, x, y, w, h, uiTheme.modalBg);
        atlas.drawBorder(batch, x, y, w, h, 2, uiTheme.danger);
        atlas.drawText(batch, "DELETE PERMANENTLY?", x + 24, y + 20, fontScale(2.2f), uiTheme.danger, w - 48);
        atlas.drawText(batch, std::to_string(dialog.targets.size()) + " item(s). This cannot be undone.",
                       x + 24, y + 60, fontScale(1.8f), uiTheme.textPrimary, w - 48);
        for (std::size_t i = 0; i < std::min<std::size_t>(3, dialog.targets.size()); ++i)
            atlas.drawText(batch, dialog.targets[i], x + 24, y + 94 + i * 30, fontScale(1.7f),
                           uiTheme.textSecondary, w - 48);
        for (int i = 0; i < 2; ++i) {
            const auto [bx, by, bw, bh] = layout.choice(i);
            const bool focused = dialog.selectedIndex == i;
            atlas.drawRect(batch, bx, by, bw, bh, focused ? uiTheme.actionFocused : uiTheme.actionIdle);
            atlas.drawBorder(batch, bx, by, bw, bh, focused ? 2 : 1,
                             focused ? (i == 1 ? uiTheme.danger : uiTheme.accent) : uiTheme.panelBorder);
            atlas.drawText(batch, i == 0 ? "Cancel" : "Delete Permanently", bx + 14, by + 12, fontScale(1.8f),
                           i == 1 ? uiTheme.danger : uiTheme.textPrimary, bw - 28);
        }
    }
} // namespace kitfs::ui
