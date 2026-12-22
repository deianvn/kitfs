#include "backends/WebDavBackend.hpp"
#include "DirectoryListings.hpp"

#if KITFS_HAS_CURL

#include "backends/CurlSupport.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace kitfs {

    namespace {

        std::size_t writeToStringCallback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
            auto* out = static_cast<std::string*>(userdata);
            const std::size_t total = size * nmemb;
            out->append(ptr, total);
            return total;
        }

        struct SpanReader {
            const std::uint8_t* data { nullptr };
            std::size_t size { 0 };
            std::size_t offset { 0 };
        };

        std::size_t readFromSpanCallback(char* buffer, std::size_t size, std::size_t nitems, void* userdata) {
            auto* reader = static_cast<SpanReader*>(userdata);
            const std::size_t capacity = size * nitems;
            if (reader->offset >= reader->size)
                return 0;
            const std::size_t toCopy = std::min(capacity, reader->size - reader->offset);
            std::memcpy(buffer, reader->data + reader->offset, toCopy);
            reader->offset += toCopy;
            return toCopy;
        }

        int seekSpanCallback(void* userdata, curl_off_t offset, int origin) {
            auto* reader = static_cast<SpanReader*>(userdata);
            std::int64_t next = 0;
            if (origin == SEEK_SET)
                next = static_cast<std::int64_t>(offset);
            else if (origin == SEEK_CUR)
                next = static_cast<std::int64_t>(reader->offset) + static_cast<std::int64_t>(offset);
            else if (origin == SEEK_END)
                next = static_cast<std::int64_t>(reader->size) + static_cast<std::int64_t>(offset);
            else
                return CURL_SEEKFUNC_CANTSEEK;
            if (next < 0 || static_cast<std::size_t>(next) > reader->size)
                return CURL_SEEKFUNC_FAIL;
            reader->offset = static_cast<std::size_t>(next);
            return CURL_SEEKFUNC_OK;
        }

        // Minimal, namespace-aware XML helpers tailored for WebDAV RFC 4918 multistatus responses.
        constexpr const char* kPropfindBody =
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
            "<d:propfind xmlns:d=\"DAV:\">"
            "<d:prop>"
            "<d:resourcetype/>"
            "<d:getcontentlength/>"
            "<d:getlastmodified/>"
            "<d:getcontenttype/>"
            "</d:prop>"
            "</d:propfind>";

    } // namespace

    std::string WebDavBackend::toHttpUrl(const Uri& uri, bool trailingSlash) {
        const bool tls = (uri.protocol() == Protocol::WebDavs || uri.scheme() == "https");
        std::string out = tls ? "https://" : "http://";
        if (uri.host().find(':') != std::string::npos)
            out += "[" + uri.host() + "]";
        else
            out += uri.host();

        const std::uint16_t defaultPort = tls ? 443 : 80;
        if (uri.effectivePort() != 0 && uri.effectivePort() != defaultPort)
            out += ":" + std::to_string(uri.effectivePort());

        std::string encodedPath = Uri::percentEncodePath(uri.path());
        if (encodedPath.empty())
            encodedPath = "/";
        if (trailingSlash && encodedPath.back() != '/')
            encodedPath.push_back('/');
        out += encodedPath;
        return out;
    }

    BackendCapabilities WebDavBackend::capabilities() const noexcept {
        BackendCapabilities caps;
        caps.canServerSideCopy = true;
        caps.requiresConnection = true;
        return caps;
    }

    Result<void> WebDavBackend::connect(const Uri& endpoint, const std::optional<Credentials>& creds) {
        auto st = propfind(endpoint, 0, creds);
        if (!st && st.error().code != ErrorCode::NotFound)
            return st.error();

        std::lock_guard<std::mutex> lock(stateMutex);
        connectedEndpoints.insert(endpoint.endpointKey());
        return Result<void>::success();
    }

    void WebDavBackend::disconnect(const std::string& endpointKey) {
        std::lock_guard<std::mutex> lock(stateMutex);
        connectedEndpoints.erase(endpointKey);
    }

    bool WebDavBackend::isConnected(const std::string& endpointKey) const {
        std::lock_guard<std::mutex> lock(stateMutex);
        return connectedEndpoints.find(endpointKey) != connectedEndpoints.end();
    }

    Result<std::vector<Entry>> WebDavBackend::propfind(
        const Uri& target,
        int depth,
        const std::optional<Credentials>& creds
    ) {
        detail::CurlEasy curl;
        if (!curl)
            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        std::string responseBody;
        const std::string url = toHttpUrl(target, depth > 0);

        detail::applyCommonCurlOptions(curl.get(), errBuf, creds, true);
        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, "PROPFIND");
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, kPropfindBody);
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(std::strlen(kPropfindBody)));
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCallback);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &responseBody);

        detail::CurlSlist headers;
        headers.append(depth == 0 ? "Depth: 0" : "Depth: 1");
        headers.append("Content-Type: application/xml; charset=utf-8");
        headers.append("Expect:");
        curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());

        const CURLcode rc = curl_easy_perform(curl.get());
        long httpCode = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);

        const bool hadCreds = creds.has_value() && !creds->empty();
        if (rc != CURLE_OK || (httpCode != 207 && httpCode != 200)) {
            return detail::mapCurlError(rc, httpCode, errBuf, true, false, false, hadCreds);
        }

        return detail::parseWebDavListing(target, responseBody, depth);
    }

    Result<std::vector<Entry>> WebDavBackend::list(
        const Uri& directory,
        const std::optional<Credentials>& creds
    ) {
        return propfind(directory, 1, creds);
    }

    Result<Entry> WebDavBackend::stat(
        const Uri& target,
        const std::optional<Credentials>& creds
    ) {
        auto entries = propfind(target, 0, creds);
        if (!entries)
            return entries.error();
        if (entries->empty())
            return Error::make(ErrorCode::NotFound, "WebDAV resource not found: " + target.displayString());
        return entries->front();
    }

    Result<std::unique_ptr<OutputStream>> WebDavBackend::openWrite(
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

    Result<void> WebDavBackend::writeAllBytes(
        const Uri& target,
        WriteMode mode,
        std::span<const std::uint8_t> data,
        const std::optional<Credentials>& creds
    ) {
        detail::CurlEasy curl;
        if (!curl)
            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        std::string discard;
        SpanReader reader { data.data(), data.size(), 0 };
        const std::string url = toHttpUrl(target, false);

        detail::applyCommonCurlOptions(curl.get(), errBuf, creds, true);
        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_UPLOAD, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_READFUNCTION, readFromSpanCallback);
        curl_easy_setopt(curl.get(), CURLOPT_READDATA, &reader);
        curl_easy_setopt(curl.get(), CURLOPT_SEEKFUNCTION, seekSpanCallback);
        curl_easy_setopt(curl.get(), CURLOPT_SEEKDATA, &reader);
        curl_easy_setopt(curl.get(), CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(data.size()));
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCallback);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &discard);

        detail::CurlSlist headers;
        headers.append("Expect:");
        if (mode == WriteMode::CreateExclusive)
            headers.append("If-None-Match: *");
        curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());

        const CURLcode rc = curl_easy_perform(curl.get());
        long httpCode = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK || httpCode < 200 || httpCode >= 300) {
            return detail::mapCurlError(rc, httpCode, errBuf, true, false, false, hadCreds);
        }

        return Result<void>::success();
    }

    Result<void> WebDavBackend::mkdir(
        const Uri& directory,
        const std::optional<Credentials>& creds
    ) {
        detail::CurlEasy curl;
        if (!curl)
            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        std::string discard;
        const std::string url = toHttpUrl(directory, true);

        detail::applyCommonCurlOptions(curl.get(), errBuf, creds, true);
        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, "MKCOL");
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCallback);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &discard);

        const CURLcode rc = curl_easy_perform(curl.get());
        long httpCode = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK || (httpCode != 201 && httpCode != 200 && httpCode != 204)) {
            return detail::mapCurlError(rc, httpCode, errBuf, true, false, false, hadCreds);
        }

        return Result<void>::success();
    }

    Result<void> WebDavBackend::remove(
        const Uri& target,
        bool isDirectory,
        const std::optional<Credentials>& creds
    ) {
        detail::CurlEasy curl;
        if (!curl)
            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        std::string discard;
        const std::string url = toHttpUrl(target, isDirectory);

        detail::applyCommonCurlOptions(curl.get(), errBuf, creds, true);
        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, "DELETE");
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCallback);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &discard);

        const CURLcode rc = curl_easy_perform(curl.get());
        long httpCode = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK || (httpCode != 200 && httpCode != 202 && httpCode != 204)) {
            return detail::mapCurlError(rc, httpCode, errBuf, true, false, false, hadCreds);
        }

        return Result<void>::success();
    }

    Result<void> WebDavBackend::rename(
        const Uri& source,
        const Uri& destination,
        const std::optional<Credentials>& creds
    ) {
        detail::CurlEasy curl;
        if (!curl)
            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        std::string discard;
        const std::string srcUrl = toHttpUrl(source, false);
        const std::string dstUrl = toHttpUrl(destination, false);

        detail::applyCommonCurlOptions(curl.get(), errBuf, creds, true);
        curl_easy_setopt(curl.get(), CURLOPT_URL, srcUrl.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, "MOVE");
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCallback);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &discard);

        detail::CurlSlist headers;
        headers.append("Destination: " + dstUrl);
        headers.append("Overwrite: T");
        curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());

        const CURLcode rc = curl_easy_perform(curl.get());
        long httpCode = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK || (httpCode != 201 && httpCode != 204 && httpCode != 200)) {
            return detail::mapCurlError(rc, httpCode, errBuf, true, false, false, hadCreds);
        }

        return Result<void>::success();
    }

    Result<void> WebDavBackend::serverSideCopy(
        const Uri& source,
        const Uri& destination,
        bool overwrite,
        const std::optional<Credentials>& creds
    ) {
        detail::CurlEasy curl;
        if (!curl)
            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        std::string discard;
        const std::string srcUrl = toHttpUrl(source, false);
        const std::string dstUrl = toHttpUrl(destination, false);

        detail::applyCommonCurlOptions(curl.get(), errBuf, creds, true);
        curl_easy_setopt(curl.get(), CURLOPT_URL, srcUrl.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, "COPY");
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCallback);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &discard);

        detail::CurlSlist headers;
        headers.append("Destination: " + dstUrl);
        headers.append(overwrite ? "Overwrite: T" : "Overwrite: F");
        curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());

        const CURLcode rc = curl_easy_perform(curl.get());
        long httpCode = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK || (httpCode != 201 && httpCode != 204 && httpCode != 200)) {
            return detail::mapCurlError(rc, httpCode, errBuf, true, false, false, hadCreds);
        }

        return Result<void>::success();
    }

} // namespace kitfs

#endif // KITFS_HAS_CURL
