#include "kitfs/Resource.hpp"
#include "kitfs/FileSystem.hpp"

#include <system_error>

namespace kitfs {

    MaterializedFile::MaterializedFile(std::filesystem::path path, bool temporary)
        : filePath(std::move(path)), isTemp(temporary) {}

    MaterializedFile::MaterializedFile(MaterializedFile&& other) noexcept
        : filePath(std::move(other.filePath)), isTemp(other.isTemp) {
        other.filePath.clear();
        other.isTemp = false;
    }

    MaterializedFile& MaterializedFile::operator=(MaterializedFile&& other) noexcept {
        if (this != &other) {
            cleanup();
            filePath = std::move(other.filePath);
            isTemp = other.isTemp;
            other.filePath.clear();
            other.isTemp = false;
        }
        return *this;
    }

    MaterializedFile::~MaterializedFile() {
        cleanup();
    }

    void MaterializedFile::cleanup() noexcept {
        if (isTemp && !filePath.empty()) {
            std::error_code ec;
            std::filesystem::remove(filePath, ec);
        }
        filePath.clear();
        isTemp = false;
    }

    Resource::Resource(FileSystem* fs, Uri uri)
        : fileSystem(fs), resourceUri(std::move(uri)) {}

    std::string Resource::displayPath() const {
        if (fileSystem) {
            return fileSystem->displayPathForUri(resourceUri);
        }
        return resourceUri.displayString();
    }

    std::string Resource::displayName() const {
        if (fileSystem) {
            return decodeFilenameToUtf8(
                resourceUri.filename(),
                fileSystem->effectiveFilenameEncodingForUri(resourceUri)
            );
        }
        return resourceUri.filename();
    }

    Result<void> Resource::requireValid() const {
        if (!valid())
            return Error::make(ErrorCode::InvalidOperation, "Resource handle is invalid or detached");
        return Result<void>::success();
    }

    Resource Resource::parent() const {
        return Resource(fileSystem, resourceUri.parent());
    }

    Resource Resource::child(std::string_view childName) const {
        return Resource(fileSystem, resourceUri.child(childName));
    }

    Result<Entry> Resource::stat() const {
        if (auto v = requireValid(); !v)
            return v.error();
        return fileSystem->stat(resourceUri);
    }

    Result<bool> Resource::exists() const {
        if (auto v = requireValid(); !v)
            return v.error();
        return fileSystem->exists(resourceUri);
    }

    Result<bool> Resource::isDirectory() const {
        auto st = stat();
        if (!st) {
            if (st.error().code == ErrorCode::NotFound)
                return false;
            return st.error();
        }
        return st->isDirectory();
    }

    Result<bool> Resource::isFile() const {
        auto st = stat();
        if (!st) {
            if (st.error().code == ErrorCode::NotFound)
                return false;
            return st.error();
        }
        return st->isFile();
    }

    Result<std::vector<Entry>> Resource::list() const {
        if (auto v = requireValid(); !v)
            return v.error();
        return fileSystem->list(resourceUri);
    }

    Result<std::vector<Resource>> Resource::listResources() const {
        auto entries = list();
        if (!entries)
            return entries.error();
        std::vector<Resource> out;
        out.reserve(entries->size());
        for (const auto& entry : *entries) {
            auto parsed = Uri::parse(entry.uri);
            if (parsed)
                out.emplace_back(fileSystem, std::move(*parsed));
        }
        return out;
    }

    Result<std::unique_ptr<InputStream>> Resource::openRead() const {
        if (auto v = requireValid(); !v)
            return v.error();
        return fileSystem->openRead(resourceUri);
    }

    Result<std::unique_ptr<OutputStream>> Resource::openWrite(WriteMode mode) const {
        if (auto v = requireValid(); !v)
            return v.error();
        return fileSystem->openWrite(resourceUri, mode);
    }

    Result<std::vector<std::uint8_t>> Resource::readAll(std::size_t maxBytes) const {
        auto stream = openRead();
        if (!stream)
            return stream.error();
        return (*stream)->readAll(maxBytes);
    }

    Result<std::string> Resource::readText(std::size_t maxBytes) const {
        auto stream = openRead();
        if (!stream)
            return stream.error();
        return (*stream)->readAllText(maxBytes);
    }

    Result<void> Resource::writeAll(std::span<const std::uint8_t> data, WriteMode mode) const {
        auto stream = openWrite(mode);
        if (!stream)
            return stream.error();
        auto w = (*stream)->writeAll(data);
        if (!w)
            return w.error();
        return (*stream)->close();
    }

    Result<void> Resource::writeText(std::string_view text, WriteMode mode) const {
        return writeAll(
            std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(text.data()), text.size()
            ),
            mode
        );
    }

    Result<void> Resource::mkdir(bool recursive) const {
        if (auto v = requireValid(); !v)
            return v.error();
        return fileSystem->mkdir(resourceUri, recursive);
    }

    Result<void> Resource::remove(bool recursive) const {
        if (auto v = requireValid(); !v)
            return v.error();
        return fileSystem->remove(resourceUri, recursive);
    }

    Result<void> Resource::moveToRecycleBin() const {
        if (auto result = requireValid(); !result) return result.error();
        return fileSystem->moveToRecycleBin(resourceUri);
    }

    Result<Resource> Resource::rename(std::string_view newName) const {
        if (auto v = requireValid(); !v)
            return v.error();
        if (newName.empty() || newName.find('/') != std::string_view::npos)
            return Error::make(ErrorCode::InvalidArgument, "Invalid target name for rename");
        const Uri dest = resourceUri.parent().child(newName);
        auto res = fileSystem->rename(resourceUri, dest);
        if (!res)
            return res.error();
        return Resource(fileSystem, dest);
    }

    Result<Resource> Resource::copyToDirectory(
        const Resource& destinationDirectory,
        const TransferOptions& options
    ) const {
        if (auto v = requireValid(); !v)
            return v.error();
        if (!destinationDirectory.valid())
            return Error::make(ErrorCode::InvalidArgument, "Destination directory resource is invalid");
        auto res = fileSystem->copyItem(resourceUri, destinationDirectory.uri(), options);
        if (!res)
            return res.error();
        return Resource(fileSystem, destinationDirectory.uri().child(name()));
    }

    Result<Resource> Resource::moveToDirectory(
        const Resource& destinationDirectory,
        const TransferOptions& options
    ) const {
        if (auto v = requireValid(); !v)
            return v.error();
        if (!destinationDirectory.valid())
            return Error::make(ErrorCode::InvalidArgument, "Destination directory resource is invalid");
        auto res = fileSystem->moveItem(resourceUri, destinationDirectory.uri(), options);
        if (!res)
            return res.error();
        return Resource(fileSystem, destinationDirectory.uri().child(name()));
    }

    Result<MaterializedFile> Resource::materializeToLocalFile(const std::filesystem::path& cacheDirectory) const {
        if (auto v = requireValid(); !v)
            return v.error();
        return fileSystem->materializeToLocalFile(resourceUri, cacheDirectory);
    }

    bool Resource::isArchive() const noexcept {
        return valid() && isSupportedArchiveName(resourceUri.filename());
    }

    Result<std::vector<ArchiveEntryInfo>> Resource::listArchiveEntries(
        std::optional<TextEncoding> encodingOverride
    ) const {
        if (auto v = requireValid(); !v)
            return v.error();
        return kitfs::listArchiveEntries(*fileSystem, resourceUri, encodingOverride);
    }

    Result<ArchiveExtractResult> Resource::extractTo(
        const Resource& destinationDirectory,
        const ArchiveExtractOptions& options
    ) const {
        if (auto v = requireValid(); !v)
            return v.error();
        if (!destinationDirectory.valid())
            return Error::make(ErrorCode::InvalidArgument, "Destination directory resource is invalid");
        return kitfs::extractArchive(*fileSystem, resourceUri, destinationDirectory.uri(), options);
    }

} // namespace kitfs
