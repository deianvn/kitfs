#include "backends/SmbBackend.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <string>

#if KITFS_HAS_CURL
#include "backends/CurlSupport.hpp"
#endif

namespace kitfs {

#if KITFS_HAS_CURL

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
