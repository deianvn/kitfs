#pragma once

#include "kitfs/FileSystem.hpp"

namespace kitfs::archive {

    struct ZipParsedEntry {
        ArchiveEntryInfo info;
        std::uint16_t method { 0 };
        std::uint16_t flags { 0 };
        std::uint32_t expectedCrc { 0 };
        std::uint64_t localHeaderOffset { 0 };
    };

    struct RarParsedEntry {
        ArchiveEntryInfo info;
        bool isStored { false };
        std::uint64_t dataOffset { 0 };
        bool hasCrc32 { false };
        std::uint32_t expectedCrc32 { 0 };
    };

    Result<std::vector<ZipParsedEntry>> parseZipCentralDirectory(
        const std::filesystem::path& zipPath,
        TextEncoding fallbackEncoding
    );
    Result<ArchiveExtractResult> extractZipLocalFile(
        const std::filesystem::path& zipPath,
        const std::vector<ZipParsedEntry>& entries,
        FileSystem& fs,
        const Uri& outputDir,
        bool createdSubfolder,
        const std::string& subfolderName,
        const ArchiveExtractOptions& options
    );
    Result<std::vector<RarParsedEntry>> parseRarHeaders(
        const std::filesystem::path& rarPath,
        TextEncoding fallbackEncoding
    );
    Result<ArchiveExtractResult> extractStoredRarInProcess(
        const std::filesystem::path& rarPath,
        const std::vector<RarParsedEntry>& entries,
        FileSystem& fs,
        const Uri& outputDir,
        bool createdSubfolder,
        const std::string& subfolderName,
        const ArchiveExtractOptions& options
    );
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
    );
    Result<ArchiveExtractResult> extractCompressedRarViaDesktopTool(
        const std::filesystem::path& rarPath,
        FileSystem& fs,
        const Uri& outputDir,
        bool createdSubfolder,
        const std::string& subfolderName,
        const ArchiveExtractOptions& options,
        std::uint64_t knownTotalEntries,
        std::uint64_t knownTotalBytes
    );

} // namespace kitfs::archive
