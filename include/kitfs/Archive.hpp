#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Encoding.hpp"
#include "Types.hpp"
#include "Uri.hpp"

namespace kitfs {

    class FileSystem;

    enum class ArchiveFormat {
        Unknown = 0,
        Zip,
        Rar
    };

    enum class ExtractMode {
        Here,          // Extract directly into destinationDirectory
        AutoSubfolder  // If archive has 1 top-level directory -> extract here; else -> extract into <archive_stem>/
    };

    struct ArchiveEntryInfo {
        std::string path; // Normalized relative UTF-8 path (forward slashes, no leading slash or '..')
        std::uint64_t uncompressedSize { 0 };
        std::uint64_t compressedSize { 0 };
        bool isDirectory { false };
        bool isEncrypted { false };
    };

    struct ArchiveExtractProgress {
        std::string currentEntry;
        std::uint64_t entriesCompleted { 0 };
        std::uint64_t totalEntries { 0 };
        std::uint64_t bytesCompleted { 0 };
        std::uint64_t totalBytes { 0 };
    };

    struct ArchiveExtractOptions {
        ExtractMode mode { ExtractMode::Here };
        std::optional<TextEncoding> fallbackFilenameEncoding;
        // Return false to cancel extraction cleanly (returns ErrorCode::Cancelled).
        std::function<bool(const ArchiveExtractProgress&)> onProgress;
    };

    struct ArchiveExtractResult {
        Uri outputDirectory;
        bool createdSubfolder { false };
        std::string subfolderName;
        std::uint64_t extractedFiles { 0 };
        std::uint64_t extractedDirectories { 0 };
        std::uint64_t extractedBytes { 0 };
    };

    struct ArchiveCreateOptions {
        std::function<bool(const ArchiveExtractProgress&)> onProgress;
        int compressionLevel { 6 };
    };
    struct ArchiveCreateResult {
        Uri archiveUri;
        std::uint64_t files { 0 }, directories { 0 }, uncompressedBytes { 0 };
    };

    // Stream a new DEFLATE ZIP through KitFS. Never overwrites an existing file.
    // Classic ZIP limits apply (4 GiB per archive, 65,535 entries).
    Result<ArchiveCreateResult> createZipArchive(FileSystem& fs, const std::vector<Uri>& sources,
        const Uri& destination, const ArchiveCreateOptions& options = {});

    ArchiveFormat detectArchiveFormat(std::string_view filename) noexcept;
    bool isSupportedArchiveName(std::string_view filename) noexcept;
    std::string archiveStemName(std::string_view filename);

    // Inspects archive entries (ignoring macOS __MACOSX / .DS_Store metadata) and returns the
    // single shared top-level folder name if one exists; otherwise returns std::nullopt
    // (indicating AutoSubfolder should wrap extracted contents in <archive_stem>/).
    std::optional<std::string> detectSingleTopLevelFolder(const std::vector<ArchiveEntryInfo>& entries);

    // Lists all entries in a ZIP or RAR archive (local or remote KitFS URI).
    Result<std::vector<ArchiveEntryInfo>> listArchiveEntries(
        FileSystem& fs,
        const Uri& archiveUri,
        std::optional<TextEncoding> encodingOverride = std::nullopt
    );

    // Extracts a ZIP or RAR archive (local or remote KitFS URI) into destinationDirectory
    // (local or remote KitFS URI).
    Result<ArchiveExtractResult> extractArchive(
        FileSystem& fs,
        const Uri& archiveUri,
        const Uri& destinationDirectory,
        const ArchiveExtractOptions& options = {}
    );

} // namespace kitfs
