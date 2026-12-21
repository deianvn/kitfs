#include "backends/SmbBackend.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <string>

#if KITFS_HAS_LIBSMB2
#include <chrono>
#include <fcntl.h>
#if !defined(_WIN32)
#include <poll.h>
#else
#include <winsock2.h>
#endif
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include <smb2/libsmb2-raw.h>
#include <smb2/libsmb2-dcerpc-srvsvc.h>
#elif KITFS_HAS_CURL
#include "backends/CurlSupport.hpp"
#endif

namespace kitfs {

#if KITFS_HAS_LIBSMB2

    namespace {

        std::string toLowerCopy(std::string_view sv) {
            std::string out(sv);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        std::string toSmbRelativePath(const Uri& uri) {
            std::string sub = uri.smbSubPath();
            while (!sub.empty() && sub.front() == '/')
                sub.erase(sub.begin());
            return sub;
        }

        Error mapSmb2Error(smb2_context* ctx, int rc, const std::string& action) {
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

    } // namespace

    struct SmbBackend::Impl {
        mutable std::mutex mapMutex;
        std::unordered_map<std::string, std::shared_ptr<Smb2Session>> sessions;

        std::shared_ptr<Smb2Session> getOrCreate(const std::string& key) {
            std::lock_guard<std::mutex> lock(mapMutex);
            auto& s = sessions[key];
            if (!s)
                s = std::make_shared<Smb2Session>();
            return s;
        }
    };

    SmbBackend::SmbBackend() : impl(std::make_unique<Impl>()) {}
    SmbBackend::~SmbBackend() = default;

    BackendCapabilities SmbBackend::capabilities() const noexcept {
        BackendCapabilities caps;
        caps.requiresConnection = true;
        return caps;
    }

    bool SmbBackend::buffersWritesUntilClose() const noexcept {
        return false;
    }

    Result<void> SmbBackend::connect(const Uri& endpoint, const std::optional<Credentials>& creds) {
        const std::string share = endpoint.smbShare();
        const std::string targetShare = share.empty() ? std::string("IPC$") : share;

        auto sess = impl->getOrCreate(endpoint.endpointKey());
        std::lock_guard<std::mutex> lock(sess->mutex);
        sess->close();

        smb2_context* ctx = smb2_init_context();
        if (!ctx)
            return Error::make(ErrorCode::IoError, "Failed to allocate libsmb2 context");

        smb2_set_security_mode(ctx, SMB2_NEGOTIATE_SIGNING_ENABLED);
        smb2_set_timeout(ctx, 10);
        if (creds.has_value() && !creds->anonymous) {
            if (!creds->username.empty())
                smb2_set_user(ctx, creds->username.c_str());
            if (!creds->password.empty())
                smb2_set_password(ctx, creds->password.c_str());
            if (!creds->domain.empty())
                smb2_set_domain(ctx, creds->domain.c_str());
        } else {
            smb2_set_user(ctx, "guest");
        }

        std::string server = endpoint.host();
        if (endpoint.port() != 0 && endpoint.port() != 445)
            server += ":" + std::to_string(endpoint.port());

        const int rc = smb2_connect_share(
            ctx, server.c_str(), targetShare.c_str(),
            (creds && !creds->username.empty()) ? creds->username.c_str() : nullptr
        );
        if (rc < 0) {
            Error err = mapSmb2Error(ctx, rc, "SMB connect failed");
            smb2_destroy_context(ctx);
            return err;
        }

        sess->ctx = ctx;
        sess->share = targetShare;
        sess->connected = true;
        return Result<void>::success();
    }

    void SmbBackend::disconnect(const std::string& endpointKey) {
        std::lock_guard<std::mutex> lock(impl->mapMutex);
        impl->sessions.erase(endpointKey);
    }

    bool SmbBackend::isConnected(const std::string& endpointKey) const {
        std::lock_guard<std::mutex> lock(impl->mapMutex);
        const auto it = impl->sessions.find(endpointKey);
        if (it == impl->sessions.end() || !it->second)
            return false;
        std::lock_guard<std::mutex> slock(it->second->mutex);
        return it->second->connected;
    }

    Result<std::vector<Entry>> SmbBackend::list(
        const Uri& directory,
        const std::optional<Credentials>& creds
    ) {
        auto sess = impl->getOrCreate(directory.endpointKey());
        std::lock_guard<std::mutex> lock(sess->mutex);
        if (!sess->connected || !sess->ctx)
            return Error::make(ErrorCode::Disconnected, "SMB session not connected");

        const std::string share = directory.smbShare();
        if (share.empty()) {
            struct ShareEnumState {
                bool done { false };
                int status { 0 };
                std::vector<Entry> entries;
                Uri baseUri;
            };
            ShareEnumState state;
            state.baseUri = directory.withoutCredentials();

            auto cb = [](struct smb2_context* smb2, int status, void* commandData, void* priv) {
                auto* st = static_cast<ShareEnumState*>(priv);
                st->status = status;
                if (status == 0 && commandData) {
                    auto* rep = static_cast<struct srvsvc_NetrShareEnum_rep*>(commandData);
                    const auto& lvl1 = rep->ses.ShareInfo.Level1;
                    if (lvl1.Buffer && lvl1.Buffer->share_info_1) {
                        for (uint32_t i = 0; i < lvl1.EntriesRead; ++i) {
                            const auto& info = lvl1.Buffer->share_info_1[i];
                            if (!info.netname.utf8 || info.netname.utf8[0] == '\0')
                                continue;
                            const std::string shareName = info.netname.utf8;
                            const bool isDisk = ((info.type & 3u) == SHARE_TYPE_DISKTREE);
                            const bool isHidden = ((info.type & SHARE_TYPE_HIDDEN) != 0) ||
                                (!shareName.empty() && shareName.back() == '$');
                            if (!isDisk || isHidden)
                                continue;

                            Entry e;
                            e.name = shareName;
                            e.uri = st->baseUri.withPath("/" + shareName).toString(false);
                            e.type = EntryType::Directory;
                            e.size = 0;
                            st->entries.push_back(std::move(e));
                        }
                    }
                    smb2_free_data(smb2, rep);
                }
                st->done = true;
            };

            if (const int rc = smb2_share_enum_async(sess->ctx, SHARE_INFO_1, cb, &state); rc != 0) {
                Error err = mapSmb2Error(sess->ctx, rc, "SMB share enumeration failed");
                if (err.isConnectionError()) sess->close();
                return err;
            }

            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!state.done) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    sess->close();
                    return Error::make(ErrorCode::Timeout, "SMB share enumeration timed out");
                }
                pollfd pfd {};
                pfd.fd = smb2_get_fd(sess->ctx);
                pfd.events = static_cast<short>(smb2_which_events(sess->ctx));
#if defined(_WIN32)
                const int prc = WSAPoll(&pfd, 1, 250);
#else
                const int prc = ::poll(&pfd, 1, 250);
#endif
                if (prc < 0) {
                    if (errno == EINTR)
                        continue;
                    sess->close();
                    return Error::make(ErrorCode::Disconnected, "SMB poll failed");
                }
                if (prc == 0 || pfd.revents == 0)
                    continue;
                if (const int svcRc = smb2_service(sess->ctx, pfd.revents); svcRc < 0) {
                    Error err = mapSmb2Error(sess->ctx, svcRc, "SMB share enumeration service failed");
                    sess->close();
                    return err;
                }
            }

            if (state.status != 0) {
                Error err = mapSmb2Error(sess->ctx, state.status, "SMB share enumeration failed");
                if (err.isConnectionError()) sess->close();
                return err;
            }

            std::sort(state.entries.begin(), state.entries.end(), [](const Entry& a, const Entry& b) {
                return toLowerCopy(a.name) < toLowerCopy(b.name);
            });
            (void)creds;
            return state.entries;
        }

        const std::string rel = toSmbRelativePath(directory);
        smb2dir* dir = smb2_opendir(sess->ctx, rel.c_str());
        if (!dir) {
            Error err = mapSmb2Error(sess->ctx, -EIO, "SMB opendir failed");
            if (err.isConnectionError()) sess->close();
            return err;
        }

        std::vector<Entry> entries;
        while (const smb2dirent* ent = smb2_readdir(sess->ctx, dir)) {
            if (!ent->name || std::strcmp(ent->name, ".") == 0 || std::strcmp(ent->name, "..") == 0)
                continue;
            Entry e;
            e.name = ent->name;
            e.uri = directory.withoutCredentials().child(e.name).toString(false);
            e.hidden = !e.name.empty() && e.name.front() == '.';
            e.type = (ent->st.smb2_type == SMB2_TYPE_DIRECTORY) ? EntryType::Directory : EntryType::File;
            e.size = ent->st.smb2_size;
            e.modifiedTimeUnix = static_cast<std::int64_t>(ent->st.smb2_mtime);
            entries.push_back(std::move(e));
        }
        smb2_closedir(sess->ctx, dir);

        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            if (a.isDirectory() != b.isDirectory())
                return a.isDirectory() > b.isDirectory();
            return toLowerCopy(a.name) < toLowerCopy(b.name);
        });
        (void)creds;
        return entries;
    }

    Result<Entry> SmbBackend::stat(
        const Uri& target,
        const std::optional<Credentials>&
    ) {
        auto sess = impl->getOrCreate(target.endpointKey());
        std::lock_guard<std::mutex> lock(sess->mutex);
        if (!sess->connected || !sess->ctx)
            return Error::make(ErrorCode::Disconnected, "SMB session not connected");

        if (target.smbShare().empty()) {
            Entry e;
            e.name = target.host();
            e.uri = target.withoutCredentials().toString(false);
            e.type = EntryType::Directory;
            e.size = 0;
            return e;
        }

        const std::string rel = toSmbRelativePath(target);
        smb2_stat_64 st {};
        const int rc = smb2_stat(sess->ctx, rel.c_str(), &st);
        if (rc < 0) {
            Error err = mapSmb2Error(sess->ctx, rc, "SMB stat failed");
            if (err.isConnectionError()) sess->close();
            return err;
        }

        Entry e;
        e.name = target.filename().empty() ? target.smbShare() : target.filename();
        e.uri = target.withoutCredentials().toString(false);
        e.type = (st.smb2_type == SMB2_TYPE_DIRECTORY) ? EntryType::Directory : EntryType::File;
        e.size = st.smb2_size;
        e.modifiedTimeUnix = static_cast<std::int64_t>(st.smb2_mtime);
        e.hidden = !e.name.empty() && e.name.front() == '.';
        return e;
    }

    Result<std::unique_ptr<InputStream>> SmbBackend::openRead(
        const Uri& target,
        const std::optional<Credentials>&
    ) {
        auto sess = impl->getOrCreate(target.endpointKey());
        std::lock_guard<std::mutex> lock(sess->mutex);
        if (!sess->connected || !sess->ctx)
            return Error::make(ErrorCode::Disconnected, "SMB session not connected");

        const std::string rel = toSmbRelativePath(target);
        smb2_stat_64 st {};
        if (const int stRc = smb2_stat(sess->ctx, rel.c_str(), &st); stRc < 0) {
            Error err = mapSmb2Error(sess->ctx, stRc, "SMB stat failed");
            if (err.isConnectionError()) sess->close();
            return err;
        }

        smb2fh* fh = smb2_open(sess->ctx, rel.c_str(), O_RDONLY);
        if (!fh) {
            Error err = mapSmb2Error(sess->ctx, -EIO, "SMB open read failed");
            if (err.isConnectionError()) sess->close();
            return err;
        }

        return std::unique_ptr<InputStream>(new Smb2InputStream(sess, fh, st.smb2_size));
    }

    Result<std::unique_ptr<OutputStream>> SmbBackend::openWrite(
        const Uri& target,
        WriteMode mode,
        const std::optional<Credentials>&
    ) {
        auto sess = impl->getOrCreate(target.endpointKey());
        std::lock_guard<std::mutex> lock(sess->mutex);
        if (!sess->connected || !sess->ctx)
            return Error::make(ErrorCode::Disconnected, "SMB session not connected");

        const std::string rel = toSmbRelativePath(target);
        int flags = O_WRONLY | O_CREAT;
        if (mode == WriteMode::CreateExclusive)
            flags |= O_EXCL;
        else
            flags |= O_TRUNC;

        smb2fh* fh = smb2_open(sess->ctx, rel.c_str(), flags);
        if (!fh) {
            Error err = mapSmb2Error(sess->ctx, -EIO, "SMB open write failed");
            if (err.isConnectionError()) sess->close();
            return err;
        }

        return std::unique_ptr<OutputStream>(new Smb2OutputStream(sess, fh));
    }

    Result<void> SmbBackend::writeAllBytes(
        const Uri& target,
        WriteMode mode,
        std::span<const std::uint8_t> data,
        const std::optional<Credentials>& creds
    ) {
        return VfsBackend::writeAllBytes(target, mode, data, creds);
    }

    Result<void> SmbBackend::mkdir(
        const Uri& directory,
        const std::optional<Credentials>&
    ) {
        auto sess = impl->getOrCreate(directory.endpointKey());
        std::lock_guard<std::mutex> lock(sess->mutex);
        if (!sess->connected || !sess->ctx)
            return Error::make(ErrorCode::Disconnected, "SMB session not connected");

        const int rc = smb2_mkdir(sess->ctx, toSmbRelativePath(directory).c_str());
        if (rc < 0) {
            Error err = mapSmb2Error(sess->ctx, rc, "SMB mkdir failed");
            if (err.isConnectionError()) sess->close();
            return err;
        }
        return Result<void>::success();
    }

    Result<void> SmbBackend::remove(
        const Uri& target,
        bool isDirectory,
        const std::optional<Credentials>&
    ) {
        auto sess = impl->getOrCreate(target.endpointKey());
        std::lock_guard<std::mutex> lock(sess->mutex);
        if (!sess->connected || !sess->ctx)
            return Error::make(ErrorCode::Disconnected, "SMB session not connected");

        const std::string rel = toSmbRelativePath(target);
        const int rc = isDirectory ? smb2_rmdir(sess->ctx, rel.c_str())
                                   : smb2_unlink(sess->ctx, rel.c_str());
        if (rc < 0) {
            Error err = mapSmb2Error(sess->ctx, rc, "SMB remove failed");
            if (err.isConnectionError()) sess->close();
            return err;
        }
        return Result<void>::success();
    }

    Result<void> SmbBackend::rename(
        const Uri& source,
        const Uri& destination,
        const std::optional<Credentials>&
    ) {
        auto sess = impl->getOrCreate(source.endpointKey());
        std::lock_guard<std::mutex> lock(sess->mutex);
        if (!sess->connected || !sess->ctx)
            return Error::make(ErrorCode::Disconnected, "SMB session not connected");

        const int rc = smb2_rename(
            sess->ctx, toSmbRelativePath(source).c_str(), toSmbRelativePath(destination).c_str()
        );
        if (rc < 0) {
            Error err = mapSmb2Error(sess->ctx, rc, "SMB rename failed");
            if (err.isConnectionError()) sess->close();
            return err;
        }
        return Result<void>::success();
    }

#elif KITFS_HAS_CURL

    // Fallback SMB/SMBS backend via libcurl when libsmb2 is not linked.
    // Supports authenticated resource download/upload & reconnect over SMB/SMBS.
    // Link libsmb2 (or pass -DKITFS_FETCH_LIBSMB2=ON) for full SMB2/SMB3 directory browsing.

    namespace {

        std::string toSmbUrl(const Uri& uri) {
            std::string out = (uri.protocol() == Protocol::Smbs) ? "smbs://" : "smb://";
            if (uri.host().find(':') != std::string::npos)
                out += "[" + uri.host() + "]";
            else
                out += uri.host();
            if (uri.port() != 0 && uri.port() != 445)
                out += ":" + std::to_string(uri.port());
            out += Uri::percentEncodePath(uri.path());
            return out;
        }

        std::size_t writeVecCb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
            auto* out = static_cast<std::vector<std::uint8_t>*>(userdata);
            const std::size_t total = size * nmemb;
            const auto* bytes = reinterpret_cast<const std::uint8_t*>(ptr);
            out->insert(out->end(), bytes, bytes + total);
            return total;
        }

        struct SpanReader {
            const std::uint8_t* data { nullptr };
            std::size_t size { 0 };
            std::size_t offset { 0 };
        };

        std::size_t readSpanCb(char* buffer, std::size_t size, std::size_t nitems, void* userdata) {
            auto* reader = static_cast<SpanReader*>(userdata);
            const std::size_t cap = size * nitems;
            if (reader->offset >= reader->size)
                return 0;
            const std::size_t toCopy = std::min(cap, reader->size - reader->offset);
            std::memcpy(buffer, reader->data + reader->offset, toCopy);
            reader->offset += toCopy;
            return toCopy;
        }

    } // namespace

    struct SmbBackend::Impl {
        mutable std::mutex mutex;
        std::unordered_set<std::string> connected;
    };

    SmbBackend::SmbBackend() : impl(std::make_unique<Impl>()) {}
    SmbBackend::~SmbBackend() = default;

    BackendCapabilities SmbBackend::capabilities() const noexcept {
        BackendCapabilities caps;
        caps.canList = false;
        caps.canMkdir = false;
        caps.canDelete = false;
        caps.canRename = false;
        caps.requiresConnection = true;
        return caps;
    }

    bool SmbBackend::buffersWritesUntilClose() const noexcept {
        return true;
    }

    Result<void> SmbBackend::connect(const Uri& endpoint, const std::optional<Credentials>& creds) {
        if (endpoint.smbShare().empty()) {
            return Error::make(
                ErrorCode::InvalidUri,
                "SMB URI requires a share name (e.g. smb://host/share/file)"
            );
        }
        // In libcurl SMB mode, validate that credentials are present if needed on actual file access.
        (void)creds;
        std::lock_guard<std::mutex> lock(impl->mutex);
        impl->connected.insert(endpoint.endpointKey());
        return Result<void>::success();
    }

    void SmbBackend::disconnect(const std::string& endpointKey) {
        std::lock_guard<std::mutex> lock(impl->mutex);
        impl->connected.erase(endpointKey);
    }

    bool SmbBackend::isConnected(const std::string& endpointKey) const {
        std::lock_guard<std::mutex> lock(impl->mutex);
        return impl->connected.find(endpointKey) != impl->connected.end();
    }

    Result<std::vector<Entry>> SmbBackend::list(
        const Uri&,
        const std::optional<Credentials>&
    ) {
        return Error::make(
            ErrorCode::UnsupportedOperation,
            "SMB directory browsing requires libsmb2 (install libsmb2 or configure with -DKITFS_FETCH_LIBSMB2=ON)"
        );
    }

    Result<Entry> SmbBackend::stat(
        const Uri& target,
        const std::optional<Credentials>& creds
    ) {
        detail::CurlEasy curl;
        if (!curl)
            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        const std::string url = toSmbUrl(target);
        detail::applyCommonCurlOptions(curl.get(), errBuf, creds, false, true);
        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_NOBODY, 1L);

        const CURLcode rc = curl_easy_perform(curl.get());
        const bool hadCreds = creds.has_value() && !creds->empty();
        if (rc != CURLE_OK)
            return detail::mapCurlError(rc, 0, errBuf, false, false, true, hadCreds);

        curl_off_t cl = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl);
        Entry e;
        e.name = target.filename();
        e.uri = target.withoutCredentials().toString(false);
        e.type = EntryType::File;
        e.size = cl > 0 ? static_cast<std::uint64_t>(cl) : 0;
        return e;
    }

    Result<std::unique_ptr<InputStream>> SmbBackend::openRead(
        const Uri& target,
        const std::optional<Credentials>& creds
    ) {
        detail::CurlEasy curl;
        if (!curl)
            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        std::vector<std::uint8_t> data;
        const std::string url = toSmbUrl(target);
        detail::applyCommonCurlOptions(curl.get(), errBuf, creds, false, true);
        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeVecCb);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &data);

        const CURLcode rc = curl_easy_perform(curl.get());
        const bool hadCreds = creds.has_value() && !creds->empty();
        if (rc != CURLE_OK)
            return detail::mapCurlError(rc, 0, errBuf, false, false, true, hadCreds);

        return std::unique_ptr<InputStream>(new MemoryInputStream(std::move(data)));
    }

    Result<std::unique_ptr<OutputStream>> SmbBackend::openWrite(
        const Uri& target,
        WriteMode mode,
        const std::optional<Credentials>& creds
    ) {
        return std::unique_ptr<OutputStream>(new MemoryOutputStream(
            [this, target, mode, creds](std::vector<std::uint8_t>&& data) {
                return writeAllBytes(target, mode, data, creds);
            }
        ));
    }

    Result<void> SmbBackend::writeAllBytes(
        const Uri& target,
        WriteMode,
        std::span<const std::uint8_t> data,
        const std::optional<Credentials>& creds
    ) {
        detail::CurlEasy curl;
        if (!curl)
            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        SpanReader reader { data.data(), data.size(), 0 };
        const std::string url = toSmbUrl(target);
        detail::applyCommonCurlOptions(curl.get(), errBuf, creds, false, true);
        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_UPLOAD, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_READFUNCTION, readSpanCb);
        curl_easy_setopt(curl.get(), CURLOPT_READDATA, &reader);
        curl_easy_setopt(curl.get(), CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(data.size()));

        const CURLcode rc = curl_easy_perform(curl.get());
        const bool hadCreds = creds.has_value() && !creds->empty();
        if (rc != CURLE_OK)
            return detail::mapCurlError(rc, 0, errBuf, false, false, true, hadCreds);

        return Result<void>::success();
    }

    Result<void> SmbBackend::mkdir(const Uri&, const std::optional<Credentials>&) {
        return Error::make(
            ErrorCode::UnsupportedOperation,
            "SMB mkdir requires libsmb2 (install libsmb2 or configure with -DKITFS_FETCH_LIBSMB2=ON)"
        );
    }

    Result<void> SmbBackend::remove(const Uri&, bool, const std::optional<Credentials>&) {
        return Error::make(
            ErrorCode::UnsupportedOperation,
            "SMB delete requires libsmb2 (install libsmb2 or configure with -DKITFS_FETCH_LIBSMB2=ON)"
        );
    }

    Result<void> SmbBackend::rename(const Uri&, const Uri&, const std::optional<Credentials>&) {
        return Error::make(
            ErrorCode::UnsupportedOperation,
            "SMB rename requires libsmb2 (install libsmb2 or configure with -DKITFS_FETCH_LIBSMB2=ON)"
        );
    }

#else

    struct SmbBackend::Impl {};

    SmbBackend::SmbBackend() : impl(std::make_unique<Impl>()) {}
    SmbBackend::~SmbBackend() = default;

    BackendCapabilities SmbBackend::capabilities() const noexcept {
        return { false, false, false, false, false, false, false, true };
    }

    bool SmbBackend::buffersWritesUntilClose() const noexcept { return false; }

    Result<void> SmbBackend::connect(const Uri&, const std::optional<Credentials>&) {
        return Error::make(ErrorCode::UnsupportedProtocol, "SMB support disabled in this build");
    }

    void SmbBackend::disconnect(const std::string&) {}
    bool SmbBackend::isConnected(const std::string&) const { return false; }

    Result<std::vector<Entry>> SmbBackend::list(const Uri&, const std::optional<Credentials>&) {
        return Error::make(ErrorCode::UnsupportedProtocol, "SMB support disabled in this build");
    }

    Result<Entry> SmbBackend::stat(const Uri&, const std::optional<Credentials>&) {
        return Error::make(ErrorCode::UnsupportedProtocol, "SMB support disabled in this build");
    }

    Result<std::unique_ptr<InputStream>> SmbBackend::openRead(const Uri&, const std::optional<Credentials>&) {
        return Error::make(ErrorCode::UnsupportedProtocol, "SMB support disabled in this build");
    }

    Result<std::unique_ptr<OutputStream>> SmbBackend::openWrite(
        const Uri&, WriteMode, const std::optional<Credentials>&
    ) {
        return Error::make(ErrorCode::UnsupportedProtocol, "SMB support disabled in this build");
    }

    Result<void> SmbBackend::writeAllBytes(
        const Uri&, WriteMode, std::span<const std::uint8_t>, const std::optional<Credentials>&
    ) {
        return Error::make(ErrorCode::UnsupportedProtocol, "SMB support disabled in this build");
    }

    Result<void> SmbBackend::mkdir(const Uri&, const std::optional<Credentials>&) {
        return Error::make(ErrorCode::UnsupportedProtocol, "SMB support disabled in this build");
    }

    Result<void> SmbBackend::remove(const Uri&, bool, const std::optional<Credentials>&) {
        return Error::make(ErrorCode::UnsupportedProtocol, "SMB support disabled in this build");
    }

    Result<void> SmbBackend::rename(const Uri&, const Uri&, const std::optional<Credentials>&) {
        return Error::make(ErrorCode::UnsupportedProtocol, "SMB support disabled in this build");
    }

#endif

} // namespace kitfs
