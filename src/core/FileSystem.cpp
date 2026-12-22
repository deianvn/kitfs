#include "kitfs/FileSystem.hpp"
#include "StringUtil.hpp"

#include "backends/LocalBackend.hpp"
#include "backends/SmbBackend.hpp"
#if KITFS_HAS_CURL
#include "backends/FtpBackend.hpp"
#include "backends/WebDavBackend.hpp"
#endif

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace kitfs {

    FileSystem::FileSystem(TextEncoding defaultFilenameEncoding, std::shared_ptr<RecycleBin> recycleBin)
        : recycleService(std::move(recycleBin)), defaultFilenameEnc(defaultFilenameEncoding) {
        if (!recycleService) throw std::invalid_argument("FileSystem requires a recycle-bin service");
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
        backends[detail::toLowerCopy(scheme)] = std::move(backend);
    }

    std::shared_ptr<VfsBackend> FileSystem::backendForScheme(std::string_view scheme) const {
        std::lock_guard<std::mutex> lock(registryMutex);
        const auto it = backends.find(detail::toLowerCopy(scheme));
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

} // namespace kitfs
