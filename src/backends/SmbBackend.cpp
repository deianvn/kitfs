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
#include "SmbStreams.hpp"
#include <smb2/libsmb2-raw.h>
#include <smb2/libsmb2-dcerpc-srvsvc.h>
#endif

namespace kitfs {

#if KITFS_HAS_LIBSMB2

    using detail::mapSmb2Error;
    using detail::Smb2Session;
    using detail::Smb2InputStream;
    using detail::Smb2OutputStream;
    using detail::toLowerCopy;

    namespace {

        std::string toSmbRelativePath(const Uri& uri) {
            std::string sub = uri.smbSubPath();
            while (!sub.empty() && sub.front() == '/')
                sub.erase(sub.begin());
            return sub;
        }

        Result<std::vector<Entry>> listShares(const std::shared_ptr<Smb2Session>& sess, const Uri& directory) {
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
            return state.entries;
        }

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

        if (directory.smbShare().empty()) return listShares(sess, directory);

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

#endif

} // namespace kitfs
