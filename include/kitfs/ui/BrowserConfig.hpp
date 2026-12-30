#pragma once

#include "BrowserCallbacks.hpp"
#include "BrowserOptions.hpp"
#include "BrowserState.hpp"
#include "Theme.hpp"

namespace kitfs::ui {

    enum class LayoutMode { Auto, Tv, Phone };

    // Initial configuration for both the embedded view and the drop-in stage.
    // The content policy can be replaced independently with controller().setOptions().
    struct BrowserConfig {
        BrowserOptions content;
        BrowserCallbacks callbacks;
        Theme theme;
        LayoutMode layout { LayoutMode::Auto };
        BrowserMode mode { BrowserMode::BrowseFiles };
        Flags flags { Flags::LOOK_MODERN };
        std::string title { "KITFS" };
        std::string addSourceLabel;
        bool desktopMouse { false };
        bool showHiddenFiles { false };
        bool autoDiscovery { true };
        bool asyncOperations { true };
    };

} // namespace kitfs::ui
