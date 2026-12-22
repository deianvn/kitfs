#pragma once

#include "TestHarness.hpp"

#include "kitfs/kitfs.hpp"
#include "kitfs/ui/ui.hpp"
#include <kit2d/core/BitmapFont.hpp>

#if KITFS_TEST_EXTERNAL_BACKEND
#include <kit2d/platform/Backend.hpp>
#include <kit2d/scene.hpp>
#endif

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_set>

using namespace kitfs;
using namespace kitfs::ui;

namespace {

    struct TempDir {
        std::filesystem::path root;

        TempDir() {
            static std::atomic<int> counter { 0 };
            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            root = std::filesystem::temp_directory_path() /
                ("kitfs-ui-test-" + std::to_string(now) + "-" + std::to_string(++counter));
            std::filesystem::create_directories(root);
        }

        ~TempDir() {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    };

} // namespace
