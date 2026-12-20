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

    // Register local home/workspace mount by default
    std::filesystem::path startDir = std::filesystem::current_path();
    if (argc > 1) {
        std::string arg = argv[1];
        if (arg.find("://") != std::string::npos) {
            kitfs::MountConfig custom;
            custom.id = "arg";
            custom.label = "Custom Source";
            custom.rootUri = arg;
            custom.requiresCredentials = true;
            (void)fs.addMount(std::move(custom));
        } else {
            startDir = arg;
        }
    }

    {
        kitfs::MountConfig local;
        local.id = "local";
        local.label = "Local Files";
        local.rootUri = kitfs::Uri::fromLocalPath(startDir).toString(false);
        (void)fs.addMount(std::move(local));
    }

    // Optional mounts from environment variables for easy testing of WebDAV / FTP / SMB
    auto addEnvMount = [&](const char* envVar, const char* id, const char* label) {
        if (const char* uri = std::getenv(envVar); uri && uri[0] != '\0') {
            kitfs::MountConfig m;
            m.id = id;
            m.label = label;
            m.rootUri = uri;
            m.requiresCredentials = true;
            (void)fs.addMount(std::move(m));
        }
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

    auto stage = std::make_unique<kitfs::ui::BrowserStage>(app, fs);
    stage->controller().setCallbacks({
        .onOpenFile = [](kitfs::Resource resource) {
            // Host app uses Resource completely protocol-agnostically (no FTP/WebDAV/SMB knowledge!)
            auto st = resource.stat();
            std::cout << "[HostApp] Opened resource: " << resource.displayPath();
            if (st.ok())
                std::cout << " (" << st->size << " bytes)";
            std::cout << std::endl;
        },
        .onRequestClose = [&app]() {
            app.close();
        }
    });

    if (fs.mounts().size() == 1) {
        stage->controller().openPath(fs.mounts().front().rootUri);
    } else {
        stage->controller().openSourcesRoot();
    }

    app.setStage(std::move(stage));
    app.play();
    return 0;
}
