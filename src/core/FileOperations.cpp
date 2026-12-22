#include "kitfs/FileSystem.hpp"

#include <algorithm>
#include <type_traits>

namespace kitfs {
    namespace {
        Result<bool> isNativeSymlink(const VfsBackend* backend, const Uri& uri) {
            const auto path = backend ? backend->nativeLocalPath(uri) : std::nullopt;
            if (!path) return false;
            std::error_code error;
            const auto status = std::filesystem::symlink_status(*path, error);
            if (error && error != std::errc::no_such_file_or_directory)
                return Error::make(ErrorCode::IoError, "Cannot inspect deletion target: " + error.message(),
                                   error.value());
            return std::filesystem::is_symlink(status);
        }
    }

    Result<void> FileSystem::ensureConnected(const Uri& uri) {
        return executeWithReconnect<void>(
            uri,
            [](const std::shared_ptr<VfsBackend>&, const std::optional<Credentials>&) {
                return Result<void>::success();
            }
        );
    }

    // A connection attempt and the operation it serves share a single retry budget.
    struct FileSystem::Operation {
        FileSystem& fs;
        const Uri& uri;
        VfsBackend& backend;
        const std::string key;
        ReconnectPolicy policy;
        CredentialProvider provider;
        std::shared_ptr<EndpointSession> session;
        std::unique_lock<std::mutex> sessionLock;
        std::optional<Credentials> creds;
        int reconnectAttempts {};
        int authAttempts {};

        Operation(FileSystem& fs, const Uri& uri, VfsBackend& backend)
            : fs(fs), uri(uri), backend(backend), key(uri.endpointKey()) {
            {
                std::lock_guard lock(fs.registryMutex);
                policy = fs.policy;
                provider = fs.credProvider;
            }
            session = fs.sessionFor(key);
            sessionLock = std::unique_lock(session->mutex);
            creds = fs.resolveInitialCredentials(uri);
            if (!creds) creds = session->activeCredentials;
        }

        Result<void> requestCredentials(AuthReason reason, const std::string& message) {
            if (!provider || authAttempts >= policy.maxAuthAttempts) {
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

            fs.credentialStore.setForUri(uri, *provided);
            creds = std::move(provided);
            return Result<void>::success();
        }

        Result<void> connect() {
            if (backend.isConnected(key) && session->state == ConnectionState::Connected)
                return Result<void>::success();
            if (auto fresh = fs.credentialStore.findForUri(uri)) creds = std::move(fresh);
            if (!creds && fs.endpointRequiresCredentials(uri)) {
                auto requested = requestCredentials(AuthReason::MissingCredentials,
                                                    "Authentication required for " + uri.displayString());
                if (!requested) return requested;
            }
            session->state = ConnectionState::Reconnecting;
            auto connection = backend.connect(uri, creds);
            if (connection) {
                session->state = ConnectionState::Connected;
                session->activeCredentials = creds;
            } else {
                session->state = ConnectionState::Disconnected;
            }
            return connection;
        }

        Result<void> retryAfter(const Error& error) {
            if (error.isAuthError() && session->state != ConnectionState::AuthRequired) {
                // A host may have supplied credentials while the backend was connecting.
                auto fresh = !creds ? fs.credentialStore.findForUri(uri) : std::nullopt;
                if (fresh) {
                    creds = std::move(fresh);
                } else {
                    const auto reason = creds ? AuthReason::AuthFailed : AuthReason::MissingCredentials;
                    if (auto requested = requestCredentials(reason, error.message); !requested) return requested;
                }
                backend.disconnect(key);
                session->state = ConnectionState::Disconnected;
                return Result<void>::success();
            }
            if (error.isConnectionError()) {
                session->state = ConnectionState::Disconnected;
                if (policy.autoReconnectOnAccess && reconnectAttempts < policy.maxReconnectAttempts) {
                    ++reconnectAttempts;
                    backend.disconnect(key);
                    session->state = ConnectionState::Reconnecting;
                    return Result<void>::success();
                }
            }
            return error;
        }
    };

    template <typename T, typename Fn>
    Result<T> FileSystem::executeWithReconnect(const Uri& uri, Fn&& fn) {
        if (!uri.isValid()) return Error::make(ErrorCode::InvalidUri, "Invalid URI");
        auto backend = backendForScheme(uri.scheme());
        if (!backend)
            return Error::make(ErrorCode::UnsupportedProtocol, "No backend registered for scheme '" + uri.scheme() + "'");
        if (!backend->capabilities().requiresConnection) return fn(backend, std::nullopt);

        Operation operation(*this, uri, *backend);
        while (true) {
            auto connection = operation.connect();
            auto result = connection ? fn(backend, operation.creds) : Result<T>(connection.error());
            if (result) {
                operation.session->activeCredentials = operation.creds;
                return result;
            }
            if (auto retry = operation.retryAfter(result.error()); !retry) return retry.error();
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
        const auto link = isNativeSymlink(backendForScheme(target.scheme()).get(), target);
        if (!link) return link.error();
        if (*link) knownDir = false;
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
        if (target.isRoot())
            return Error::make(ErrorCode::InvalidOperation, "Cannot delete a filesystem root");
        const auto link = isNativeSymlink(backendForScheme(target.scheme()).get(), target);
        if (!link) return link.error();
        if (*link) return removeRecursiveInternal(target, false);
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

} // namespace kitfs
