#include "kitfs/FileSystem.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>

namespace kitfs {

    namespace {
        std::filesystem::path makeUniqueTempPath(std::string_view filenameHint, const std::filesystem::path& cacheDirectory) {
            static std::atomic<std::uint64_t> counter { 0 };
            std::error_code ec;
            std::filesystem::path base = cacheDirectory;
            if (const char* envTmp = std::getenv("TMPDIR"); base.empty() && envTmp && envTmp[0] != '\0') {
                base = envTmp;
            }
            if (base.empty()) {
                base = std::filesystem::temp_directory_path(ec);
                if (ec || base.empty())
                    base = "/tmp";
            }
            const auto dir = base / "kitfs-cache";
            std::filesystem::create_directories(dir, ec);

            std::string safeName;
            for (char c : filenameHint) {
                if (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')
                    safeName.push_back(c);
                else
                    safeName.push_back('_');
            }
            if (safeName.empty())
                safeName = "resource.bin";

            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            const auto id = ++counter;
            return dir / (std::to_string(now) + "_" + std::to_string(id) + "_" + safeName);
        }
    }

    Result<MaterializedFile> FileSystem::materializeToLocalFile(const Uri& target, const std::filesystem::path& cacheDirectory) {
        auto backend = backendForScheme(target.scheme());
        if (!backend) {
            return Error::make(
                ErrorCode::UnsupportedProtocol,
                "No backend registered for scheme '" + target.scheme() + "'"
            );
        }

        if (auto native = backend->nativeLocalPath(target); native.has_value()) {
            auto st = stat(target);
            if (!st)
                return st.error();
            if (st->isDirectory())
                return Error::make(ErrorCode::IsADirectory, "Cannot materialize a directory to a file");
            return MaterializedFile(*native, false);
        }

        auto inRes = openRead(target);
        if (!inRes)
            return inRes.error();

        const auto tempPath = makeUniqueTempPath(target.filename(), cacheDirectory);
        std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
        if (!out)
            return Error::make(ErrorCode::IoError, "Failed to create temporary cache file");

        std::array<char, 65536> buf {};
        while (true) {
            auto r = (*inRes)->read(buf.data(), buf.size());
            if (!r) {
                out.close();
                std::error_code ec;
                std::filesystem::remove(tempPath, ec);
                return r.error();
            }
            if (r.value() == 0)
                break;
            out.write(buf.data(), static_cast<std::streamsize>(r.value()));
            if (!out) {
                out.close();
                std::error_code ec;
                std::filesystem::remove(tempPath, ec);
                return Error::make(ErrorCode::IoError, "Failed while writing temporary cache file");
            }
        }
        out.close();
        return MaterializedFile(tempPath, true);
    }

} // namespace kitfs
