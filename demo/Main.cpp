#include <kit2d/GameMain.hpp>
#include <kit2d/core.hpp>
#include <kit2d/scene.hpp>

#include <kitfs/kitfs.hpp>
#include <kitfs/ui/ui.hpp>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

int kit2d::gameMain(int argc, char** argv) {
    kitfs::FileSystem fs;

    auto mount = [&](const char* id, const char* label, const std::string& uri, bool remote) {
        kitfs::MountConfig source;
        source.id = id;
        source.label = label;
        source.rootUri = uri;
        source.requiresCredentials = remote;
        auto added = fs.addMount(std::move(source));
        if (!added) std::cerr << label << ": " << added.error().message << '\n';
        return added.ok();
    };

    std::filesystem::path startDir = std::filesystem::current_path();
    if (argc > 1) {
        std::string arg = argv[1];
        if (arg.find("://") != std::string::npos) {
            if (!mount("arg", "Custom Source", arg, true)) return 1;
        } else {
            startDir = arg;
        }
    }

    const auto local = kitfs::Uri::fromLocalPath(startDir).toString(false);
    if (!mount("local", "Local Files", local, false)) return 1;

    // Optional mounts from environment variables for easy testing of WebDAV / FTP / SMB
    auto addEnvMount = [&](const char* envVar, const char* id, const char* label) {
        if (const char* uri = std::getenv(envVar); uri && uri[0] != '\0') mount(id, label, uri, true);
    };
    addEnvMount("KITFS_WEBDAV_URL", "webdav", "WebDAV Share");
    addEnvMount("KITFS_FTP_URL", "ftp", "FTP Server");
    addEnvMount("KITFS_SMB_URL", "smb", "SMB Share");

    kit2d::Kit kit {
        kit2d::Flags::INIT_VIDEO | kit2d::Flags::INIT_EVENTS | kit2d::Flags::INIT_GAMECONTROLLER
    };
    kit2d::Window window {
        "KitFS - TV File Browser & Editor",
        kit2d::Flags::WINDOWPOS_CENTERED,
        kit2d::Flags::WINDOWPOS_CENTERED,
        1280,
        720,
        kit2d::gameWindowFlags()
    };
    kit2d::Application app { window };

    kitfs::ui::BrowserConfig config;
    config.desktopMouse = kit2d::deviceFormFactor() == kit2d::DeviceFormFactor::Desktop;
    config.callbacks.onOpenFile = [](kitfs::Resource file) {
        std::cout << "Opened: " << file.displayPath() << '\n';
    };
    config.callbacks.onRequestClose = [&app] { app.close(); };
    config.callbacks.onCopyPathToClipboard = kit2d::setClipboardText;
    auto stage = std::make_unique<kitfs::ui::BrowserStage>(app, fs, std::move(config));

    if (fs.mounts().size() == 1) {
        if (!stage->controller().openPath(local)) return 1;
    } else {
        stage->controller().openSourcesRoot();
    }

    app.setStage(std::move(stage));
    app.play();
    return 0;
}
