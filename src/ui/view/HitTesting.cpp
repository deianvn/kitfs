#include "kitfs/ui/BrowserView.hpp"
#include "Layout.hpp"

#include <kit2d/core/System.hpp>

namespace kitfs::ui {

    void BrowserView::handleTapAtWorldPos(kit2d::Vec2 pos, bool isRightClick, bool fromTouch) {
        // On Android phone/tablet (and iOS), use the native OS soft keyboard instead of the built-in TV OSK.
        const bool openOskOnFieldTap = !kit2d::usesSystemTextKeyboard() && (fromTouch || isPhoneLayout());
        if (ctrl.focusPane() == FocusPane::SettingsRail) {
            const auto panel = settingsBounds(lastBounds, isPhoneLayout());
            if (!panel.contains(pos)) { ctrl.closeSettings(); return; }
            const float rowH = std::min(88.f, (panel.height - 98) / BrowserController::settingCount);
            if (!isRightClick) for (int i = 0; i < BrowserController::settingCount; ++i) {
                if (pointInRect(pos.x, pos.y, panel.x + 12, panel.y + 60 + i * rowH, panel.width - 24, rowH - 6)) {
                    ctrl.activateSetting(i);
                    return;
                }
            }
            if (pos.y >= panel.y + panel.height - 36) ctrl.closeSettings();
            return;
        }
        if (!isRightClick && (ctrl.focusPane() == FocusPane::FileList || ctrl.focusPane() == FocusPane::ActionsRail)) {
            const auto layout = computeLayout(lastBounds);
            if (layout.phone && ctrl.isActionEnabled(ActionKind::NewFolder)) {
                const float nx = lastBounds.x + lastBounds.width - layout.pad - 44 - 52;
                if (pointInRect(pos.x, pos.y, nx, lastBounds.y + 10, 44, 44)) {
                    (void)ctrl.openNewFolderDialog();
                    return;
                }
            }
            const bool settingsHit = layout.phone
                ? pointInRect(pos.x, pos.y, lastBounds.x + lastBounds.width - layout.pad - 44, lastBounds.y + 10, 44, 44)
                : pointInRect(pos.x, pos.y, layout.listX + 6, layout.contentY + 4, 134, 30);
            if (settingsHit) { ctrl.openSettings(); return; }
        }


        if (ctrl.focusPane() == FocusPane::DeleteConfirmation) {
            const DeleteConfirmationLayout layout(lastBounds);
            if (!isRightClick) {
                for (int i = 0; i < 2; ++i)
                    if (layout.choice(i).contains(pos)) {
                        ctrl.activateDeleteChoice(i);
                        return;
                    }
            }
            return;
        }

        // Modal tap handling
        if (ctrl.focusPane() == FocusPane::BusyModal && ctrl.busyDialog()) {
            const auto& dlg = *ctrl.busyDialog();
            const auto [mx, my, mw, mh] = busyBounds(lastBounds, dlg);
            const float btnW = std::min(240.0f, mw - 48.0f);
            const float btnX = mx + (mw - btnW) * 0.5f;
            const float btnY = my + mh - 62.0f;
            if (dlg.cancellable && !isRightClick && pointInRect(pos.x, pos.y, btnX, btnY, btnW, 42.0f)) {
                ctrl.cancelBusyOperation();
            }
            return;
        }

        if (ctrl.focusPane() == FocusPane::ContextMenu && ctrl.contextMenu()) {
            const ContextMenuLayout menu(lastBounds, *ctrl.contextMenu());
            if (!menu.contains(pos) ||
                pointInRect(pos.x, pos.y, menu.itemX(), menu.cancelY(), menu.itemWidth(), menu.cancelH)) {
                ctrl.closeContextMenu();
            } else if (const int i = menu.itemAt(pos); i >= 0) {
                ctrl.activateContextMenuItem(i);
            }
            return;
        }

        if (ctrl.focusPane() == FocusPane::ConflictModal && ctrl.conflictDialog()) {
            const auto& dlg = *ctrl.conflictDialog();
            const auto [mx, my, mw, mh] = conflictBounds(lastBounds, dlg);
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
            handleCredentialsTap(pos, openOskOnFieldTap);
            return;
        }
        if (ctrl.focusPane() == FocusPane::NewFolderModal && ctrl.newFolderDialog()) {
            if (!isRightClick) handleNewFolderTap(pos, openOskOnFieldTap);
            return;
        }
        handleListTap(pos, isRightClick, fromTouch);
    }

    void BrowserView::handleNewFolderTap(kit2d::Vec2 pos, bool openOskOnFieldTap) {
        const auto& dlg = *ctrl.newFolderDialog();
        const NewFolderLayout layout(lastBounds, dlg, uiTheme);
        if (layout.nameField.contains(pos)) {
            ctrl.focusNewFolderField(NewFolderDialogState::Field::Name, openOskOnFieldTap);
            return;
        }
        if (layout.createBtn.contains(pos)) {
            (void)ctrl.confirmNewFolderModal();
            return;
        }
        if (layout.cancelBtn.contains(pos)) {
            ctrl.cancelNewFolderModal();
            return;
        }
        if (dlg.oskOpen) {
            const KeyboardLayout keyboard(layout.panel.x, layout.keyboardY, layout.panel.width, uiTheme, dlg.oskUpper);
            if (const auto key = keyboard.hitTest(pos)) {
                ctrl.tapNewFolderOskKey(key->first, key->second);
            }
        }
    }

    void BrowserView::handleCredentialsTap(kit2d::Vec2 pos, bool openOskOnFieldTap) {
        const auto& dlg = *ctrl.credentialsDialog();
        const CredentialsLayout layout(lastBounds, dlg, uiTheme);
        if (layout.username.contains(pos)) {
            ctrl.focusCredentialField(CredentialsDialogState::Field::Username, openOskOnFieldTap);
            return;
        }
        if (layout.password.contains(pos)) {
            ctrl.focusCredentialField(CredentialsDialogState::Field::Password, openOskOnFieldTap);
            return;
        }
        if (dlg.showDomain && dlg.advancedOpen && layout.domain.contains(pos)) {
            ctrl.focusCredentialField(CredentialsDialogState::Field::Domain, openOskOnFieldTap);
            return;
        }
        if (dlg.showSaveCredentials && layout.save.contains(pos)) {
            ctrl.toggleSaveCredentials();
            return;
        }
        if (dlg.showDomain && layout.advanced.contains(pos)) {
            ctrl.toggleAdvancedCredentials();
            return;
        }
        if (layout.connect.contains(pos)) {
            ctrl.confirmCredentialsModal();
            return;
        }
        if (layout.cancel.contains(pos)) {
            ctrl.cancelCredentialsModal();
            return;
        }

        if (dlg.oskOpen) {
            const KeyboardLayout keyboard(layout.panel.x, layout.keyboardY, layout.panel.width, uiTheme, dlg);
            if (const auto key = keyboard.hitTest(pos))
                ctrl.tapCredentialsOskKey(key->first, key->second);
        }
    }

    void BrowserView::handleListTap(kit2d::Vec2 pos, bool isRightClick, bool fromTouch) {
        const float bx = static_cast<float>(lastBounds.x);
        const float by = static_cast<float>(lastBounds.y);
        const float bw = static_cast<float>(lastBounds.width);
        const float bh = static_cast<float>(lastBounds.height);
        const auto layout = computeLayout(lastBounds);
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
                        const auto anchor = desktopMouseMode && !fromTouch ? std::optional(pos) : std::nullopt;
                        (void)ctrl.openContextMenuForRow(-1, anchor);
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
            const float railX = layout.listX + layout.listW + layout.pad * 0.75f;
            const ActionsRailLayout rail(layout.contentY, layout.contentH, actions.size());
            for (int i = 0; i < static_cast<int>(actions.size()); ++i) {
                if (pointInRect(pos.x, pos.y, railX + 16.0f, rail.itemY(i), layout.railW - 32.0f, rail.itemH)) {
                    ctrl.activateAction(actions[static_cast<std::size_t>(i)]);
                    return;
                }
            }
        }
    }

} // namespace kitfs::ui
