#include "Layout.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace kitfs::ui {

    void BrowserView::renderConflictModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const {
        const auto& dlg = *ctrl.conflictDialog();
        const auto [mx, my, mw, mh] = conflictBounds(bounds, dlg);
        atlas.drawRect(batch, bounds.x, bounds.y, bounds.width, bounds.height, uiTheme.modalScrim);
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
        const CredentialsLayout layout(bounds, dlg, uiTheme);
        const auto [mx, my, mw, mh] = layout.panel;
        const float labelW = credentialLabelWidth(uiTheme, mw);
        atlas.drawRect(batch, bounds.x, bounds.y, bounds.width, bounds.height, uiTheme.modalScrim);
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
        const float btnW = layout.connect.width;
        const bool connectFocus = !dlg.oskOpen && dlg.focusedField == CredentialsDialogState::Field::Connect;
        const bool cancelFocus = !dlg.oskOpen && dlg.focusedField == CredentialsDialogState::Field::Cancel;
        atlas.drawRect(batch, layout.connect.x, layout.connect.y, btnW, 46,
            connectFocus ? uiTheme.actionFocused : uiTheme.actionIdle);
        atlas.drawBorder(batch, layout.connect.x, layout.connect.y, btnW, 46, connectFocus ? 2 : 1,
            connectFocus ? uiTheme.success : uiTheme.panelBorder);
        atlas.drawText(batch, "CONNECT & RETRY", layout.connect.x + 20,
            layout.connect.y + (uiTheme.textScale > 0 ? 9 : 15), fontScale(2),
            connectFocus ? uiTheme.success : uiTheme.textPrimary);
        atlas.drawRect(batch, layout.cancel.x, layout.cancel.y, btnW, 46,
            cancelFocus ? uiTheme.actionFocused : uiTheme.actionIdle);
        atlas.drawBorder(batch, layout.cancel.x, layout.cancel.y, btnW, 46, cancelFocus ? 2 : 1,
            cancelFocus ? uiTheme.danger : uiTheme.panelBorder);
        atlas.drawText(batch, "CANCEL", layout.cancel.x + 20,
            layout.cancel.y + (uiTheme.textScale > 0 ? 9 : 15), fontScale(2),
            cancelFocus ? uiTheme.danger : uiTheme.textSecondary);

        curY = layout.save.y;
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

        if (dlg.showDomain) {
            const auto [x, y, w, h] = layout.advanced;
            const bool focused = !dlg.oskOpen && dlg.focusedField == CredentialsDialogState::Field::Advanced;
            atlas.drawRect(batch, x, y, w, h, focused ? uiTheme.actionFocused : uiTheme.actionIdle);
            atlas.drawBorder(batch, x, y, w, h, focused ? 2 : 1,
                focused ? uiTheme.accent : uiTheme.panelBorder);
            atlas.drawText(batch, dlg.advancedOpen ? "ADVANCED [-]" : "ADVANCED [+]",
                x + 12, y + 10, fontScale(1.8f), uiTheme.textSecondary, w - 24);
            if (dlg.advancedOpen)
                drawField(layout.domain.y, "Domain", dlg.domain, false, CredentialsDialogState::Field::Domain);
        }

        if (dlg.oskOpen) renderKeyboard(batch, mx, layout.keyboardY, mw, dlg.oskUpper, dlg.oskRow, dlg.oskCol);
    }

    void BrowserView::renderNewFolderModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const {
        const auto& dlg = *ctrl.newFolderDialog();
        const NewFolderLayout layout(bounds, dlg, uiTheme);
        const auto [mx, my, mw, mh] = layout.panel;
        atlas.drawRect(batch, bounds.x, bounds.y, bounds.width, bounds.height, uiTheme.modalScrim);
        atlas.drawRect(batch, mx, my, mw, mh, uiTheme.modalBg);
        atlas.drawBorder(batch, mx, my, mw, mh, 2.0f, uiTheme.accent);

        atlas.drawIcon(batch, Icon::Folder, mx + 24.0f, my + 18.0f, 24.0f, uiTheme.accent);
        atlas.drawText(batch, "NEW FOLDER", mx + 58.0f, my + 22.0f, fontScale(2.2f), uiTheme.accent, mw - 82.0f);
        const std::string parentPath = ctrl.fileSystem().displayPathForUri(dlg.parentDir);
        atlas.drawText(batch, "Inside: " + parentPath, mx + 24.0f, my + 56.0f, fontScale(1.7f), uiTheme.textSecondary, mw - 48.0f);

        const bool nameFocused = !dlg.oskOpen && dlg.focusedField == NewFolderDialogState::Field::Name;
        atlas.drawRect(batch, layout.nameField.x, layout.nameField.y, layout.nameField.width, layout.nameField.height, uiTheme.inputBg);
        atlas.drawBorder(batch, layout.nameField.x, layout.nameField.y, layout.nameField.width, layout.nameField.height,
            nameFocused ? 2.0f : 1.0f, nameFocused ? uiTheme.accent : uiTheme.panelBorder);

        std::string display = dlg.folderName;
        if (nameFocused) display.push_back('_');
        const bool placeholder = dlg.folderName.empty() && !nameFocused;
        atlas.drawText(
            batch,
            placeholder ? "Folder name..." : display,
            layout.nameField.x + 12.0f,
            layout.nameField.y + (uiTheme.textScale > 0 ? 8.0f : 14.0f),
            fontScale(2.0f),
            placeholder ? uiTheme.textMuted : uiTheme.textPrimary,
            layout.nameField.width - 24.0f
        );

        if (!dlg.errorMessage.empty()) {
            atlas.drawText(batch, dlg.errorMessage, mx + 24.0f, layout.nameField.y + 52.0f,
                fontScale(1.6f), uiTheme.danger, mw - 48.0f);
        }

        const bool createFocus = !dlg.oskOpen && dlg.focusedField == NewFolderDialogState::Field::Create;
        const bool cancelFocus = !dlg.oskOpen && dlg.focusedField == NewFolderDialogState::Field::Cancel;
        atlas.drawRect(batch, layout.createBtn.x, layout.createBtn.y, layout.createBtn.width, layout.createBtn.height,
            createFocus ? uiTheme.actionFocused : uiTheme.actionIdle);
        atlas.drawBorder(batch, layout.createBtn.x, layout.createBtn.y, layout.createBtn.width, layout.createBtn.height,
            createFocus ? 2.0f : 1.0f, createFocus ? uiTheme.success : uiTheme.panelBorder);
        atlas.drawText(batch, "CREATE", layout.createBtn.x + 20.0f,
            layout.createBtn.y + (uiTheme.textScale > 0 ? 9.0f : 15.0f), fontScale(2.0f),
            createFocus ? uiTheme.success : uiTheme.textPrimary);

        atlas.drawRect(batch, layout.cancelBtn.x, layout.cancelBtn.y, layout.cancelBtn.width, layout.cancelBtn.height,
            cancelFocus ? uiTheme.actionFocused : uiTheme.actionIdle);
        atlas.drawBorder(batch, layout.cancelBtn.x, layout.cancelBtn.y, layout.cancelBtn.width, layout.cancelBtn.height,
            cancelFocus ? 2.0f : 1.0f, cancelFocus ? uiTheme.danger : uiTheme.panelBorder);
        atlas.drawText(batch, "CANCEL", layout.cancelBtn.x + 20.0f,
            layout.cancelBtn.y + (uiTheme.textScale > 0 ? 9.0f : 15.0f), fontScale(2.0f),
            cancelFocus ? uiTheme.danger : uiTheme.textSecondary);

        if (dlg.oskOpen) renderKeyboard(batch, mx, layout.keyboardY, mw, dlg.oskUpper, dlg.oskRow, dlg.oskCol);
    }

    void BrowserView::renderKeyboard(
        kit2d::SpriteBatch& batch,
        float x, float y, float width,
        bool upper, int oskRow, int oskCol
    ) const {
        const KeyboardLayout layout(x, y, width, uiTheme, upper);
        const float scale = fontScale(2.0f);
        for (int r = 0; r <= layout.commandRow(); ++r) {
            const bool utility = r == layout.commandRow();
            for (int c = 0; c < layout.columns(r); ++c) {
                const auto [left, top, w, h] = layout.key(r, c);
                const bool focused = oskRow == r && oskCol == c;
                const auto idle = utility ? uiTheme.actionIdle : uiTheme.inputBg;
                atlas.drawRect(batch, left, top, w, h, focused ? uiTheme.actionFocused : idle);
                atlas.drawBorder(batch, left, top, w, h, focused ? 2.0f : 1.0f,
                                 focused ? uiTheme.accent : uiTheme.panelBorder);
                const std::string label = utility ? layout.commands[c] : std::string(1, layout.rows[r][c]);
                const float dx = utility ? 14.0f : (w - atlas.measureTextWidth(label, scale)) * 0.5f;
                const float dy = !utility && uiTheme.textScale > 0 ? 7.0f : 10.0f;
                atlas.drawText(batch, label, left + dx, top + dy, scale,
                               focused ? uiTheme.textPrimary : uiTheme.textSecondary);
            }
        }
    }

    void BrowserView::renderBusyModal(kit2d::SpriteBatch& batch, const kit2d::Rect& bounds) const {
        const auto& dlg = *ctrl.busyDialog();

        // Avoid flashing a spinner on instant (<80ms) local folder opens; always show immediately for copy/move.
        if (!dlg.determinate && dlg.elapsedSeconds < 0.08f) {
            return;
        }

        const auto [mx, my, mw, mh] = busyBounds(bounds, dlg);
        atlas.drawRect(batch, bounds.x, bounds.y, bounds.width, bounds.height, uiTheme.modalScrim);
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
