#include "kitfs/Archive.hpp"
#include "kitfs/FileSystem.hpp"

#include "archive/Readers.hpp"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <algorithm>
#include <cctype>

namespace kitfs {

    namespace {

        std::string toLowerAscii(std::string_view sv) {
            std::string out(sv);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        bool isJunkMetadataEntry(std::string_view normalizedPath) noexcept {
            if (normalizedPath == "__MACOSX" || normalizedPath.rfind("__MACOSX/", 0) == 0) {
                return true;
            }
            const auto slash = normalizedPath.rfind('/');
            const std::string_view base = (slash == std::string_view::npos)
                ? normalizedPath
                : normalizedPath.substr(slash + 1);
            if (base == ".DS_Store" || base == "Thumbs.db" || base.rfind("._", 0) == 0) {
                return true;
            }
            return false;
        }

    } // namespace

    ArchiveFormat detectArchiveFormat(std::string_view filename) noexcept {
        const auto dot = filename.rfind('.');
        if (dot == std::string_view::npos || dot + 1 >= filename.size()) {
            return ArchiveFormat::Unknown;
        }
        const std::string ext = toLowerAscii(filename.substr(dot));
        if (ext == ".zip") return ArchiveFormat::Zip;
        if (ext == ".rar") return ArchiveFormat::Rar;
        return ArchiveFormat::Unknown;
    }

    bool isSupportedArchiveName(std::string_view filename) noexcept {
        return detectArchiveFormat(filename) != ArchiveFormat::Unknown;
    }

    std::string archiveStemName(std::string_view filename) {
        std::string name(filename);
        const auto dot = name.rfind('.');
        if (dot != std::string::npos && dot > 0) {
            name.resize(dot);
        }
        // Strip multi-part suffix like ".part1" / ".part01" from "Movie.part01.rar"
        const auto partDot = name.rfind('.');
        if (partDot != std::string::npos && partDot > 0) {
            const std::string suffix = toLowerAscii(std::string_view(name).substr(partDot + 1));
            if (suffix.rfind("part", 0) == 0 && suffix.size() > 4) {
                bool allDigits = true;
                for (std::size_t i = 4; i < suffix.size(); ++i) {
                    if (!std::isdigit(static_cast<unsigned char>(suffix[i]))) {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits) {
                    name.resize(partDot);
                }
            }
        }
        return name.empty() ? "Extracted" : name;
    }

    std::optional<std::string> detectSingleTopLevelFolder(const std::vector<ArchiveEntryInfo>& entries) {
        std::string singleTop;
        bool sawAnyValid = false;

        for (const auto& entry : entries) {
            if (entry.path.empty() || isJunkMetadataEntry(entry.path)) {
                continue;
            }
            sawAnyValid = true;
            const auto slash = entry.path.find('/');
            if (slash == std::string::npos) {
                if (!entry.isDirectory) {
                    // A loose file directly at the archive root -> needs a subfolder!
                    return std::nullopt;
                }
                if (singleTop.empty()) {
                    singleTop = entry.path;
                } else if (singleTop != entry.path) {
                    return std::nullopt;
                }
            } else {
                const std::string top = entry.path.substr(0, slash);
                if (singleTop.empty()) {
                    singleTop = top;
                } else if (singleTop != top) {
                    return std::nullopt;
                }
            }
        }

        if (!sawAnyValid || singleTop.empty()) {
            return std::nullopt;
        }
        return singleTop;
    }

    Result<std::vector<ArchiveEntryInfo>> listArchiveEntries(
        FileSystem& fs,
        const Uri& archiveUri,
        std::optional<TextEncoding> encodingOverride
    ) {
        const TextEncoding enc = encodingOverride.value_or(fs.effectiveFilenameEncodingForUri(archiveUri));
        const std::string displayName = decodeFilenameToUtf8(archiveUri.filename(), enc);
        const ArchiveFormat fmt = detectArchiveFormat(displayName);
        if (fmt == ArchiveFormat::Unknown) {
            return Error::make(ErrorCode::UnsupportedOperation, "Unsupported archive format: " + displayName);
        }

        auto mat = fs.materializeToLocalFile(archiveUri);
        if (!mat) return mat.error();

        if (fmt == ArchiveFormat::Zip) {
            auto parsed = archive::parseZipCentralDirectory(mat->path(), enc);
            if (!parsed) return parsed.error();
            std::vector<ArchiveEntryInfo> out;
            out.reserve(parsed->size());
            for (auto& e : *parsed) out.push_back(std::move(e.info));
            return out;
        }

        auto parsed = archive::parseRarHeaders(mat->path(), enc);
        if (!parsed) return parsed.error();
        std::vector<ArchiveEntryInfo> out;
        out.reserve(parsed->size());
        for (auto& e : *parsed) out.push_back(std::move(e.info));
        return out;
    }

    Result<ArchiveExtractResult> extractArchive(
        FileSystem& fs,
        const Uri& archiveUri,
        const Uri& destinationDirectory,
        const ArchiveExtractOptions& options
    ) {
        const TextEncoding enc = options.fallbackFilenameEncoding.value_or(
            fs.effectiveFilenameEncodingForUri(archiveUri)
        );
        const std::string displayName = decodeFilenameToUtf8(archiveUri.filename(), enc);
        const ArchiveFormat fmt = detectArchiveFormat(displayName);
        if (fmt == ArchiveFormat::Unknown) {
            return Error::make(ErrorCode::UnsupportedOperation, "Unsupported archive format: " + displayName);
        }

        auto mat = fs.materializeToLocalFile(archiveUri);
        if (!mat) return mat.error();

        auto resolveOutputDir = [&](const std::vector<ArchiveEntryInfo>& infos,
                                    Uri& outDir,
                                    bool& createdSub,
                                    std::string& subName) {
            outDir = destinationDirectory;
            createdSub = false;
            subName.clear();
            if (options.mode == ExtractMode::AutoSubfolder) {
                if (auto existingTop = detectSingleTopLevelFolder(infos); existingTop.has_value()) {
                    // Archive already wraps all contents in one top-level folder -> extract directly here!
                    subName = *existingTop;
                } else {
                    // Loose files or multiple top-level items -> create <archive_stem>/ subfolder!
                    subName = archiveStemName(displayName);
                    outDir = destinationDirectory.child(subName);
                    createdSub = true;
                }
            }
        };

        if (fmt == ArchiveFormat::Zip) {
            auto parsed = archive::parseZipCentralDirectory(mat->path(), enc);
            if (!parsed) return parsed.error();

            std::vector<ArchiveEntryInfo> infos;
            infos.reserve(parsed->size());
            for (const auto& e : *parsed) infos.push_back(e.info);

            Uri outDir;
            bool createdSub = false;
            std::string subName;
            resolveOutputDir(infos, outDir, createdSub, subName);

            return archive::extractZipLocalFile(
                mat->path(), *parsed, fs, outDir, createdSub, subName, options
            );
        }

        // RAR archive
        auto parsed = archive::parseRarHeaders(mat->path(), enc);
        if (!parsed) return parsed.error();

        std::vector<ArchiveEntryInfo> infos;
        infos.reserve(parsed->size());
        bool allStored = true;
        std::uint64_t totalBytes = 0;
        for (const auto& e : *parsed) {
            infos.push_back(e.info);
            if (!e.info.isDirectory) {
                totalBytes += e.info.uncompressedSize;
                if (!e.isStored) allStored = false;
            }
        }

        Uri outDir;
        bool createdSub = false;
        std::string subName;
        resolveOutputDir(infos, outDir, createdSub, subName);

        if (allStored) {
            return archive::extractStoredRarInProcess(
                mat->path(), *parsed, fs, outDir, createdSub, subName, options
            );
        }

#if defined(KITFS_HAS_LIBARCHIVE) && KITFS_HAS_LIBARCHIVE
        return archive::extractViaLibArchive(
            mat->path(), fs, outDir, createdSub, subName, enc, options, parsed->size(), totalBytes
        );
#elif !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_IPHONE) && !defined(__ANDROID__)
        return archive::extractCompressedRarViaDesktopTool(
            mat->path(), fs, outDir, createdSub, subName, options, parsed->size(), totalBytes
        );
#else
        (void)totalBytes;
        return Error::make(
            ErrorCode::UnsupportedOperation,
            "Compressed RAR extraction requires building KitFS with libarchive enabled"
        );
#endif
    }

} // namespace kitfs
