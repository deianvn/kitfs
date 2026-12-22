#pragma once

#include "Readers.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <unordered_set>

namespace kitfs::archive {

    inline std::uint16_t readU16Le(const std::uint8_t* p) noexcept {
        return static_cast<std::uint16_t>(p[0]) |
               (static_cast<std::uint16_t>(p[1]) << 8);
    }

    inline std::uint32_t readU32Le(const std::uint8_t* p) noexcept {
        return static_cast<std::uint32_t>(p[0]) |
               (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) |
               (static_cast<std::uint32_t>(p[3]) << 24);
    }

    inline std::uint64_t readU64Le(const std::uint8_t* p) noexcept {
        return static_cast<std::uint64_t>(readU32Le(p)) |
               (static_cast<std::uint64_t>(readU32Le(p + 4)) << 32);
    }

    // Normalizes archive path separators and rejects Zip-Slip traversal ("..", absolute paths, drives).
    inline std::optional<std::string> sanitizeArchivePath(std::string_view raw, bool& outEndedWithSlash) {
        outEndedWithSlash = false;
        std::string s(raw);
        std::replace(s.begin(), s.end(), '\\', '/');
        while (!s.empty() && s.front() == '/') {
            s.erase(s.begin());
        }
        if (!s.empty() && s.back() == '/') {
            outEndedWithSlash = true;
            while (!s.empty() && s.back() == '/') {
                s.pop_back();
            }
        }
        if (s.empty()) {
            return std::nullopt;
        }
        // Reject Windows drive prefix like "C:/..."
        if (s.size() >= 2 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':') {
            return std::nullopt;
        }

        std::vector<std::string> segments;
        std::size_t pos = 0;
        while (pos <= s.size()) {
            const auto slash = s.find('/', pos);
            const std::string_view seg = (slash == std::string_view::npos)
                ? std::string_view(s).substr(pos)
                : std::string_view(s).substr(pos, slash - pos);
            if (seg == "..") {
                return std::nullopt; // Zip Slip rejected!
            }
            if (!seg.empty() && seg != ".") {
                segments.emplace_back(seg);
            }
            if (slash == std::string_view::npos) break;
            pos = slash + 1;
        }
        if (segments.empty()) {
            return std::nullopt;
        }

        std::string normalized;
        for (std::size_t i = 0; i < segments.size(); ++i) {
            if (i > 0) normalized.push_back('/');
            normalized += segments[i];
        }
        return normalized;
    }

    inline Uri appendRelativeUriPath(const Uri& baseDir, std::string_view relPath) {
        Uri cur = baseDir;
        std::size_t pos = 0;
        while (pos < relPath.size()) {
            const auto slash = relPath.find('/', pos);
            const std::string_view seg = (slash == std::string_view::npos)
                ? relPath.substr(pos)
                : relPath.substr(pos, slash - pos);
            if (!seg.empty()) {
                cur = cur.child(seg);
            }
            if (slash == std::string_view::npos) break;
            pos = slash + 1;
        }
        return cur;
    }

    // Unified destination writer supporting both fast local filesystem and remote KitFS destinations.
    class DestinationWriter {
    public:
        DestinationWriter(FileSystem& fs, const Uri& destDir)
            : fileSystem(fs), destUri(destDir), localRoot(destDir.toLocalPath()) {}

        Result<void> ensureRoot() {
            if (localRoot.has_value()) {
                std::error_code ec;
                std::filesystem::create_directories(*localRoot, ec);
                if (ec) {
                    return Error::make(ErrorCode::IoError, "Could not create destination folder: " + ec.message());
                }
                return Result<void>::success();
            }
            return fileSystem.mkdir(destUri, true);
        }

        Result<void> makeDirectory(std::string_view relPath) {
            if (localRoot.has_value()) {
                std::error_code ec;
                std::filesystem::create_directories(*localRoot / std::filesystem::path(relPath), ec);
                if (ec) {
                    return Error::make(ErrorCode::IoError, "Failed to create folder: " + ec.message());
                }
                return Result<void>::success();
            }
            return fileSystem.mkdir(appendRelativeUriPath(destUri, relPath), true);
        }

        struct FileSink {
            std::ofstream localOut;
            std::unique_ptr<OutputStream> remoteOut;

            Result<void> write(const std::uint8_t* data, std::size_t len) {
                if (len == 0) return Result<void>::success();
                if (remoteOut) {
                    return remoteOut->writeAll(std::span<const std::uint8_t>(data, len));
                }
                localOut.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
                if (!localOut) {
                    return Error::make(ErrorCode::IoError, "Failed writing extracted file");
                }
                return Result<void>::success();
            }

            Result<void> close() {
                if (remoteOut) {
                    return remoteOut->close();
                }
                localOut.flush();
                if (!localOut) {
                    return Error::make(ErrorCode::IoError, "Failed flushing extracted file");
                }
                localOut.close();
                return Result<void>::success();
            }
        };

        Result<FileSink> createFile(std::string_view relPath) {
            FileSink sink;
            if (localRoot.has_value()) {
                const auto fullPath = *localRoot / std::filesystem::path(relPath);
                std::error_code ec;
                if (fullPath.has_parent_path()) {
                    std::filesystem::create_directories(fullPath.parent_path(), ec);
                    if (ec) {
                        return Error::make(ErrorCode::IoError, "Failed creating parent folder: " + ec.message());
                    }
                }
                sink.localOut.open(fullPath, std::ios::binary | std::ios::trunc);
                if (!sink.localOut) {
                    return Error::make(ErrorCode::IoError, "Could not create extracted file: " + fullPath.string());
                }
                return sink;
            }

            const auto slash = relPath.rfind('/');
            if (slash != std::string_view::npos) {
                const std::string_view parentRel = relPath.substr(0, slash);
                if (createdRemoteDirs.find(std::string(parentRel)) == createdRemoteDirs.end()) {
                    auto mk = fileSystem.mkdir(appendRelativeUriPath(destUri, parentRel), true);
                    if (!mk) return mk.error();
                    createdRemoteDirs.insert(std::string(parentRel));
                }
            }
            auto outRes = fileSystem.openWrite(appendRelativeUriPath(destUri, relPath), WriteMode::Truncate);
            if (!outRes) return outRes.error();
            sink.remoteOut = std::move(*outRes);
            return sink;
        }

        const std::optional<std::filesystem::path>& localRootPath() const noexcept { return localRoot; }

    private:
        FileSystem& fileSystem;
        Uri destUri;
        std::optional<std::filesystem::path> localRoot;
        std::unordered_set<std::string> createdRemoteDirs;
    };

} // namespace kitfs::archive
