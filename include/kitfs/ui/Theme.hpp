#pragma once

#include <kit2d/core/RenderTypes.hpp>

namespace kitfs::ui {

    struct Theme {
        kit2d::Color background { 10, 15, 26, 255 };
        kit2d::Color headerBg { 15, 23, 40, 255 };
        kit2d::Color panelBg { 14, 21, 36, 255 };
        kit2d::Color panelBorder { 42, 62, 92, 255 };
        kit2d::Color panelBorderFocused { 92, 225, 245, 255 };

        kit2d::Color rowIdle { 18, 27, 45, 255 };
        kit2d::Color rowAlt { 21, 31, 52, 255 };
        kit2d::Color rowFocused { 30, 58, 92, 255 };
        kit2d::Color rowSelected { 28, 72, 64, 255 };
        kit2d::Color rowSelectedFocused { 38, 98, 92, 255 };
        kit2d::Color rowCutTint { 255, 184, 92, 255 };

        kit2d::Color actionIdle { 22, 33, 54, 255 };
        kit2d::Color actionFocused { 40, 82, 128, 255 };
        kit2d::Color actionActive { 35, 102, 88, 255 };
        kit2d::Color actionDisabled { 16, 22, 35, 255 };

        kit2d::Color accent { 92, 225, 245, 255 };
        kit2d::Color accentWarm { 255, 184, 92, 255 };
        kit2d::Color success { 102, 232, 162, 255 };
        kit2d::Color danger { 255, 108, 124, 255 };

        kit2d::Color textPrimary { 235, 244, 255, 255 };
        kit2d::Color textSecondary { 165, 188, 214, 255 };
        kit2d::Color textMuted { 106, 128, 156, 255 };
        kit2d::Color textDisabled { 72, 88, 110, 255 };

        kit2d::Color badgeLocal { 78, 186, 140, 255 };
        kit2d::Color badgeWebDav { 92, 178, 250, 255 };
        kit2d::Color badgeFtp { 242, 168, 86, 255 };
        kit2d::Color badgeSmb { 186, 134, 250, 255 };

        kit2d::Color modalScrim { 4, 8, 16, 205 };
        kit2d::Color modalBg { 18, 28, 46, 255 };
        kit2d::Color inputBg { 10, 16, 28, 255 };

        float rowHeight { 48.0f };
        float actionRailWidth { 268.0f };
        float headerHeight { 84.0f };
        float footerHeight { 52.0f };
        float padding { 20.0f };
        // Zero preserves the built-in type hierarchy; positive values use one size throughout.
        float textScale { 0.0f };
    };

} // namespace kitfs::ui
