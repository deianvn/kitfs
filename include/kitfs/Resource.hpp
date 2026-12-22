#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Archive.hpp"
#include "Stream.hpp"
#include "Types.hpp"
#include "Uri.hpp"

namespace kitfs {

    class FileSystem;

    // RAII handle to a local filesystem path representing a resource.
    // For local resources this points directly at the original file (not deleted on destruction).
    // For remote resources (FTP/WebDAV/SMB) it downloads to a temporary cache file and removes it
    // automatically when destroyed. Host apps can hand this path directly to legacy C libraries
    // or emulator cores without knowing the underlying protocol.
    class MaterializedFile {
    public:
        MaterializedFile() = default;
        MaterializedFile(std::filesystem::path path, bool temporary);
        MaterializedFile(const MaterializedFile&) = delete;
        MaterializedFile& operator=(const MaterializedFile&) = delete;
        MaterializedFile(MaterializedFile&& other) noexcept;
        MaterializedFile& operator=(MaterializedFile&& other) noexcept;
        ~MaterializedFile();

        const std::filesystem::path& path() const noexcept { return filePath; }
        bool isTemporary() const noexcept { return isTemp; }
        bool valid() const noexcept { return !filePath.empty(); }

    private:
        void cleanup() noexcept;
        std::filesystem::path filePath;
        bool isTemp { false };
    };

    // Protocol-agnostic handle to any file or directory managed by KitFS.
    // The owning FileSystem must outlive this handle and any asynchronous work using it.
    class Resource {
    public:
        Resource() = default;
        Resource(FileSystem* fs, Uri uri);

        bool valid() const noexcept { return fileSystem != nullptr && resourceUri.isValid(); }
        explicit operator bool() const noexcept { return valid(); }

        const Uri& uri() const noexcept { return resourceUri; }
        std::string uriString() const { return resourceUri.toString(false); }
        std::string displayPath() const;
        std::string name() const { return resourceUri.filename(); }
        std::string displayName() const;

        Resource parent() const;
        Resource child(std::string_view childName) const;

        Result<Entry> stat() const;
        Result<bool> exists() const;
        Result<bool> isDirectory() const;
        Result<bool> isFile() const;

        Result<std::vector<Entry>> list() const;
        Result<std::vector<Resource>> listResources() const;

        Result<std::unique_ptr<InputStream>> openRead() const;
        Result<std::unique_ptr<OutputStream>> openWrite(WriteMode mode = WriteMode::Truncate) const;

        Result<std::vector<std::uint8_t>> readAll(std::size_t maxBytes = 256ULL * 1024 * 1024) const;
        Result<std::string> readText(std::size_t maxBytes = 64ULL * 1024 * 1024) const;
        Result<void> writeAll(std::span<const std::uint8_t> data, WriteMode mode = WriteMode::Truncate) const;
        Result<void> writeText(std::string_view text, WriteMode mode = WriteMode::Truncate) const;

        Result<void> mkdir(bool recursive = true) const;
        // Permanent deletion. UI callers must obtain confirmation themselves.
        Result<void> remove(bool recursive = false) const;
        // Local OS recycle bin only. Never falls back to permanent deletion.
        Result<void> moveToRecycleBin() const;
        Result<Resource> rename(std::string_view newName) const;

        // Copies or moves this resource INTO destinationDirectory (creating destinationDirectory/name()).
        Result<Resource> copyToDirectory(
            const Resource& destinationDirectory,
            const TransferOptions& options = {}
        ) const;
        Result<Resource> moveToDirectory(
            const Resource& destinationDirectory,
            const TransferOptions& options = {}
        ) const;

        // Transparently provides a local filesystem path (direct for local files,
        // downloaded temp file for FTP/WebDAV/SMB).
        Result<MaterializedFile> materializeToLocalFile(const std::filesystem::path& cacheDirectory = {}) const;

        // ZIP & RAR archive inspection and extraction (works for local and remote resources).
        bool isArchive() const noexcept;
        Result<std::vector<ArchiveEntryInfo>> listArchiveEntries(
            std::optional<TextEncoding> encodingOverride = std::nullopt
        ) const;
        Result<ArchiveExtractResult> extractTo(
            const Resource& destinationDirectory,
            const ArchiveExtractOptions& options = {}
        ) const;

        bool operator==(const Resource& other) const noexcept {
            return fileSystem == other.fileSystem && resourceUri == other.resourceUri;
        }
        bool operator!=(const Resource& other) const noexcept { return !(*this == other); }

    private:
        Result<void> requireValid() const;

        FileSystem* fileSystem { nullptr };
        Uri resourceUri;
    };

} // namespace kitfs
