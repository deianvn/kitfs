#include "backends/LocalBackend.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>

#if defined(_WIN32)
#include <io.h>
#define KITFS_FSEEKO _fseeki64
#define KITFS_FTELLO _ftelli64
#else
#include <fcntl.h>
#include <unistd.h>
#define KITFS_FSEEKO fseeko
#define KITFS_FTELLO ftello
#endif

namespace kitfs {

    namespace {

        Error mapErrno(int err, const std::string& context) {
            std::string msg = context + ": " + std::strerror(err);
            switch (err) {
                case ENOENT: return Error::make(ErrorCode::NotFound, std::move(msg), err);
                case EEXIST: return Error::make(ErrorCode::AlreadyExists, std::move(msg), err);
                case EACCES:
                case EPERM: return Error::make(ErrorCode::PermissionDenied, std::move(msg), err);
                case ENOTDIR: return Error::make(ErrorCode::NotADirectory, std::move(msg), err);
                case EISDIR: return Error::make(ErrorCode::IsADirectory, std::move(msg), err);
                case ENOTEMPTY: return Error::make(ErrorCode::DirectoryNotEmpty, std::move(msg), err);
                default: return Error::make(ErrorCode::IoError, std::move(msg), err);
            }
        }

        Error mapErrorCode(const std::error_code& ec, const std::string& context) {
            if (!ec)
                return Error::ok();
            return mapErrno(ec.value(), context);
        }

        std::optional<std::int64_t> toUnixSeconds(std::filesystem::file_time_type ft) {
            using namespace std::chrono;
            const auto sctp = time_point_cast<system_clock::duration>(
                ft - std::filesystem::file_time_type::clock::now() + system_clock::now()
            );
            return duration_cast<seconds>(sctp.time_since_epoch()).count();
        }

        std::string lowerStr(std::string_view s) {
            std::string out(s);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        Entry buildEntry(const std::filesystem::path& path, const std::filesystem::file_status& status) {
            Entry e;
            e.name = path.filename().string();
            if (e.name.empty())
                e.name = path.generic_string();
            e.uri = Uri::fromLocalPath(path).toString(false);
            e.hidden = !e.name.empty() && e.name.front() == '.';

            if (std::filesystem::is_directory(status)) {
                e.type = EntryType::Directory;
            } else if (std::filesystem::is_symlink(status)) {
                e.type = EntryType::Symlink;
            } else if (std::filesystem::is_regular_file(status)) {
                e.type = EntryType::File;
            } else {
                e.type = EntryType::Unknown;
            }

            std::error_code ec;
            if (e.type == EntryType::File) {
                const auto sz = std::filesystem::file_size(path, ec);
                if (!ec)
                    e.size = static_cast<std::uint64_t>(sz);
            }

            ec.clear();
            const auto mtime = std::filesystem::last_write_time(path, ec);
            if (!ec)
                e.modifiedTimeUnix = toUnixSeconds(mtime);

            const auto perms = status.permissions();
            e.readable = (perms & std::filesystem::perms::owner_read) != std::filesystem::perms::none;
            e.writable = (perms & std::filesystem::perms::owner_write) != std::filesystem::perms::none;
            return e;
        }

        class LocalInputStream final : public InputStream {
        public:
            LocalInputStream(std::FILE* fileHandle, std::uint64_t fileSize)
                : file(fileHandle), totalSize(fileSize) {}

            ~LocalInputStream() override { close(); }

            Result<std::size_t> read(void* buffer, std::size_t count) override {
                if (!file)
                    return Error::make(ErrorCode::InvalidOperation, "Stream is closed");
                if (count == 0)
                    return static_cast<std::size_t>(0);
                const std::size_t n = std::fread(buffer, 1, count, file);
                if (n == 0 && std::ferror(file))
                    return mapErrno(errno, "Failed reading local file");
                cursor += n;
                return n;
            }

            bool canSeek() const noexcept override { return true; }

            Result<std::uint64_t> seek(std::uint64_t offset) override {
                if (!file)
                    return Error::make(ErrorCode::InvalidOperation, "Stream is closed");
                if (KITFS_FSEEKO(file, static_cast<long long>(offset), SEEK_SET) != 0)
                    return mapErrno(errno, "Failed seeking local file");
                cursor = offset;
                return cursor;
            }

            std::uint64_t tell() const noexcept override { return cursor; }
            std::optional<std::uint64_t> size() const noexcept override { return totalSize; }

            void close() noexcept override {
                if (file) {
                    std::fclose(file);
                    file = nullptr;
                }
            }

        private:
            std::FILE* file { nullptr };
            std::uint64_t totalSize { 0 };
            std::uint64_t cursor { 0 };
        };

        class LocalOutputStream final : public OutputStream {
        public:
            explicit LocalOutputStream(std::FILE* fileHandle) : file(fileHandle) {}
            ~LocalOutputStream() override { (void)close(); }

            Result<std::size_t> write(const void* buffer, std::size_t count) override {
                if (!file)
                    return Error::make(ErrorCode::InvalidOperation, "Output stream is closed");
                if (count == 0)
                    return static_cast<std::size_t>(0);
                const std::size_t n = std::fwrite(buffer, 1, count, file);
                if (n < count)
                    return mapErrno(errno, "Failed writing local file");
                return n;
            }

            Result<void> flush() override {
                if (!file)
                    return Error::make(ErrorCode::InvalidOperation, "Output stream is closed");
                if (std::fflush(file) != 0)
                    return mapErrno(errno, "Failed flushing local file");
                return Result<void>::success();
            }

            Result<void> close() override {
                if (!file)
                    return Result<void>::success();
                const int rc = std::fclose(file);
                file = nullptr;
                if (rc != 0)
                    return mapErrno(errno, "Failed closing local file");
                return Result<void>::success();
            }

        private:
            std::FILE* file { nullptr };
        };

    } // namespace

    BackendCapabilities LocalBackend::capabilities() const noexcept {
        BackendCapabilities caps;
        caps.requiresConnection = false;
        caps.canServerSideCopy = false;
        return caps;
    }

    Result<void> LocalBackend::connect(const Uri&, const std::optional<Credentials>&) {
        return Result<void>::success();
    }

    void LocalBackend::disconnect(const std::string&) {}

    bool LocalBackend::isConnected(const std::string&) const {
        return true;
    }

    Result<std::vector<Entry>> LocalBackend::list(
        const Uri& directory,
        const std::optional<Credentials>&
    ) {
        auto localPath = directory.toLocalPath();
        if (!localPath)
            return Error::make(ErrorCode::InvalidUri, "Not a local URI");

        std::error_code ec;
        const auto status = std::filesystem::status(*localPath, ec);
        if (ec)
            return mapErrorCode(ec, "Failed stating local directory");
        if (!std::filesystem::exists(status))
            return Error::make(ErrorCode::NotFound, "Directory not found: " + localPath->string());
        if (!std::filesystem::is_directory(status))
            return Error::make(ErrorCode::NotADirectory, "Not a directory: " + localPath->string());

        std::vector<Entry> result;
        std::filesystem::directory_iterator it(*localPath, ec);
        if (ec)
            return mapErrorCode(ec, "Failed opening local directory");

        for (; it != std::filesystem::directory_iterator(); it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            std::error_code stEc;
            auto entryStatus = it->status(stEc);
            if (stEc) {
                stEc.clear();
                entryStatus = it->symlink_status(stEc);
            }
            result.push_back(buildEntry(it->path(), entryStatus));
        }

        std::sort(result.begin(), result.end(), [](const Entry& a, const Entry& b) {
            if (a.isDirectory() != b.isDirectory())
                return a.isDirectory() > b.isDirectory();
            return lowerStr(a.name) < lowerStr(b.name);
        });

        return result;
    }

    Result<Entry> LocalBackend::stat(
        const Uri& target,
        const std::optional<Credentials>&
    ) {
        auto localPath = target.toLocalPath();
        if (!localPath)
            return Error::make(ErrorCode::InvalidUri, "Not a local URI");

        std::error_code ec;
        const auto status = std::filesystem::status(*localPath, ec);
        if (ec && ec != std::errc::no_such_file_or_directory)
            return mapErrorCode(ec, "Failed stating local path");
        if (!std::filesystem::exists(status))
            return Error::make(ErrorCode::NotFound, "Path not found: " + localPath->string());

        return buildEntry(*localPath, status);
    }

    Result<std::unique_ptr<InputStream>> LocalBackend::openRead(
        const Uri& target,
        const std::optional<Credentials>&
    ) {
        auto localPath = target.toLocalPath();
        if (!localPath)
            return Error::make(ErrorCode::InvalidUri, "Not a local URI");

        std::error_code ec;
        if (std::filesystem::is_directory(*localPath, ec))
            return Error::make(ErrorCode::IsADirectory, "Cannot open directory for reading");

        std::FILE* f = std::fopen(localPath->c_str(), "rb");
        if (!f)
            return mapErrno(errno, "Failed opening file for reading: " + localPath->string());

        std::uint64_t sz = 0;
        const auto fsSize = std::filesystem::file_size(*localPath, ec);
        if (!ec)
            sz = static_cast<std::uint64_t>(fsSize);

        return std::unique_ptr<InputStream>(new LocalInputStream(f, sz));
    }

    Result<std::unique_ptr<OutputStream>> LocalBackend::openWrite(
        const Uri& target,
        WriteMode mode,
        const std::optional<Credentials>&
    ) {
        auto localPath = target.toLocalPath();
        if (!localPath)
            return Error::make(ErrorCode::InvalidUri, "Not a local URI");

        std::FILE* f = nullptr;
        if (mode == WriteMode::CreateExclusive) {
#if !defined(_WIN32)
            const int fd = ::open(localPath->c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
            if (fd < 0)
                return mapErrno(errno, "Failed creating file exclusively: " + localPath->string());
            f = ::fdopen(fd, "wb");
            if (!f) {
                const int err = errno;
                ::close(fd);
                return mapErrno(err, "Failed wrapping file descriptor");
            }
#else
            std::error_code ec;
            if (std::filesystem::exists(*localPath, ec))
                return Error::make(ErrorCode::AlreadyExists, "File already exists");
            f = std::fopen(localPath->c_str(), "wb");
            if (!f)
                return mapErrno(errno, "Failed opening file for writing");
#endif
        } else {
            f = std::fopen(localPath->c_str(), "wb");
            if (!f)
                return mapErrno(errno, "Failed opening file for writing: " + localPath->string());
        }

        return std::unique_ptr<OutputStream>(new LocalOutputStream(f));
    }

    Result<void> LocalBackend::mkdir(
        const Uri& directory,
        const std::optional<Credentials>&
    ) {
        auto localPath = directory.toLocalPath();
        if (!localPath)
            return Error::make(ErrorCode::InvalidUri, "Not a local URI");

        std::error_code ec;
        if (std::filesystem::exists(*localPath, ec)) {
            if (std::filesystem::is_directory(*localPath, ec))
                return Error::make(ErrorCode::AlreadyExists, "Directory already exists");
            return Error::make(ErrorCode::AlreadyExists, "File exists at directory path");
        }
        if (!std::filesystem::create_directory(*localPath, ec)) {
            if (ec)
                return mapErrorCode(ec, "Failed creating directory");
            return Error::make(ErrorCode::IoError, "Failed creating directory");
        }
        return Result<void>::success();
    }

    Result<void> LocalBackend::remove(
        const Uri& target,
        bool,
        const std::optional<Credentials>&
    ) {
        auto localPath = target.toLocalPath();
        if (!localPath)
            return Error::make(ErrorCode::InvalidUri, "Not a local URI");

        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::symlink_status(*localPath, ec)))
            return Error::make(ErrorCode::NotFound, "Path not found: " + localPath->string());

        if (!std::filesystem::remove(*localPath, ec)) {
            if (ec)
                return mapErrorCode(ec, "Failed removing local path");
            return Error::make(ErrorCode::IoError, "Failed removing local path");
        }
        return Result<void>::success();
    }

    Result<void> LocalBackend::rename(
        const Uri& source,
        const Uri& destination,
        const std::optional<Credentials>&
    ) {
        auto srcPath = source.toLocalPath();
        auto dstPath = destination.toLocalPath();
        if (!srcPath || !dstPath)
            return Error::make(ErrorCode::InvalidUri, "Not a local URI");

        std::error_code ec;
        std::filesystem::rename(*srcPath, *dstPath, ec);
        if (ec)
            return mapErrorCode(ec, "Failed renaming local path");
        return Result<void>::success();
    }

    std::optional<std::filesystem::path> LocalBackend::nativeLocalPath(const Uri& target) const {
        return target.toLocalPath();
    }

} // namespace kitfs
