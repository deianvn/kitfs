#include "kitfs/ui/BrowserView.hpp"

#include "view/Layout.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace kitfs::ui {

    BrowserView::BrowserView(FileSystem& fileSystem, BrowserConfig config)
        : ctrl(fileSystem, std::move(config.content), std::move(config.callbacks)),
          uiTheme(config.theme), layoutModeValue(config.layout), flagsValue(config.flags),
          desktopMouseMode(config.desktopMouse) {
        ctrl.setAutoDiscoveryEnabled(config.autoDiscovery);
        ctrl.setAsyncOperationsEnabled(config.asyncOperations);
        ctrl.setShowHiddenFiles(config.showHiddenFiles);
        ctrl.setMode(config.mode);
        ctrl.setHeaderTitle(std::move(config.title));
        if (!config.addSourceLabel.empty()) ctrl.setAddSourceLabel(std::move(config.addSourceLabel));
        if (hasFlag(flagsValue, Flags::START_AT_HOME)) {
            const char* home = std::getenv("HOME");
#if defined(_WIN32)
            if (!home || !*home) home = std::getenv("USERPROFILE");
#endif
            if (home && *home) {
                ctrl.openUri(Uri::fromLocalPath(home));
            }
        }
    }

    void BrowserView::setFlags(Flags flags) {
        flagsValue = flags;
        if (hasFlag(flagsValue, Flags::LOOK_RETRO)) {
            atlas.clearFont();
        } else if (atlas.isReady() && !atlas.usesSmoothFonts()) {
            (void)atlas.setFont({}, 2.0f);
        }
    }

    void BrowserView::prepare() {
        if (atlas.isReady()) return;
        if (hasFlag(flagsValue, Flags::LOOK_RETRO)) {
            atlas.clearFont();
        } else if (!atlas.usesSmoothFonts()) {
            (void)atlas.setFont({}, 2.0f);
        }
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
        const float relativeY = py - layout.listInnerY;
        if (relativeY >= static_cast<float>(ctrl.visibleRowCount()) * layout.rowH)
            return -1;
        const int relIdx = static_cast<int>((relativeY + fractionalScroll()) / layout.rowH);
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
        syncScroll();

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

        // Active overlay
        if (ctrl.focusPane() == FocusPane::SettingsRail) renderSettings(spriteBatch, bounds, layout);

        if (ctrl.focusPane() == FocusPane::BusyModal && ctrl.busyDialog()) {
            renderBusyModal(spriteBatch, bounds);
        } else if (ctrl.focusPane() == FocusPane::ContextMenu && ctrl.contextMenu()) {
            renderContextMenu(spriteBatch, bounds);
        } else if (ctrl.focusPane() == FocusPane::ConflictModal && ctrl.conflictDialog()) {
            renderConflictModal(spriteBatch, bounds);
        } else if (ctrl.focusPane() == FocusPane::CredentialsModal && ctrl.credentialsDialog()) {
            renderCredentialsModal(spriteBatch, bounds);
        } else if (ctrl.focusPane() == FocusPane::NewFolderModal && ctrl.newFolderDialog()) {
            renderNewFolderModal(spriteBatch, bounds);
        } else if (ctrl.focusPane() == FocusPane::DeleteConfirmation && ctrl.deleteConfirmation()) {
            renderDeleteConfirmation(spriteBatch, bounds);
        }
    }

} // namespace kitfs::ui
