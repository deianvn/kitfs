#pragma once

#include "SmbBackend.hpp"
#include "StringUtil.hpp"

#include <cerrno>
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

namespace kitfs::detail {

    inline Error mapSmb2Error(smb2_context* ctx, int rc, const std::string& action) {
        const char* detail = ctx ? smb2_get_error(ctx) : nullptr;
        std::string msg = action;
        if (detail && detail[0] != '\0') {
            msg += ": ";
            msg += detail;
        }
        const int err = rc < 0 ? -rc : rc;
        const std::string lower = toLowerCopy(msg);
        if (err == EACCES || err == EPERM ||
            lower.find("logon") != std::string::npos ||
            lower.find("status_access_denied") != std::string::npos ||
            lower.find("auth") != std::string::npos ||
            lower.find("user_session_deleted") != std::string::npos) {
            return Error::make(ErrorCode::AuthRequired, std::move(msg), err);
        }
        if (err == ENOENT)
            return Error::make(ErrorCode::NotFound, std::move(msg), err);
        if (err == EEXIST)
            return Error::make(ErrorCode::AlreadyExists, std::move(msg), err);
        if (err == ENOTDIR)
            return Error::make(ErrorCode::NotADirectory, std::move(msg), err);
        if (err == EISDIR)
            return Error::make(ErrorCode::IsADirectory, std::move(msg), err);
        if (err == ENOTEMPTY)
            return Error::make(ErrorCode::DirectoryNotEmpty, std::move(msg), err);
        if (err == ECONNRESET || err == EPIPE || err == ENOTCONN || err == ECONNABORTED ||
            err == ECONNREFUSED || err == EHOSTUNREACH || err == ENETUNREACH || err == EBADF ||
            lower.find("smb2_service") != std::string::npos ||
            lower.find("broken pipe") != std::string::npos ||
            lower.find("connection reset") != std::string::npos ||
            lower.find("connection refused") != std::string::npos ||
            lower.find("connection aborted") != std::string::npos ||
            lower.find("not connected") != std::string::npos ||
            lower.find("bad file descriptor") != std::string::npos ||
            lower.find("socket") != std::string::npos ||
            lower.find("eof") != std::string::npos ||
            lower.find("disconnected") != std::string::npos ||
            lower.find("status_network") != std::string::npos ||
            lower.find("status_connection") != std::string::npos) {
            return Error::make(ErrorCode::Disconnected, std::move(msg), err);
        }
        if (err == ETIMEDOUT ||
            lower.find("timed out") != std::string::npos ||
            lower.find("timeout") != std::string::npos) {
            return Error::make(ErrorCode::Timeout, std::move(msg), err);
        }
        return Error::make(ErrorCode::IoError, std::move(msg), err);
    }

    struct Smb2Session {
        std::mutex mutex;
        smb2_context* ctx { nullptr };
        std::string share;
        bool connected { false };

        ~Smb2Session() { close(); }

        void close() {
            if (ctx) {
                smb2_disconnect_share(ctx);
                smb2_destroy_context(ctx);
                ctx = nullptr;
            }
            connected = false;
        }
    };

    class Smb2InputStream final : public InputStream {
    public:
        Smb2InputStream(std::shared_ptr<Smb2Session> sess, smb2fh* handle, std::uint64_t total)
            : session(std::move(sess)), fh(handle), totalSize(total) {}

        ~Smb2InputStream() override { close(); }

        Result<std::size_t> read(void* buffer, std::size_t count) override {
            std::lock_guard<std::mutex> lock(session->mutex);
            if (!fh || !session->ctx)
                return Error::make(ErrorCode::InvalidOperation, "SMB stream closed");
            const int rc = smb2_pread(
                session->ctx, fh, static_cast<std::uint8_t*>(buffer),
                static_cast<std::uint32_t>(count), cursor
            );
            if (rc < 0) {
                Error err = mapSmb2Error(session->ctx, rc, "SMB read failed");
                if (err.isConnectionError()) {
                    fh = nullptr;
                    session->close();
                }
                return err;
            }
            cursor += static_cast<std::uint64_t>(rc);
            return static_cast<std::size_t>(rc);
        }

        bool canSeek() const noexcept override { return true; }

        Result<std::uint64_t> seek(std::uint64_t offset) override {
            cursor = offset;
            return cursor;
        }

        std::uint64_t tell() const noexcept override { return cursor; }
        std::optional<std::uint64_t> size() const noexcept override { return totalSize; }

        void close() noexcept override {
            if (!session)
                return;
            std::lock_guard<std::mutex> lock(session->mutex);
            if (fh && session->ctx) {
                smb2_close(session->ctx, fh);
            }
            fh = nullptr;
        }

    private:
        std::shared_ptr<Smb2Session> session;
        smb2fh* fh { nullptr };
        std::uint64_t totalSize { 0 };
        std::uint64_t cursor { 0 };
    };

    class Smb2OutputStream final : public OutputStream {
    public:
        Smb2OutputStream(std::shared_ptr<Smb2Session> sess, smb2fh* handle)
            : session(std::move(sess)), fh(handle) {}

        ~Smb2OutputStream() override { (void)close(); }

        Result<std::size_t> write(const void* buffer, std::size_t count) override {
            std::lock_guard<std::mutex> lock(session->mutex);
            if (!fh || !session->ctx)
                return Error::make(ErrorCode::InvalidOperation, "SMB output stream closed");
            const int rc = smb2_pwrite(
                session->ctx, fh, static_cast<const std::uint8_t*>(buffer),
                static_cast<std::uint32_t>(count), cursor
            );
            if (rc < 0) {
                Error err = mapSmb2Error(session->ctx, rc, "SMB write failed");
                if (err.isConnectionError()) {
                    fh = nullptr;
                    session->close();
                }
                return err;
            }
            cursor += static_cast<std::uint64_t>(rc);
            return static_cast<std::size_t>(rc);
        }

        Result<void> close() override {
            std::lock_guard<std::mutex> lock(session->mutex);
            if (!fh || !session->ctx)
                return Result<void>::success();
            const int rc = smb2_close(session->ctx, fh);
            fh = nullptr;
            if (rc < 0)
                return mapSmb2Error(session->ctx, rc, "SMB close failed");
            return Result<void>::success();
        }

    private:
        std::shared_ptr<Smb2Session> session;
        smb2fh* fh { nullptr };
        std::uint64_t cursor { 0 };
    };

} // namespace kitfs::detail
