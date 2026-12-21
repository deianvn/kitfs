#include "kitfs/FileSystem.hpp"

#include "backends/LocalBackend.hpp"
#include "backends/SmbBackend.hpp"
#if KITFS_HAS_CURL
#include "backends/FtpBackend.hpp"
#include "backends/WebDavBackend.hpp"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <type_traits>

namespace kitfs {

    namespace {

        std::string toLowerCopy(std::string_view sv) {
            std::string out(sv);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        std::filesystem::path makeUniqueTempPath(std::string_view filenameHint, const std::filesystem::path& cacheDirectory) {
            static std::atomic<std::uint64_t> counter { 0 };
            std::error_code ec;
            std::filesystem::path base = cacheDirectory;
            if (const char* envTmp = std::getenv("TMPDIR"); base.empty() && envTmp && envTmp[0] != '\0') {
                base = envTmp;
            }
            if (base.empty()) {
                base = std::filesystem::temp_directory_path(ec);
                if (ec || base.empty())
                    base = "/tmp";
            }
            const auto dir = base / "kitfs-cache";
            std::filesystem::create_directories(dir, ec);

            std::string safeName;
            for (char c : filenameHint) {
                if (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')
                    safeName.push_back(c);
                else
                    safeName.push_back('_');
            }
            if (safeName.empty())
                safeName = "resource.bin";

            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            const auto id = ++counter;
            return dir / (std::to_string(now) + "_" + std::to_string(id) + "_" + safeName);
        }

    } // namespace

    FileSystem::FileSystem(TextEncoding defaultFilenameEncoding)
        : defaultFilenameEnc(defaultFilenameEncoding) {
        auto local = std::make_shared<LocalBackend>();
        registerBackend("file", local);
        registerBackend("local", local);

#if KITFS_HAS_CURL
        auto webdav = std::make_shared<WebDavBackend>();
        registerBackend("webdav", webdav);
        registerBackend("webdavs", webdav);
        registerBackend("dav", webdav);
        registerBackend("davs", webdav);
        registerBackend("http", webdav);
        registerBackend("https", webdav);

        auto ftp = std::make_shared<FtpBackend>();
        registerBackend("ftp", ftp);
        registerBackend("ftps", ftp);
#endif

        auto smb = std::make_shared<SmbBackend>();
        registerBackend("smb", smb);
        registerBackend("smbs", smb);
    }

    FileSystem::~FileSystem() {
        serverDiscovery.stop();
        disconnectAll();
    }

    void FileSystem::registerBackend(std::string scheme, std::shared_ptr<VfsBackend> backend) {
        std::lock_guard<std::mutex> lock(registryMutex);
        backends[toLowerCopy(scheme)] = std::move(backend);
    }

    std::shared_ptr<VfsBackend> FileSystem::backendForScheme(std::string_view scheme) const {
        std::lock_guard<std::mutex> lock(registryMutex);
        const auto it = backends.find(toLowerCopy(scheme));
        if (it != backends.end())
            return it->second;
        return nullptr;
    }

    Result<void> FileSystem::addMount(MountConfig mount) {
        if (mount.id.empty())
            return Error::make(ErrorCode::InvalidArgument, "Mount id cannot be empty");
        auto parsed = Uri::parse(mount.rootUri);
        if (!parsed)
            return parsed.error();

        // Store default credentials (or URI-embedded credentials) in CredentialStore
        // and sanitize the stored mount root URI so passwords are never leaked in listings.
        // Preserve any previously saved (persistent) credentials already loaded from vault.
        if (mount.defaultCredentials.has_value() && !mount.defaultCredentials->empty()) {
            if (!credentialStore.hasSavedCredentialsForUri(*parsed)) {
                credentialStore.setForUri(*parsed, *mount.defaultCredentials);
            }
        } else if (!parsed->username().empty()) {
            if (!credentialStore.hasSavedCredentialsForUri(*parsed)) {
                Credentials c;
                c.username = parsed->username();
                c.password = parsed->password();
                credentialStore.setForUri(*parsed, std::move(c));
            }
        }

        mount.rootUri = parsed->withoutCredentials().toString(false);
        if (mount.label.empty())
            mount.label = mount.id;

        std::lock_guard<std::mutex> lock(registryMutex);
        for (auto& existing : mountList) {
            if (existing.id == mount.id) {
                existing = std::move(mount);
                return Result<void>::success();
            }
        }
        mountList.push_back(std::move(mount));
        return Result<void>::success();
    }

    bool FileSystem::removeMount(std::string_view id) {
        std::lock_guard<std::mutex> lock(registryMutex);
        const auto before = mountList.size();
        mountList.erase(
            std::remove_if(
                mountList.begin(), mountList.end(),
                [id](const MountConfig& m) { return m.id == id; }
            ),
            mountList.end()
        );
        return mountList.size() != before;
    }

    std::vector<MountConfig> FileSystem::mounts() const {
        std::lock_guard<std::mutex> lock(registryMutex);
        return mountList;
    }

    std::optional<MountConfig> FileSystem::findMount(std::string_view id) const {
        std::lock_guard<std::mutex> lock(registryMutex);
        for (const auto& m : mountList) {
            if (m.id == id)
                return m;
        }
        return std::nullopt;
    }

    std::optional<MountConfig> FileSystem::findMountForUri(const Uri& uri) const {
        std::lock_guard<std::mutex> lock(registryMutex);
        std::optional<MountConfig> best;
        std::size_t bestLen = 0;
        for (const auto& m : mountList) {
            auto parsed = Uri::parse(m.rootUri);
            if (!parsed)
                continue;
            if (parsed->isSameOrAncestorOf(uri)) {
                const std::size_t len = parsed->path().size();
                if (!best.has_value() || len >= bestLen) {
                    best = m;
                    bestLen = len;
                }
            }
        }
        return best;
    }

    void FileSystem::setCredentialProvider(CredentialProvider provider) {
        std::lock_guard<std::mutex> lock(registryMutex);
        credProvider = std::move(provider);
    }

    void FileSystem::setReconnectPolicy(ReconnectPolicy newPolicy) {
        std::lock_guard<std::mutex> lock(registryMutex);
        policy = newPolicy;
    }

    ReconnectPolicy FileSystem::reconnectPolicy() const {
        std::lock_guard<std::mutex> lock(registryMutex);
        return policy;
    }

    void FileSystem::setFallbackFilenameEncoding(TextEncoding encoding) noexcept {
        defaultFilenameEnc.store(encoding, std::memory_order_release);
    }

    TextEncoding FileSystem::fallbackFilenameEncoding() const noexcept {
        return defaultFilenameEnc.load(std::memory_order_acquire);
    }

    TextEncoding FileSystem::effectiveFilenameEncodingForUri(const Uri& uri) const {
        if (auto m = findMountForUri(uri); m.has_value() && m->filenameEncoding.has_value()) {
            return *m->filenameEncoding;
        }
        return defaultFilenameEnc.load(std::memory_order_acquire);
    }

    std::string FileSystem::displayPathForUri(const Uri& uri) const {
        const TextEncoding enc = effectiveFilenameEncodingForUri(uri);
        return decodeFilenameToUtf8(uri.displayString(), enc);
    }

    std::shared_ptr<FileSystem::EndpointSession> FileSystem::sessionFor(
        const std::string& endpointKey
    ) const {
        std::lock_guard<std::mutex> lock(sessionsMutex);
        auto& ptr = sessions[endpointKey];
        if (!ptr)
            ptr = std::make_shared<EndpointSession>();
        return ptr;
    }

    std::optional<Credentials> FileSystem::resolveInitialCredentials(const Uri& uri) const {
        if (!uri.username().empty()) {
            Credentials c;
            c.username = uri.username();
            c.password = uri.password();
            return c;
        }
        if (auto stored = credentialStore.findForUri(uri); stored.has_value())
            return stored;
        if (auto mount = findMountForUri(uri);
            mount.has_value() && mount->defaultCredentials.has_value()) {
            return mount->defaultCredentials;
        }
        return std::nullopt;
    }

    bool FileSystem::endpointRequiresCredentials(const Uri& uri) const {
        if (auto mount = findMountForUri(uri); mount.has_value())
            return mount->requiresCredentials;
        return false;
    }

    bool FileSystem::isMountReadOnly(const Uri& uri) const {
        if (auto mount = findMountForUri(uri); mount.has_value())
            return mount->readOnly;
        return false;
    }

    ConnectionState FileSystem::connectionState(const Uri& uri) const {
        if (!uri.isValid())
            return ConnectionState::Disconnected;
        if (uri.isLocal())
            return ConnectionState::Connected;
        const auto session = sessionFor(uri.endpointKey());
        std::lock_guard<std::mutex> lock(session->mutex);
        return session->state;
    }

    Result<void> FileSystem::ensureConnected(const Uri& uri) {
        return executeWithReconnect<void>(
            uri,
            [](const std::shared_ptr<VfsBackend>&, const std::optional<Credentials>&) {
                return Result<void>::success();
            }
        );
    }

    void FileSystem::disconnect(const Uri& uri) {
        auto backend = backendForScheme(uri.scheme());
        const std::string key = uri.endpointKey();
        const auto session = sessionFor(key);
        std::lock_guard<std::mutex> lock(session->mutex);
        if (backend)
            backend->disconnect(key);
        session->state = ConnectionState::Disconnected;
    }

    void FileSystem::disconnectAll() {
        std::vector<std::pair<std::string, std::shared_ptr<EndpointSession>>> snapshot;
        {
            std::lock_guard<std::mutex> lock(sessionsMutex);
            for (const auto& [key, sess] : sessions)
                snapshot.emplace_back(key, sess);
        }
        std::unordered_map<std::string, std::shared_ptr<VfsBackend>> backendCopy;
        {
            std::lock_guard<std::mutex> lock(registryMutex);
            backendCopy = backends;
        }
        for (const auto& [key, sess] : snapshot) {
            std::lock_guard<std::mutex> slock(sess->mutex);
            for (const auto& [scheme, backend] : backendCopy) {
                if (backend)
                    backend->disconnect(key);
            }
            sess->state = ConnectionState::Disconnected;
        }
    }

    Result<Resource> FileSystem::resolve(std::string_view uriOrPath) {
        auto parsed = Uri::parse(uriOrPath);
        if (!parsed)
            return parsed.error();
        if (!parsed->username().empty()) {
            Credentials c;
            c.username = parsed->username();
            c.password = parsed->password();
            credentialStore.setForUri(*parsed, std::move(c));
        }
        return Resource(this, std::move(*parsed));
    }

    Resource FileSystem::resource(const Uri& uri) {
        return Resource(this, uri);
    }

    Resource FileSystem::localResource(const std::filesystem::path& path) {
        return Resource(this, Uri::fromLocalPath(path));
    }

    template <typename T, typename Fn>
    Result<T> FileSystem::executeWithReconnect(const Uri& uri, Fn&& fn) {
        if (!uri.isValid())
            return Error::make(ErrorCode::InvalidUri, "Invalid URI");

        auto backend = backendForScheme(uri.scheme());
        if (!backend) {
            return Error::make(
                ErrorCode::UnsupportedProtocol,
                "No backend registered for scheme '" + uri.scheme() + "'"
            );
        }

        if (!backend->capabilities().requiresConnection) {
            return fn(backend, std::nullopt);
        }

        ReconnectPolicy curPolicy;
        CredentialProvider provider;
        {
            std::lock_guard<std::mutex> lock(registryMutex);
            curPolicy = policy;
            provider = credProvider;
        }

        const std::string key = uri.endpointKey();
        const auto session = sessionFor(key);
        std::unique_lock<std::mutex> sessionLock(session->mutex);

        std::optional<Credentials> creds = resolveInitialCredentials(uri);
        if (!creds.has_value() && session->activeCredentials.has_value())
            creds = session->activeCredentials;

        int reconnectAttempts = 0;
        int authAttempts = 0;

        auto requestCredentials = [&](AuthReason reason, const std::string& message) -> Result<Credentials> {
            if (!provider || authAttempts >= curPolicy.maxAuthAttempts) {
                session->state = ConnectionState::AuthRequired;
                return Error::make(
                    ErrorCode::AuthRequired,
                    message.empty() ? ("Credentials required for " + uri.displayString()) : message
                );
            }

            AuthChallenge challenge;
            challenge.endpointKey = key;
            challenge.displayUri = uri.displayString();
            challenge.scheme = uri.scheme();
            challenge.host = uri.host();
            challenge.port = uri.effectivePort();
            challenge.realm = session->realm;
            if (creds.has_value()) {
                challenge.previousUsername = creds->username;
                challenge.previousDomain = creds->domain;
            }
            challenge.message = message;
            challenge.reason = reason;
            challenge.attempt = ++authAttempts;

            sessionLock.unlock();
            auto provided = provider(challenge);
            sessionLock.lock();

            if (!provided.has_value()) {
                session->state = ConnectionState::AuthRequired;
                return Error::make(
                    ErrorCode::AuthRequired,
                    message.empty() ? "Authentication cancelled by user" : message
                );
            }

            credentialStore.setForUri(uri, *provided);
            return *provided;
        };

        while (true) {
            // Step 1: Ensure the backend is connected (always reconnect if disconnected or auth needed)
            const bool needConnect = !backend->isConnected(key) ||
                session->state != ConnectionState::Connected;

            if (needConnect) {
                // Re-check credential store in case UI or another thread updated credentials
                if (auto fresh = credentialStore.findForUri(uri); fresh.has_value())
                    creds = fresh;

                if (!creds.has_value() && endpointRequiresCredentials(uri)) {
                    auto req = requestCredentials(
                        AuthReason::MissingCredentials,
                        "Authentication required for " + uri.displayString()
                    );
                    if (!req)
                        return req.error();
                    creds = std::move(*req);
                }

                session->state = ConnectionState::Reconnecting;
                auto connRes = backend->connect(uri, creds);
                if (!connRes) {
                    const Error err = connRes.error();
                    if (err.isAuthError()) {
                        // If we tried without creds but store now has creds, try them first
                        if (!creds.has_value()) {
                            if (auto stored = credentialStore.findForUri(uri); stored.has_value()) {
                                creds = stored;
                                backend->disconnect(key);
                                session->state = ConnectionState::Disconnected;
                                continue;
                            }
                        }
                        auto req = requestCredentials(
                            creds.has_value() ? AuthReason::AuthFailed : AuthReason::MissingCredentials,
                            err.message
                        );
                        if (!req)
                            return req.error();
                        creds = std::move(*req);
                        backend->disconnect(key);
                        session->state = ConnectionState::Disconnected;
                        continue;
                    }
                    if (err.isConnectionError() && curPolicy.autoReconnectOnAccess &&
                        reconnectAttempts < curPolicy.maxReconnectAttempts) {
                        ++reconnectAttempts;
                        backend->disconnect(key);
                        session->state = ConnectionState::Reconnecting;
                        continue;
                    }
                    session->state = ConnectionState::Disconnected;
                    return err;
                }

                session->state = ConnectionState::Connected;
                session->activeCredentials = creds;
            }

            // Step 2: Execute the operation against the connected backend
            auto result = fn(backend, creds);
            if (result.ok()) {
                session->state = ConnectionState::Connected;
                session->activeCredentials = creds;
                return result;
            }

            const Error err = result.error();

            // Step 3a: Auth failure -> always reconnect with stored or newly prompted credentials
            if (err.isAuthError()) {
                if (!creds.has_value()) {
                    if (auto stored = credentialStore.findForUri(uri); stored.has_value()) {
                        creds = stored;
                        backend->disconnect(key);
                        session->state = ConnectionState::Disconnected;
                        continue;
                    }
                }
                auto req = requestCredentials(
                    creds.has_value() ? AuthReason::AuthFailed : AuthReason::MissingCredentials,
                    err.message
                );
                if (!req)
                    return req.error();
                creds = std::move(*req);
                backend->disconnect(key);
                session->state = ConnectionState::Disconnected;
                continue;
            }

            // Step 3b: Connection drop / timeout -> always reconnect automatically with stored creds
            if (err.isConnectionError() && curPolicy.autoReconnectOnAccess &&
                reconnectAttempts < curPolicy.maxReconnectAttempts) {
                ++reconnectAttempts;
                backend->disconnect(key);
                session->state = ConnectionState::Reconnecting;
                if (!creds.has_value()) {
                    if (auto stored = credentialStore.findForUri(uri); stored.has_value())
                        creds = stored;
                }
                continue;
            }

            if (err.isConnectionError())
                session->state = ConnectionState::Disconnected;

            return err;
        }
    }

    Result<std::vector<Entry>> FileSystem::list(const Uri& directory) {
        auto res = executeWithReconnect<std::vector<Entry>>(
            directory,
            [&](const std::shared_ptr<VfsBackend>& backend, const std::optional<Credentials>& creds) {
                return backend->list(directory, creds);
            }
        );
        if (res.ok()) {
            const TextEncoding enc = effectiveFilenameEncodingForUri(directory);
            for (auto& entry : *res) {
                entry.name = decodeFilenameToUtf8(entry.name, enc);
            }
        }
        return res;
    }

    Result<Entry> FileSystem::stat(const Uri& target) {
        auto res = executeWithReconnect<Entry>(
            target,
            [&](const std::shared_ptr<VfsBackend>& backend, const std::optional<Credentials>& creds) {
                return backend->stat(target, creds);
            }
        );
        if (res.ok()) {
            const TextEncoding enc = effectiveFilenameEncodingForUri(target);
            res->name = decodeFilenameToUtf8(res->name, enc);
        }
        return res;
    }

    Result<bool> FileSystem::exists(const Uri& target) {
        return executeWithReconnect<bool>(
            target,
            [&](const std::shared_ptr<VfsBackend>& backend, const std::optional<Credentials>& creds) {
                return backend->exists(target, creds);
            }
        );
    }

    Result<std::unique_ptr<InputStream>> FileSystem::openRead(const Uri& target) {
        return executeWithReconnect<std::unique_ptr<InputStream>>(
            target,
            [&](const std::shared_ptr<VfsBackend>& backend, const std::optional<Credentials>& creds) {
                return backend->openRead(target, creds);
            }
        );
    }

    Result<std::unique_ptr<OutputStream>> FileSystem::openWrite(const Uri& target, WriteMode mode) {
        if (isMountReadOnly(target))
            return Error::make(ErrorCode::PermissionDenied, "Mount is read-only");

        auto backend = backendForScheme(target.scheme());
        if (!backend) {
            return Error::make(
                ErrorCode::UnsupportedProtocol,
                "No backend registered for scheme '" + target.scheme() + "'"
            );
        }

        if (backend->buffersWritesUntilClose()) {
            // Ensure connection/auth upfront before accepting bytes, AND run the final upload
            // commit through executeWithReconnect in case the connection drops or auth expires!
            if (auto conn = ensureConnected(target); !conn)
                return conn.error();
            return std::unique_ptr<OutputStream>(new MemoryOutputStream(
                [this, target, mode](std::vector<std::uint8_t>&& data) -> Result<void> {
                    return executeWithReconnect<void>(
                        target,
                        [&](const std::shared_ptr<VfsBackend>& b, const std::optional<Credentials>& creds) {
                            return b->writeAllBytes(target, mode, data, creds);
                        }
                    );
                }
            ));
        }

        return executeWithReconnect<std::unique_ptr<OutputStream>>(
            target,
            [&](const std::shared_ptr<VfsBackend>& b, const std::optional<Credentials>& creds) {
                return b->openWrite(target, mode, creds);
            }
        );
    }

    Result<void> FileSystem::mkdir(const Uri& directory, bool recursive) {
        if (isMountReadOnly(directory))
            return Error::make(ErrorCode::PermissionDenied, "Mount is read-only");

        if (!recursive) {
            return executeWithReconnect<void>(
                directory,
                [&](const std::shared_ptr<VfsBackend>& b, const std::optional<Credentials>& creds) {
                    return b->mkdir(directory, creds);
                }
            );
        }

        // Check if it already exists as a directory
        if (auto st = stat(directory); st.ok()) {
            if (st->isDirectory())
                return Result<void>::success();
            return Error::make(ErrorCode::AlreadyExists, "Path exists and is not a directory");
        }

        // Build ancestor chain to create
        std::vector<Uri> toCreate;
        Uri cursor = directory;
        while (!cursor.isRoot()) {
            auto st = stat(cursor);
            if (st.ok()) {
                if (!st->isDirectory())
                    return Error::make(ErrorCode::NotADirectory, "Ancestor is not a directory: " + cursor.displayString());
                break;
            }
            if (st.error().code != ErrorCode::NotFound)
                return st.error();
            toCreate.push_back(cursor);
            Uri p = cursor.parent();
            if (p == cursor)
                break;
            cursor = std::move(p);
        }

        for (auto it = toCreate.rbegin(); it != toCreate.rend(); ++it) {
            auto res = executeWithReconnect<void>(
                *it,
                [&](const std::shared_ptr<VfsBackend>& b, const std::optional<Credentials>& creds) {
                    return b->mkdir(*it, creds);
                }
            );
            if (!res && res.error().code != ErrorCode::AlreadyExists)
                return res.error();
        }
        return Result<void>::success();
    }

    Result<void> FileSystem::removeRecursiveInternal(const Uri& target, bool knownDir) {
        if (knownDir) {
            auto entries = list(target);
            if (!entries)
                return entries.error();
            for (const auto& entry : *entries) {
                auto childUri = Uri::parse(entry.uri);
                if (!childUri)
                    continue;
                auto r = removeRecursiveInternal(*childUri, entry.isDirectory());
                if (!r)
                    return r.error();
            }
        }
        return executeWithReconnect<void>(
            target,
            [&](const std::shared_ptr<VfsBackend>& b, const std::optional<Credentials>& creds) {
                return b->remove(target, knownDir, creds);
            }
        );
    }

    Result<void> FileSystem::remove(const Uri& target, bool recursive) {
        if (isMountReadOnly(target))
            return Error::make(ErrorCode::PermissionDenied, "Mount is read-only");
        auto st = stat(target);
        if (!st)
            return st.error();
        if (st->isDirectory() && recursive)
            return removeRecursiveInternal(target, true);
        return executeWithReconnect<void>(
            target,
            [&](const std::shared_ptr<VfsBackend>& b, const std::optional<Credentials>& creds) {
                return b->remove(target, st->isDirectory(), creds);
            }
        );
    }

    Result<void> FileSystem::rename(const Uri& source, const Uri& destination) {
        if (isMountReadOnly(source) || isMountReadOnly(destination))
            return Error::make(ErrorCode::PermissionDenied, "Mount is read-only");
        if (source.endpointKey() != destination.endpointKey()) {
            return Error::make(
                ErrorCode::UnsupportedOperation,
                "Cannot rename across different endpoints; use moveItem instead"
            );
        }
        return executeWithReconnect<void>(
            source,
            [&](const std::shared_ptr<VfsBackend>& b, const std::optional<Credentials>& creds) {
                return b->rename(source, destination, creds);
            }
        );
    }

    Uri FileSystem::resolvePasteDestination(
        const Uri& currentDirectory,
        const std::optional<Entry>& focusedEntry
    ) {
        if (focusedEntry.has_value() && !focusedEntry->uri.empty()) {
            if (auto parsed = Uri::parse(focusedEntry->uri); parsed.ok()) {
                if (focusedEntry->isDirectory())
                    return *parsed;
                return parsed->parent();
            }
        }
        return currentDirectory;
    }

    Result<std::vector<ConflictInfo>> FileSystem::detectConflicts(
        const std::vector<Uri>& sources,
        const Uri& destinationDirectory
    ) {
        std::vector<ConflictInfo> conflicts;
        for (const auto& src : sources) {
            const std::string name = src.filename();
            if (name.empty())
                continue;
            const Uri dst = destinationDirectory.child(name);
            auto dstStat = stat(dst);
            if (dstStat.ok()) {
                auto srcStat = stat(src);
                ConflictInfo info;
                info.sourceUri = src.toString(false);
                info.destinationUri = dst.toString(false);
                info.name = name;
                info.sourceIsDirectory = srcStat.ok() && srcStat->isDirectory();
                info.destinationIsDirectory = dstStat->isDirectory();
                conflicts.push_back(std::move(info));
            } else if (dstStat.error().code != ErrorCode::NotFound) {
                return dstStat.error();
            }
        }
        return conflicts;
    }

    Result<void> FileSystem::copySingleFile(
        const Uri& source,
        const Uri& destination,
        const TransferOptions& options,
        TransferProgress& progress
    ) {
        auto inRes = openRead(source);
        if (!inRes)
            return inRes.error();
        auto& in = *inRes;

        auto outRes = openWrite(destination, WriteMode::Truncate);
        if (!outRes)
            return outRes.error();
        auto& out = *outRes;

        progress.currentSourceUri = source.toString(false);
        progress.currentDestinationUri = destination.toString(false);
        progress.currentFileBytes = 0;
        progress.currentFileTotal = in->size().value_or(0);
        if (options.onProgress && !options.onProgress(progress))
            return Error::make(ErrorCode::Cancelled, "Transfer cancelled");

        const std::size_t bufSize = std::max<std::size_t>(4096, options.chunkSize);
        std::vector<std::uint8_t> buffer(bufSize);

        while (true) {
            auto r = in->read(buffer.data(), buffer.size());
            if (!r)
                return r.error();
            const std::size_t n = r.value();
            if (n == 0)
                break;

            auto w = out->writeAll(std::span<const std::uint8_t>(buffer.data(), n));
            if (!w)
                return w.error();

            progress.currentFileBytes += n;
            progress.bytesCompleted += n;

            if (options.onProgress && !options.onProgress(progress))
                return Error::make(ErrorCode::Cancelled, "Transfer cancelled");
        }

        if (auto closeRes = out->close(); !closeRes)
            return closeRes.error();

        ++progress.filesCompleted;
        if (options.onProgress && !options.onProgress(progress))
            return Error::make(ErrorCode::Cancelled, "Transfer cancelled");

        return Result<void>::success();
    }

    Result<void> FileSystem::copyNodeRecursive(
        const Uri& source,
        const Uri& destination,
        const TransferOptions& options,
        TransferProgress& progress,
        bool& fullyTransferred
    ) {
        fullyTransferred = true;

        if (source == destination) {
            return Error::make(
                ErrorCode::InvalidOperation,
                "Source and destination refer to the same path: " + source.displayString()
            );
        }
        if (source.isSameOrAncestorOf(destination)) {
            return Error::make(
                ErrorCode::InvalidOperation,
                "Cannot copy or move a directory into itself or a subdirectory"
            );
        }

        auto srcStat = stat(source);
        if (!srcStat)
            return srcStat.error();

        auto dstStat = stat(destination);
        const bool dstExists = dstStat.ok();
        if (!dstExists && dstStat.error().code != ErrorCode::NotFound)
            return dstStat.error();

        if (srcStat->isDirectory()) {
            if (dstExists) {
                if (!dstStat->isDirectory()) {
                    switch (options.conflictPolicy) {
                        case ConflictPolicy::Fail:
                            return Error::make(
                                ErrorCode::AlreadyExists,
                                "Destination exists as a file: " + destination.displayString()
                            );
                        case ConflictPolicy::MergeKeepExisting:
                            fullyTransferred = false;
                            return Result<void>::success();
                        case ConflictPolicy::MergeOverwrite:
                        case ConflictPolicy::Overwrite:
                            if (auto rm = remove(destination, false); !rm)
                                return rm.error();
                            if (auto mk = mkdir(destination, true); !mk)
                                return mk.error();
                            break;
                    }
                } else {
                    switch (options.conflictPolicy) {
                        case ConflictPolicy::Fail:
                            return Error::make(
                                ErrorCode::AlreadyExists,
                                "Destination directory already exists: " + destination.displayString()
                            );
                        case ConflictPolicy::Overwrite:
                            // Replace directory completely
                            if (auto rm = remove(destination, true); !rm)
                                return rm.error();
                            if (auto mk = mkdir(destination, true); !mk)
                                return mk.error();
                            break;
                        case ConflictPolicy::MergeKeepExisting:
                        case ConflictPolicy::MergeOverwrite:
                            // Merge into existing directory (keep unrelated files untouched)
                            break;
                    }
                }
            } else {
                if (auto mk = mkdir(destination, true); !mk)
                    return mk.error();
            }

            auto children = list(source);
            if (!children)
                return children.error();

            for (const auto& entry : *children) {
                auto childSrc = Uri::parse(entry.uri);
                if (!childSrc)
                    continue;
                const Uri childDst = destination.child(entry.name);
                bool childFull = true;
                auto r = copyNodeRecursive(*childSrc, childDst, options, progress, childFull);
                if (!r)
                    return r.error();
                if (!childFull)
                    fullyTransferred = false;
            }
            return Result<void>::success();
        }

        // Source is a regular file (or symlink)
        if (dstExists) {
            if (dstStat->isDirectory()) {
                switch (options.conflictPolicy) {
                    case ConflictPolicy::Fail:
                        return Error::make(
                            ErrorCode::AlreadyExists,
                            "Destination exists as a directory: " + destination.displayString()
                        );
                    case ConflictPolicy::MergeKeepExisting:
                        fullyTransferred = false;
                        return Result<void>::success();
                    case ConflictPolicy::MergeOverwrite:
                    case ConflictPolicy::Overwrite:
                        if (auto rm = remove(destination, true); !rm)
                            return rm.error();
                        break;
                }
            } else {
                switch (options.conflictPolicy) {
                    case ConflictPolicy::Fail:
                        return Error::make(
                            ErrorCode::AlreadyExists,
                            "Destination file already exists: " + destination.displayString()
                        );
                    case ConflictPolicy::MergeKeepExisting:
                        fullyTransferred = false;
                        return Result<void>::success();
                    case ConflictPolicy::MergeOverwrite:
                    case ConflictPolicy::Overwrite:
                        break;
                }
            }
        }

        return copySingleFile(source, destination, options, progress);
    }

    Result<void> FileSystem::tallyTransferTotals(
        const Uri& source,
        TransferProgress& progress,
        const TransferOptions& options
    ) {
        if (options.onProgress && !options.onProgress(progress))
            return Error::make(ErrorCode::Cancelled, "Transfer cancelled");

        auto st = stat(source);
        if (!st)
            return st.error();

        if (st->isDirectory()) {
            auto children = list(source);
            if (!children)
                return children.error();
            for (const auto& entry : *children) {
                auto childUri = Uri::parse(entry.uri);
                if (!childUri) continue;
                if (entry.isDirectory()) {
                    if (auto r = tallyTransferTotals(*childUri, progress, options); !r)
                        return r.error();
                } else {
                    ++progress.totalFiles;
                    progress.totalBytes += entry.size;
                }
            }
        } else {
            ++progress.totalFiles;
            progress.totalBytes += st->size;
        }
        return Result<void>::success();
    }

    Result<void> FileSystem::copyItemWithProgress(
        const Uri& source,
        const Uri& destinationDirectory,
        const TransferOptions& options,
        TransferProgress& progress
    ) {
        if (isMountReadOnly(destinationDirectory))
            return Error::make(ErrorCode::PermissionDenied, "Destination mount is read-only");
        const std::string name = source.filename();
        if (name.empty())
            return Error::make(ErrorCode::InvalidOperation, "Cannot copy root directory directly");

        const Uri destination = destinationDirectory.child(name);
        bool fullyTransferred = true;
        return copyNodeRecursive(source, destination, options, progress, fullyTransferred);
    }

    Result<void> FileSystem::moveItemWithProgress(
        const Uri& source,
        const Uri& destinationDirectory,
        const TransferOptions& options,
        TransferProgress& progress
    ) {
        if (isMountReadOnly(source) || isMountReadOnly(destinationDirectory))
            return Error::make(ErrorCode::PermissionDenied, "Mount is read-only");

        const std::string name = source.filename();
        if (name.empty())
            return Error::make(ErrorCode::InvalidOperation, "Cannot move root directory directly");

        const Uri destination = destinationDirectory.child(name);
        if (source == destination)
            return Result<void>::success();

        if (source.isSameOrAncestorOf(destination)) {
            return Error::make(
                ErrorCode::InvalidOperation,
                "Cannot move a directory into itself or a subdirectory"
            );
        }

        // Fast path: same endpoint rename when destination doesn't exist or policy is Overwrite
        if (source.endpointKey() == destination.endpointKey()) {
            auto dstStat = stat(destination);
            const bool dstExists = dstStat.ok();
            if (!dstExists && dstStat.error().code != ErrorCode::NotFound)
                return dstStat.error();

            if (!dstExists) {
                auto rn = rename(source, destination);
                if (rn.ok()) {
                    ++progress.filesCompleted;
                    if (options.onProgress) (void)options.onProgress(progress);
                    return Result<void>::success();
                }
            } else if (options.conflictPolicy == ConflictPolicy::Fail) {
                return Error::make(
                    ErrorCode::AlreadyExists,
                    "Destination already exists: " + destination.displayString()
                );
            } else if (options.conflictPolicy == ConflictPolicy::Overwrite) {
                if (auto rm = remove(destination, dstStat->isDirectory()); !rm)
                    return rm.error();
                auto rn = rename(source, destination);
                if (rn.ok()) {
                    ++progress.filesCompleted;
                    if (options.onProgress) (void)options.onProgress(progress);
                    return Result<void>::success();
                }
            }
        }

        // Cross-protocol move or directory Merge move: copy recursively then clean up source
        bool fullyTransferred = true;
        auto cp = copyNodeRecursive(source, destination, options, progress, fullyTransferred);
        if (!cp)
            return cp.error();

        if (fullyTransferred) {
            return remove(source, true);
        }

        return Result<void>::success();
    }

    Result<void> FileSystem::copyItem(
        const Uri& source,
        const Uri& destinationDirectory,
        const TransferOptions& options
    ) {
        TransferProgress progress;
        if (options.onProgress) {
            if (auto t = tallyTransferTotals(source, progress, options); !t)
                return t.error();
            if (!options.onProgress(progress))
                return Error::make(ErrorCode::Cancelled, "Transfer cancelled");
        }
        return copyItemWithProgress(source, destinationDirectory, options, progress);
    }

    Result<void> FileSystem::moveItem(
        const Uri& source,
        const Uri& destinationDirectory,
        const TransferOptions& options
    ) {
        TransferProgress progress;
        if (options.onProgress) {
            if (auto t = tallyTransferTotals(source, progress, options); !t)
                return t.error();
            if (!options.onProgress(progress))
                return Error::make(ErrorCode::Cancelled, "Transfer cancelled");
        }
        return moveItemWithProgress(source, destinationDirectory, options, progress);
    }

    Result<void> FileSystem::copyItems(
        const std::vector<Uri>& sources,
        const Uri& destinationDirectory,
        const TransferOptions& options
    ) {
        TransferProgress progress;
        if (options.onProgress) {
            for (const auto& src : sources) {
                if (auto t = tallyTransferTotals(src, progress, options); !t)
                    return t.error();
            }
            if (!options.onProgress(progress))
                return Error::make(ErrorCode::Cancelled, "Transfer cancelled");
        }
        for (const auto& src : sources) {
            if (auto r = copyItemWithProgress(src, destinationDirectory, options, progress); !r)
                return r.error();
        }
        return Result<void>::success();
    }

    Result<void> FileSystem::moveItems(
        const std::vector<Uri>& sources,
        const Uri& destinationDirectory,
        const TransferOptions& options
    ) {
        TransferProgress progress;
        if (options.onProgress) {
            for (const auto& src : sources) {
                if (auto t = tallyTransferTotals(src, progress, options); !t)
                    return t.error();
            }
            if (!options.onProgress(progress))
                return Error::make(ErrorCode::Cancelled, "Transfer cancelled");
        }
        for (const auto& src : sources) {
            if (auto r = moveItemWithProgress(src, destinationDirectory, options, progress); !r)
                return r.error();
        }
        return Result<void>::success();
    }

    Result<MaterializedFile> FileSystem::materializeToLocalFile(const Uri& target, const std::filesystem::path& cacheDirectory) {
        auto backend = backendForScheme(target.scheme());
        if (!backend) {
            return Error::make(
                ErrorCode::UnsupportedProtocol,
                "No backend registered for scheme '" + target.scheme() + "'"
            );
        }

        if (auto native = backend->nativeLocalPath(target); native.has_value()) {
            auto st = stat(target);
            if (!st)
                return st.error();
            if (st->isDirectory())
                return Error::make(ErrorCode::IsADirectory, "Cannot materialize a directory to a file");
            return MaterializedFile(*native, false);
        }

        auto inRes = openRead(target);
        if (!inRes)
            return inRes.error();

        const auto tempPath = makeUniqueTempPath(target.filename(), cacheDirectory);
        std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
        if (!out)
            return Error::make(ErrorCode::IoError, "Failed to create temporary cache file");

        std::array<char, 65536> buf {};
        while (true) {
            auto r = (*inRes)->read(buf.data(), buf.size());
            if (!r) {
                out.close();
                std::error_code ec;
                std::filesystem::remove(tempPath, ec);
                return r.error();
            }
            if (r.value() == 0)
                break;
            out.write(buf.data(), static_cast<std::streamsize>(r.value()));
            if (!out) {
                out.close();
                std::error_code ec;
                std::filesystem::remove(tempPath, ec);
                return Error::make(ErrorCode::IoError, "Failed while writing temporary cache file");
            }
        }
        out.close();
        return MaterializedFile(tempPath, true);
    }

} // namespace kitfs
