#include "backends/FtpBackend.hpp"
#include "DirectoryListings.hpp"

#if KITFS_HAS_CURL

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace kitfs {

    namespace {

        std::string toFtpUrl(const Uri& uri, bool trailingSlash = false, bool rootOnly = false) {
            const bool isFtps = (uri.protocol() == Protocol::Ftps);
            std::string out = isFtps ? "ftps://" : "ftp://";
            if (uri.host().find(':') != std::string::npos)
                out += "[" + uri.host() + "]";
            else
                out += uri.host();

            const std::uint16_t defaultPort = isFtps ? 990 : 21;
            if (uri.effectivePort() != 0 && uri.effectivePort() != defaultPort)
                out += ":" + std::to_string(uri.effectivePort());

            if (rootOnly) {
                out += "/";
                return out;
            }

            std::string encoded = Uri::percentEncodePath(uri.path());
            if (encoded.empty())
                encoded = "/";
            if (trailingSlash && encoded.back() != '/')
                encoded.push_back('/');
            out += encoded;
            return out;
        }

        void applyFtpOptions(
            CURL* handle,
            const Uri& uri,
            char* errBuf,
            const std::optional<Credentials>& creds
        ) {
            detail::applyCommonCurlOptions(handle, errBuf, creds, false, false);
            curl_easy_setopt(handle, CURLOPT_FTP_FILEMETHOD, CURLFTPMETHOD_NOCWD);
            if (uri.protocol() == Protocol::Ftps) {
                curl_easy_setopt(handle, CURLOPT_USE_SSL, CURLUSESSL_ALL);
            }
        }

        std::size_t writeToStringCb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
            auto* out = static_cast<std::string*>(userdata);
            const std::size_t total = size * nmemb;
            out->append(ptr, total);
            return total;
        }

        std::size_t writeToVectorCb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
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

        std::size_t readFromSpanCb(char* buffer, std::size_t size, std::size_t nitems, void* userdata) {
            auto* reader = static_cast<SpanReader*>(userdata);
            const std::size_t capacity = size * nitems;
            if (reader->offset >= reader->size)
                return 0;
            const std::size_t toCopy = std::min(capacity, reader->size - reader->offset);
            std::memcpy(buffer, reader->data + reader->offset, toCopy);
            reader->offset += toCopy;
            return toCopy;
        }

        int seekSpanCb(void* userdata, curl_off_t offset, int origin) {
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

    } // namespace

    BackendCapabilities FtpBackend::capabilities() const noexcept {
        BackendCapabilities caps;
        caps.canServerSideCopy = false;
        caps.requiresConnection = true;
        return caps;
    }

    std::shared_ptr<FtpBackend::HandleSlot> FtpBackend::slotFor(const std::string& endpointKey) {
        std::lock_guard<std::mutex> lock(slotsMutex);
        auto& slot = slots[endpointKey];
        if (!slot)
            slot = std::make_shared<HandleSlot>();
        return slot;
    }

    Result<void> FtpBackend::connect(const Uri& endpoint, const std::optional<Credentials>& creds) {
        auto slot = slotFor(endpoint.endpointKey());
        std::lock_guard<std::mutex> lock(slot->mutex);
        slot->curl.reset();
        if (!slot->curl)
            return Error::make(ErrorCode::IoError, "Failed to create libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        std::string discard;
        const std::string url = toFtpUrl(endpoint, true, true);

        applyFtpOptions(slot->curl.get(), endpoint, errBuf, creds);
        curl_easy_setopt(slot->curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(slot->curl.get(), CURLOPT_NOBODY, 1L);
        curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCb);
        curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEDATA, &discard);

        const CURLcode rc = curl_easy_perform(slot->curl.get());
        long ftpCode = 0;
        curl_easy_getinfo(slot->curl.get(), CURLINFO_RESPONSE_CODE, &ftpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK) {
            slot->connected = false;
            return detail::mapCurlError(rc, ftpCode, errBuf, false, true, false, hadCreds);
        }

        slot->connected = true;
        return Result<void>::success();
    }

    void FtpBackend::disconnect(const std::string& endpointKey) {
        std::lock_guard<std::mutex> lock(slotsMutex);
        slots.erase(endpointKey);
    }

    bool FtpBackend::isConnected(const std::string& endpointKey) const {
        std::lock_guard<std::mutex> lock(slotsMutex);
        const auto it = slots.find(endpointKey);
        if (it == slots.end() || !it->second)
            return false;
        std::lock_guard<std::mutex> slock(it->second->mutex);
        return it->second->connected;
    }

    Result<std::vector<Entry>> FtpBackend::list(
        const Uri& directory,
        const std::optional<Credentials>& creds
    ) {
        auto slot = slotFor(directory.endpointKey());
        std::lock_guard<std::mutex> lock(slot->mutex);
        const bool hadCreds = creds.has_value() && !creds->empty();

        auto runList = [&](bool useMlsd) -> Result<std::vector<Entry>> {
            slot->curl.reset();
            char errBuf[CURL_ERROR_SIZE] {};
            std::string body;
            const std::string url = toFtpUrl(directory, true, false);

            applyFtpOptions(slot->curl.get(), directory, errBuf, creds);
            curl_easy_setopt(slot->curl.get(), CURLOPT_URL, url.c_str());
            if (useMlsd)
                curl_easy_setopt(slot->curl.get(), CURLOPT_CUSTOMREQUEST, "MLSD");
            curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCb);
            curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEDATA, &body);

            const CURLcode rc = curl_easy_perform(slot->curl.get());
            long ftpCode = 0;
            curl_easy_getinfo(slot->curl.get(), CURLINFO_RESPONSE_CODE, &ftpCode);
            if (rc != CURLE_OK) {
                return detail::mapCurlError(rc, ftpCode, errBuf, false, true, false, hadCreds);
            }
            return detail::parseFtpListing(directory, body, useMlsd);
        };

        // Prefer RFC 3659 MLSD; fall back to classic LIST if server does not implement MLSD.
        auto mlsdRes = runList(true);
        if (mlsdRes.ok())
            return mlsdRes;
        if (mlsdRes.error().isAuthError() || mlsdRes.error().isConnectionError() ||
            mlsdRes.error().code == ErrorCode::NotFound) {
            return mlsdRes.error();
        }
        return runList(false);
    }

    Result<Entry> FtpBackend::stat(
        const Uri& target,
        const std::optional<Credentials>& creds
    ) {
        if (target.isRoot()) {
            // Verify connection is alive if stating root
            auto conn = connect(target, creds);
            if (!conn)
                return conn.error();
            Entry root;
            root.name = "/";
            root.uri = target.withoutCredentials().toString(false);
            root.type = EntryType::Directory;
            return root;
        }

        // Listing the parent directory reliably identifies both files and directories on all FTP servers.
        auto parentEntries = list(target.parent(), creds);
        if (!parentEntries)
            return parentEntries.error();

        const std::string expectedName = target.filename();
        for (const auto& e : *parentEntries) {
            if (e.name == expectedName)
                return e;
        }
        return Error::make(ErrorCode::NotFound, "FTP path not found: " + target.displayString());
    }

    Result<std::unique_ptr<InputStream>> FtpBackend::openRead(
        const Uri& target,
        const std::optional<Credentials>& creds
    ) {
        auto slot = slotFor(target.endpointKey());
        std::lock_guard<std::mutex> lock(slot->mutex);
        slot->curl.reset();

        char errBuf[CURL_ERROR_SIZE] {};
        std::vector<std::uint8_t> data;
        const std::string url = toFtpUrl(target, false, false);

        applyFtpOptions(slot->curl.get(), target, errBuf, creds);
        curl_easy_setopt(slot->curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEFUNCTION, writeToVectorCb);
        curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEDATA, &data);

        const CURLcode rc = curl_easy_perform(slot->curl.get());
        long ftpCode = 0;
        curl_easy_getinfo(slot->curl.get(), CURLINFO_RESPONSE_CODE, &ftpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK)
            return detail::mapCurlError(rc, ftpCode, errBuf, false, true, false, hadCreds);

        return std::unique_ptr<InputStream>(new MemoryInputStream(std::move(data)));
    }

    Result<std::unique_ptr<OutputStream>> FtpBackend::openWrite(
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

    Result<void> FtpBackend::writeAllBytes(
        const Uri& target,
        WriteMode mode,
        std::span<const std::uint8_t> data,
        const std::optional<Credentials>& creds
    ) {
        if (mode == WriteMode::CreateExclusive) {
            auto st = stat(target, creds);
            if (st.ok())
                return Error::make(ErrorCode::AlreadyExists, "FTP file already exists");
            if (st.error().code != ErrorCode::NotFound)
                return st.error();
        }

        auto slot = slotFor(target.endpointKey());
        std::lock_guard<std::mutex> lock(slot->mutex);
        slot->curl.reset();

        char errBuf[CURL_ERROR_SIZE] {};
        SpanReader reader { data.data(), data.size(), 0 };
        const std::string url = toFtpUrl(target, false, false);

        applyFtpOptions(slot->curl.get(), target, errBuf, creds);
        curl_easy_setopt(slot->curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(slot->curl.get(), CURLOPT_UPLOAD, 1L);
        curl_easy_setopt(slot->curl.get(), CURLOPT_READFUNCTION, readFromSpanCb);
        curl_easy_setopt(slot->curl.get(), CURLOPT_READDATA, &reader);
        curl_easy_setopt(slot->curl.get(), CURLOPT_SEEKFUNCTION, seekSpanCb);
        curl_easy_setopt(slot->curl.get(), CURLOPT_SEEKDATA, &reader);
        curl_easy_setopt(slot->curl.get(), CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(data.size()));

        const CURLcode rc = curl_easy_perform(slot->curl.get());
        long ftpCode = 0;
        curl_easy_getinfo(slot->curl.get(), CURLINFO_RESPONSE_CODE, &ftpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK)
            return detail::mapCurlError(rc, ftpCode, errBuf, false, true, false, hadCreds);

        return Result<void>::success();
    }

    Result<void> FtpBackend::mkdir(
        const Uri& directory,
        const std::optional<Credentials>& creds
    ) {
        auto slot = slotFor(directory.endpointKey());
        std::lock_guard<std::mutex> lock(slot->mutex);
        slot->curl.reset();

        char errBuf[CURL_ERROR_SIZE] {};
        std::string discard;
        const std::string rootUrl = toFtpUrl(directory, true, true);

        detail::CurlSlist quote;
        quote.append("MKD " + directory.path());

        applyFtpOptions(slot->curl.get(), directory, errBuf, creds);
        curl_easy_setopt(slot->curl.get(), CURLOPT_URL, rootUrl.c_str());
        curl_easy_setopt(slot->curl.get(), CURLOPT_NOBODY, 1L);
        curl_easy_setopt(slot->curl.get(), CURLOPT_QUOTE, quote.get());
        curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCb);
        curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEDATA, &discard);

        const CURLcode rc = curl_easy_perform(slot->curl.get());
        long ftpCode = 0;
        curl_easy_getinfo(slot->curl.get(), CURLINFO_RESPONSE_CODE, &ftpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK) {
            if (ftpCode == 550)
                return Error::make(ErrorCode::AlreadyExists, "FTP directory already exists or cannot be created", 550);
            return detail::mapCurlError(rc, ftpCode, errBuf, false, true, false, hadCreds);
        }
        return Result<void>::success();
    }

    Result<void> FtpBackend::remove(
        const Uri& target,
        bool isDirectory,
        const std::optional<Credentials>& creds
    ) {
        auto slot = slotFor(target.endpointKey());
        std::lock_guard<std::mutex> lock(slot->mutex);
        slot->curl.reset();

        char errBuf[CURL_ERROR_SIZE] {};
        std::string discard;
        const std::string rootUrl = toFtpUrl(target, true, true);

        detail::CurlSlist quote;
        quote.append((isDirectory ? "RMD " : "DELE ") + target.path());

        applyFtpOptions(slot->curl.get(), target, errBuf, creds);
        curl_easy_setopt(slot->curl.get(), CURLOPT_URL, rootUrl.c_str());
        curl_easy_setopt(slot->curl.get(), CURLOPT_NOBODY, 1L);
        curl_easy_setopt(slot->curl.get(), CURLOPT_QUOTE, quote.get());
        curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCb);
        curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEDATA, &discard);

        const CURLcode rc = curl_easy_perform(slot->curl.get());
        long ftpCode = 0;
        curl_easy_getinfo(slot->curl.get(), CURLINFO_RESPONSE_CODE, &ftpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK)
            return detail::mapCurlError(rc, ftpCode, errBuf, false, true, false, hadCreds);

        return Result<void>::success();
    }

    Result<void> FtpBackend::rename(
        const Uri& source,
        const Uri& destination,
        const std::optional<Credentials>& creds
    ) {
        auto slot = slotFor(source.endpointKey());
        std::lock_guard<std::mutex> lock(slot->mutex);
        slot->curl.reset();

        char errBuf[CURL_ERROR_SIZE] {};
        std::string discard;
        const std::string rootUrl = toFtpUrl(source, true, true);

        detail::CurlSlist quote;
        quote.append("RNFR " + source.path());
        quote.append("RNTO " + destination.path());

        applyFtpOptions(slot->curl.get(), source, errBuf, creds);
        curl_easy_setopt(slot->curl.get(), CURLOPT_URL, rootUrl.c_str());
        curl_easy_setopt(slot->curl.get(), CURLOPT_NOBODY, 1L);
        curl_easy_setopt(slot->curl.get(), CURLOPT_QUOTE, quote.get());
        curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEFUNCTION, writeToStringCb);
        curl_easy_setopt(slot->curl.get(), CURLOPT_WRITEDATA, &discard);

        const CURLcode rc = curl_easy_perform(slot->curl.get());
        long ftpCode = 0;
        curl_easy_getinfo(slot->curl.get(), CURLINFO_RESPONSE_CODE, &ftpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc != CURLE_OK)
            return detail::mapCurlError(rc, ftpCode, errBuf, false, true, false, hadCreds);

        return Result<void>::success();
    }

} // namespace kitfs

#endif // KITFS_HAS_CURL
