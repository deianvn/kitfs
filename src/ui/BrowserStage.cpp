#include "kitfs/ui/BrowserStage.hpp"

namespace kitfs::ui {

    BrowserStage::BrowserStage(
        kit2d::Application& application,
        FileSystem& fileSystem,
        Theme theme,
        float worldWidth,
        float worldHeight,
        BrowserOptions options
    )
        : Stage(application, kit2d::Viewport { worldWidth, worldHeight, kit2d::Viewport::Fit }),
          browserView(fileSystem, theme, std::move(options)),
          stageWidth(static_cast<int>(worldWidth)),
          stageHeight(static_cast<int>(worldHeight)) {}

    BrowserStage::BrowserStage(
        FileSystem& fileSystem,
        Theme theme,
        float worldWidth,
        float worldHeight,
        BrowserOptions options
    )
        : Stage(kit2d::Viewport { worldWidth, worldHeight, kit2d::Viewport::Fit }),
          browserView(fileSystem, theme, std::move(options)),
          stageWidth(static_cast<int>(worldWidth)),
          stageHeight(static_cast<int>(worldHeight)) {}

    void BrowserStage::prepare() {
        browserView.prepare();
        browserView.controller().setAsyncOperationsEnabled(true);
    }

    void BrowserStage::update(float deltaTime) {
        browserView.update(getInput(), deltaTime, &getViewport());
    }

    void BrowserStage::render(kit2d::SpriteBatch& spriteBatch) {
        browserView.render(spriteBatch, kit2d::Rect { 0, 0, stageWidth, stageHeight });
    }

} // namespace kitfs::ui
