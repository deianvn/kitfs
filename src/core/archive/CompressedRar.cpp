#include "Output.hpp"

#if defined(KITFS_HAS_LIBARCHIVE) && KITFS_HAS_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <unordered_set>

namespace kitfs::archive {

#if defined(KITFS_HAS_LIBARCHIVE) && KITFS_HAS_LIBARCHIVE
    Result<ArchiveExtractResult> extractViaLibArchive(
        const std::filesystem::path& archivePath,
        FileSystem& fs,
        const Uri& outputDir,
        bool createdSubfolder,
        const std::string& subfolderName,
        TextEncoding fallbackEncoding,
        const ArchiveExtractOptions& options,
        std::uint64_t knownTotalEntries,
        std::uint64_t knownTotalBytes
    ) {
        struct archive* a = archive_read_new();
        archive_read_support_format_rar(a);
        archive_read_support_format_rar5(a);
        archive_read_support_format_zip(a);
        archive_read_support_filter_all(a);

        struct Guard {
            struct archive* ar;
            ~Guard() { archive_read_free(ar); }
        } guard { a };

        if (archive_read_open_filename(a, archivePath.c_str(), 65536) != ARCHIVE_OK) {
            return Error::make(ErrorCode::IoError, archive_error_string(a) ? archive_error_string(a) : "Failed opening archive");
        }

        DestinationWriter writer(fs, outputDir);
        if (auto r = writer.ensureRoot(); !r) return r.error();

        ArchiveExtractResult result;
        result.outputDirectory = outputDir;
        result.createdSubfolder = createdSubfolder;
        result.subfolderName = subfolderName;

        ArchiveExtractProgress prog;
        prog.totalEntries = knownTotalEntries;
        prog.totalBytes = knownTotalBytes;

        struct archive_entry* entry = nullptr;
        std::vector<std::uint8_t> buf(65536u);
        while (true) {
            const int r = archive_read_next_header(a, &entry);
            if (r == ARCHIVE_EOF) break;
            if (r != ARCHIVE_OK && r != ARCHIVE_WARN) {
                return Error::make(ErrorCode::IoError, archive_error_string(a) ? archive_error_string(a) : "Failed reading archive header");
            }
            const char* rawName = archive_entry_pathname(entry);
            if (!rawName) continue;
            const std::string decoded = decodeFilenameToUtf8(rawName, fallbackEncoding);
            bool endedSlash = false;
            auto safe = sanitizeArchivePath(decoded, endedSlash);
            if (!safe.has_value()) continue;

            prog.currentEntry = *safe;
            if (options.onProgress && !options.onProgress(prog)) {
                return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
            }

            const bool isDir = endedSlash || (archive_entry_filetype(entry) == AE_IFDIR);
            if (isDir) {
                if (auto mk = writer.makeDirectory(*safe); !mk) return mk.error();
                ++result.extractedDirectories;
                ++prog.entriesCompleted;
                continue;
            }

            auto sinkRes = writer.createFile(*safe);
            if (!sinkRes) return sinkRes.error();
            auto sink = std::move(*sinkRes);

            while (true) {
                const la_ssize_t n = archive_read_data(a, buf.data(), buf.size());
                if (n < 0) {
                    return Error::make(ErrorCode::IoError, archive_error_string(a) ? archive_error_string(a) : "Failed decompressing archive entry");
                }
                if (n == 0) break;
                if (auto w = sink.write(buf.data(), static_cast<std::size_t>(n)); !w) return w.error();
                prog.bytesCompleted += static_cast<std::uint64_t>(n);
                result.extractedBytes += static_cast<std::uint64_t>(n);
                if (options.onProgress && !options.onProgress(prog)) {
                    return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                }
            }
            if (auto c = sink.close(); !c) return c.error();
            ++result.extractedFiles;
            ++prog.entriesCompleted;
        }
        return result;
    }
#endif

#if !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_IPHONE) && !defined(__ANDROID__)
    int runCommandArgv(const std::vector<std::string>& argv) {
        if (argv.empty()) return -1;
        const pid_t pid = fork();
        if (pid < 0) return -1;
        if (pid == 0) {
            std::vector<char*> cargs;
            cargs.reserve(argv.size() + 1);
            for (const auto& s : argv) cargs.push_back(const_cast<char*>(s.c_str()));
            cargs.push_back(nullptr);
            // Silence child stdout/stderr
            if (FILE* devnull = std::fopen("/dev/null", "wb")) {
                dup2(fileno(devnull), STDOUT_FILENO);
                dup2(fileno(devnull), STDERR_FILENO);
                std::fclose(devnull);
            }
            execvp(cargs[0], cargs.data());
            _exit(127);
        }
        int status = 0;
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) return -1;
        }
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

    std::string findDesktopRarExtractor() {
        static constexpr std::array<const char*, 5> kCandidates {
            "/usr/bin/bsdtar", "bsdtar", "unrar", "7zz", "7z"
        };
        for (const char* tool : kCandidates) {
            if (tool[0] == '/') {
                if (access(tool, X_OK) == 0) return tool;
            } else {
                if (const char* pathEnv = std::getenv("PATH")) {
                    std::string_view psv(pathEnv);
                    std::size_t pos = 0;
                    while (pos <= psv.size()) {
                        const auto colon = psv.find(':', pos);
                        const std::string_view dir = (colon == std::string_view::npos)
                            ? psv.substr(pos)
                            : psv.substr(pos, colon - pos);
                        if (!dir.empty()) {
                            const std::string full = std::string(dir) + "/" + tool;
                            if (access(full.c_str(), X_OK) == 0) return full;
                        }
                        if (colon == std::string_view::npos) break;
                        pos = colon + 1;
                    }
                }
            }
        }
        return {};
    }

    Result<ArchiveExtractResult> extractCompressedRarViaDesktopTool(
        const std::filesystem::path& rarPath,
        FileSystem& fs,
        const Uri& outputDir,
        bool createdSubfolder,
        const std::string& subfolderName,
        const ArchiveExtractOptions& options,
        std::uint64_t knownTotalEntries,
        std::uint64_t knownTotalBytes
    ) {
        const std::string tool = findDesktopRarExtractor();
        if (tool.empty()) {
            return Error::make(
                ErrorCode::UnsupportedOperation,
                "Compressed RAR extraction requires libarchive, bsdtar, unrar, or 7z"
            );
        }

        // Stage into an isolated temp directory first so we verify every extracted path cleanly
        // and can write to either Local OR remote (SMB/WebDAV/FTP) KitFS destinations!
        std::random_device rd;
        const auto stageDir = std::filesystem::temp_directory_path() /
            ("kitfs_rar_extract_" + std::to_string(rd()) + "_" + std::to_string(getpid()));
        std::error_code ec;
        std::filesystem::create_directories(stageDir, ec);
        if (ec) {
            return Error::make(ErrorCode::IoError, "Could not create temp staging directory: " + ec.message());
        }
        struct StageCleanup {
            std::filesystem::path p;
            ~StageCleanup() {
                std::error_code ignored;
                std::filesystem::remove_all(p, ignored);
            }
        } cleanup { stageDir };

        ArchiveExtractProgress prog;
        prog.totalEntries = knownTotalEntries;
        prog.totalBytes = knownTotalBytes;
        prog.currentEntry = "Decompressing RAR archive...";
        if (options.onProgress && !options.onProgress(prog)) {
            return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
        }

        const std::string base = std::filesystem::path(tool).filename().string();
        std::vector<std::string> argv;
        if (base == "bsdtar") {
            argv = { tool, "-xf", rarPath.string(), "-C", stageDir.string() };
        } else if (base == "unrar") {
            argv = { tool, "x", "-o+", "-y", rarPath.string(), stageDir.string() + "/" };
        } else {
            // 7z / 7zz
            argv = { tool, "x", "-y", "-o" + stageDir.string(), rarPath.string() };
        }

        const int rc = runCommandArgv(argv);
        if (rc != 0) {
            return Error::make(
                ErrorCode::IoError,
                "RAR extraction failed (" + base + " exited with code " + std::to_string(rc) + ")"
            );
        }

        DestinationWriter writer(fs, outputDir);
        if (auto r = writer.ensureRoot(); !r) return r.error();

        ArchiveExtractResult result;
        result.outputDirectory = outputDir;
        result.createdSubfolder = createdSubfolder;
        result.subfolderName = subfolderName;

        std::vector<std::uint8_t> buf(65536u);
        for (auto it = std::filesystem::recursive_directory_iterator(stageDir, ec);
             !ec && it != std::filesystem::recursive_directory_iterator();
             it.increment(ec)) {
            const auto rel = std::filesystem::relative(it->path(), stageDir, ec).generic_string();
            if (ec || rel.empty()) continue;
            bool endedSlash = false;
            auto safe = sanitizeArchivePath(rel, endedSlash);
            if (!safe.has_value()) continue;

            prog.currentEntry = *safe;
            if (options.onProgress && !options.onProgress(prog)) {
                return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
            }

            if (it->is_directory(ec)) {
                if (auto mk = writer.makeDirectory(*safe); !mk) return mk.error();
                ++result.extractedDirectories;
                ++prog.entriesCompleted;
                continue;
            }
            if (!it->is_regular_file(ec)) continue;

            std::ifstream src(it->path(), std::ios::binary);
            if (!src) return Error::make(ErrorCode::IoError, "Could not read staged extracted file");
            auto sinkRes = writer.createFile(*safe);
            if (!sinkRes) return sinkRes.error();
            auto sink = std::move(*sinkRes);

            while (src) {
                src.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
                const auto got = static_cast<std::size_t>(src.gcount());
                if (got == 0) break;
                if (auto w = sink.write(buf.data(), got); !w) return w.error();
                prog.bytesCompleted += got;
                result.extractedBytes += got;
                if (options.onProgress && !options.onProgress(prog)) {
                    return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                }
            }
            if (auto c = sink.close(); !c) return c.error();
            ++result.extractedFiles;
            ++prog.entriesCompleted;
        }

        if (options.onProgress) {
            prog.entriesCompleted = std::max(prog.entriesCompleted, prog.totalEntries);
            prog.bytesCompleted = std::max(prog.bytesCompleted, prog.totalBytes);
            (void)options.onProgress(prog);
        }
        return result;
    }
#endif

} // namespace kitfs::archive
