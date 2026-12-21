#pragma once

#include <kit2d/scene/Application.hpp>
#include <kit2d/scene/Stage.hpp>

#include "BrowserView.hpp"

namespace kitfs::ui {

    // Ready-to-use kit2d::Stage wrapping BrowserView with a 1280x720 TV Fit viewport.
    class BrowserStage : public kit2d::Stage {
    public:
        BrowserStage(
            kit2d::Application& application,
            FileSystem& fileSystem,
            Theme theme = {},
            float worldWidth = 1280.0f,
            float worldHeight = 720.0f,
            BrowserOptions options = {}
        );

        BrowserStage(
            FileSystem& fileSystem,
            Theme theme = {},
            float worldWidth = 1280.0f,
            float worldHeight = 720.0f,
            BrowserOptions options = {}
        );

        void prepare() override;
        void update(float deltaTime) override;
        void render(kit2d::SpriteBatch& spriteBatch) override;

        BrowserView& view() noexcept { return browserView; }
        const BrowserView& view() const noexcept { return browserView; }
        BrowserController& controller() noexcept { return browserView.controller(); }
        const BrowserController& controller() const noexcept { return browserView.controller(); }

    private:
        BrowserView browserView;
        int stageWidth { 1280 };
        int stageHeight { 720 };
    };

} // namespace kitfs::ui
