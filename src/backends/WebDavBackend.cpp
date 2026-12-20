#include "backends/WebDavBackend.hpp"

#if KITFS_HAS_CURL

#include "backends/CurlSupport.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace kitfs {

    namespace {

        std::string toLowerCopy(std::string_view sv) {
            std::string out(sv);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        std::string toHttpUrl(const Uri& uri, bool trailingSlash = false) {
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

        std::size_t writeToStringCallback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
            auto* out = static_cast<std::string*>(userdata);
            const std::size_t total = size * nmemb;
            out->append(ptr, total);
            return total;
        }

        std::size_t writeToVectorCallback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
            auto* out = static_cast<std::vector<std::uint8_t>*>(userdata);
            const std::size_t total = size * nmemb;
            const auto* bytes = reinterpret_cast<const std::uint8_t*>(ptr);
            out->insert(out->end(), bytes, bytes + total);
            return total;
        }

        struct RangeHeaderCapture {
            std::optional<std::uint64_t> totalSize;
        };

        std::size_t headerRangeCallback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
            const std::size_t total = size * nmemb;
            auto* cap = static_cast<RangeHeaderCapture*>(userdata);
            std::string_view line(ptr, total);
            const std::string lower = toLowerCopy(line);
            // Parse "Content-Range: bytes 0-524287/12345678"
            if (lower.rfind("content-range:", 0) == 0) {
                const auto slash = line.find('/');
                if (slash != std::string_view::npos) {
                    std::string_view sizePart = line.substr(slash + 1);
                    while (!sizePart.empty() &&
                           (sizePart.front() == ' ' || sizePart.front() == '\t')) {
                        sizePart.remove_prefix(1);
                    }
                    while (!sizePart.empty() &&
                           (sizePart.back() == '\r' || sizePart.back() == '\n' || sizePart.back() == ' ')) {
                        sizePart.remove_suffix(1);
                    }
                    if (!sizePart.empty() && sizePart != "*") {
                        std::uint64_t parsed = 0;
                        const auto [endPtr, ec] = std::from_chars(
                            sizePart.data(), sizePart.data() + sizePart.size(), parsed
                        );
                        if (ec == std::errc() && endPtr == sizePart.data() + sizePart.size()) {
                            cap->totalSize = parsed;
                        }
                    }
                }
            }
            return total;
        }

        // Seekable HTTP Range InputStream for WebDAV/WebDAVS streaming (e.g. multi-GB video files)
        // with a 512 KB sliding chunk buffer and persistent libcurl keep-alive handle.
        class WebDavRangeInputStream final : public InputStream {
        public:
            static constexpr std::size_t kChunkBytes = 512 * 1024;

            WebDavRangeInputStream(
                std::string httpUrl,
                std::optional<Credentials> creds,
                std::uint64_t totalFileSize,
                std::vector<std::uint8_t> initialChunk
            )
                : url(std::move(httpUrl)),
                  credentials(std::move(creds)),
                  totalSize(totalFileSize),
                  bufStart(0),
                  buffer(std::move(initialChunk)) {}

            ~WebDavRangeInputStream() override { close(); }

            Result<std::size_t> read(void* outBuf, std::size_t count) override {
                std::lock_guard<std::mutex> lock(mutex);
                if (closed)
                    return Error::make(ErrorCode::InvalidOperation, "WebDAV stream closed");
                if (count == 0 || cursor >= totalSize)
                    return static_cast<std::size_t>(0);

                // Serve directly from cached chunk if cursor falls inside [bufStart, bufStart + buffer.size())
                if (cursor < bufStart || cursor >= bufStart + buffer.size()) {
                    auto fetchRes = fetchChunkLocked(cursor, std::max<std::size_t>(count, kChunkBytes));
                    if (!fetchRes)
                        return fetchRes.error();
                }

                if (cursor < bufStart || cursor >= bufStart + buffer.size())
                    return static_cast<std::size_t>(0);

                const std::size_t offsetInBuf = static_cast<std::size_t>(cursor - bufStart);
                const std::size_t avail = buffer.size() - offsetInBuf;
                const std::size_t toCopy = std::min(count, avail);
                std::memcpy(outBuf, buffer.data() + offsetInBuf, toCopy);
                cursor += toCopy;
                return toCopy;
            }

            bool canSeek() const noexcept override { return true; }

            Result<std::uint64_t> seek(std::uint64_t offset) override {
                std::lock_guard<std::mutex> lock(mutex);
                if (closed)
                    return Error::make(ErrorCode::InvalidOperation, "WebDAV stream closed");
                cursor = std::min(offset, totalSize);
                return cursor;
            }

            std::uint64_t tell() const noexcept override {
                std::lock_guard<std::mutex> lock(mutex);
                return cursor;
            }

            std::optional<std::uint64_t> size() const noexcept override {
                return totalSize;
            }

            void close() noexcept override {
                std::lock_guard<std::mutex> lock(mutex);
                closed = true;
                buffer.clear();
                curl = detail::CurlEasy {};
            }

        private:
            Result<void> fetchChunkLocked(std::uint64_t startOffset, std::size_t maxLen) {
                if (startOffset >= totalSize) {
                    bufStart = startOffset;
                    buffer.clear();
                    return Result<void>::success();
                }

                if (!curl) {
                    curl = detail::CurlEasy {};
                    if (!curl)
                        return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");
                } else {
                    curl_easy_reset(curl.get());
                }

                const std::uint64_t chunkLen = std::min<std::uint64_t>(
                    std::min<std::size_t>(maxLen, 2 * 1024 * 1024),
                    totalSize - startOffset
                );
                const std::uint64_t endOffset = startOffset + chunkLen - 1;
                const std::string rangeStr = std::to_string(startOffset) + "-" + std::to_string(endOffset);

                char errBuf[CURL_ERROR_SIZE] {};
                std::vector<std::uint8_t> fetched;
                fetched.reserve(static_cast<std::size_t>(chunkLen));

                detail::applyCommonCurlOptions(curl.get(), errBuf, credentials, true);
                curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
                curl_easy_setopt(curl.get(), CURLOPT_HTTPGET, 1L);
                curl_easy_setopt(curl.get(), CURLOPT_RANGE, rangeStr.c_str());
                curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeToVectorCallback);
                curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &fetched);

                const CURLcode rc = curl_easy_perform(curl.get());
                long httpCode = 0;
                curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);
                const bool hadCreds = credentials.has_value() && !credentials->empty();

                if (rc != CURLE_OK || (httpCode != 206 && httpCode != 200)) {
                    return detail::mapCurlError(rc, httpCode, errBuf, true, false, false, hadCreds);
                }

                if (httpCode == 200 && startOffset > 0) {
                    // Server fell back to full file despite Range request; slice from startOffset
                    if (startOffset < fetched.size()) {
                        bufStart = startOffset;
                        buffer.assign(
                            fetched.begin() + static_cast<std::ptrdiff_t>(startOffset),
                            fetched.end()
                        );
                    } else {
                        bufStart = startOffset;
                        buffer.clear();
                    }
                    return Result<void>::success();
                }

                bufStart = startOffset;
                buffer = std::move(fetched);
                return Result<void>::success();
            }

            mutable std::mutex mutex;
            std::string url;
            std::optional<Credentials> credentials;
            std::uint64_t totalSize { 0 };
            std::uint64_t cursor { 0 };
            std::uint64_t bufStart { 0 };
            std::vector<std::uint8_t> buffer;
            detail::CurlEasy curl;
            bool closed { false };
        };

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
        std::string xmlUnescape(std::string_view input) {
            std::string out;
            out.reserve(input.size());
            for (std::size_t i = 0; i < input.size(); ++i) {
                if (input[i] == '&') {
                    const std::size_t semi = input.find(';', i + 1);
                    if (semi != std::string_view::npos && semi - i <= 10) {
                        const std::string_view entity = input.substr(i + 1, semi - i - 1);
                        if (entity == "amp") { out.push_back('&'); i = semi; continue; }
                        if (entity == "lt") { out.push_back('<'); i = semi; continue; }
                        if (entity == "gt") { out.push_back('>'); i = semi; continue; }
                        if (entity == "quot") { out.push_back('"'); i = semi; continue; }
                        if (entity == "apos") { out.push_back('\''); i = semi; continue; }
                        if (entity.size() >= 2 && entity[0] == '#') {
                            unsigned int codepoint = 0;
                            int base = 10;
                            std::string_view num = entity.substr(1);
                            if (!num.empty() && (num[0] == 'x' || num[0] == 'X')) {
                                base = 16;
                                num.remove_prefix(1);
                            }
                            auto [ptr, ec] = std::from_chars(num.data(), num.data() + num.size(), codepoint, base);
                            if (ec == std::errc() && ptr == num.data() + num.size() && codepoint < 128) {
                                out.push_back(static_cast<char>(codepoint));
                                i = semi;
                                continue;
                            }
                        }
                    }
                }
                out.push_back(input[i]);
            }
            return out;
        }

        std::string trimWhitespace(std::string_view sv) {
            while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())))
                sv.remove_prefix(1);
            while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())))
                sv.remove_suffix(1);
            return std::string(sv);
        }

        // Extracts tag local name (stripping optional namespace prefix "d:" / "lp1:") in lowercase.
        std::string tagLocalName(std::string_view rawTag) {
            if (const std::size_t colon = rawTag.rfind(':'); colon != std::string_view::npos)
                rawTag = rawTag.substr(colon + 1);
            return toLowerCopy(rawTag);
        }

        // Finds all direct or nested elements matching `localName` (non-overlapping), returning their inner XML.
        std::vector<std::string_view> extractElements(std::string_view xml, std::string_view localName) {
            std::vector<std::string_view> results;
            const std::string target = toLowerCopy(localName);
            std::size_t pos = 0;

            while (pos < xml.size()) {
                const std::size_t lt = xml.find('<', pos);
                if (lt == std::string_view::npos)
                    break;
                if (lt + 1 >= xml.size())
                    break;
                // Skip comments, processing instructions, CDATA, closing tags
                if (xml[lt + 1] == '!' || xml[lt + 1] == '?' || xml[lt + 1] == '/') {
                    const std::size_t gt = xml.find('>', lt + 1);
                    if (gt == std::string_view::npos)
                        break;
                    pos = gt + 1;
                    continue;
                }

                const std::size_t gt = xml.find('>', lt + 1);
                if (gt == std::string_view::npos)
                    break;

                // Extract opening tag name
                std::size_t nameEnd = lt + 1;
                while (nameEnd < gt && !std::isspace(static_cast<unsigned char>(xml[nameEnd])) &&
                       xml[nameEnd] != '/') {
                    ++nameEnd;
                }
                const std::string_view rawName = xml.substr(lt + 1, nameEnd - (lt + 1));
                const bool selfClosing = (gt > lt + 1 && xml[gt - 1] == '/');

                if (tagLocalName(rawName) != target) {
                    pos = gt + 1;
                    continue;
                }

                if (selfClosing) {
                    results.emplace_back();
                    pos = gt + 1;
                    continue;
                }

                // Scan for matching closing tag (tracking nesting of same localName)
                int depth = 1;
                std::size_t scan = gt + 1;
                std::size_t closeStart = std::string_view::npos;
                std::size_t afterClose = xml.size();

                while (scan < xml.size() && depth > 0) {
                    const std::size_t nextLt = xml.find('<', scan);
                    if (nextLt == std::string_view::npos)
                        break;
                    const std::size_t nextGt = xml.find('>', nextLt + 1);
                    if (nextGt == std::string_view::npos)
                        break;

                    if (nextLt + 1 < xml.size() && xml[nextLt + 1] == '/') {
                        std::size_t cEnd = nextLt + 2;
                        while (cEnd < nextGt && !std::isspace(static_cast<unsigned char>(xml[cEnd])))
                            ++cEnd;
                        if (tagLocalName(xml.substr(nextLt + 2, cEnd - (nextLt + 2))) == target) {
                            --depth;
                            if (depth == 0) {
                                closeStart = nextLt;
                                afterClose = nextGt + 1;
                                break;
                            }
                        }
                    } else if (nextLt + 1 < xml.size() && xml[nextLt + 1] != '!' && xml[nextLt + 1] != '?') {
                        const bool innerSelfClosing = (nextGt > nextLt + 1 && xml[nextGt - 1] == '/');
                        if (!innerSelfClosing) {
                            std::size_t oEnd = nextLt + 1;
                            while (oEnd < nextGt && !std::isspace(static_cast<unsigned char>(xml[oEnd])) &&
                                   xml[oEnd] != '/') {
                                ++oEnd;
                            }
                            if (tagLocalName(xml.substr(nextLt + 1, oEnd - (nextLt + 1))) == target)
                                ++depth;
                        }
                    }
                    scan = nextGt + 1;
                }

                if (closeStart != std::string_view::npos) {
                    results.push_back(xml.substr(gt + 1, closeStart - (gt + 1)));
                    pos = afterClose;
                } else {
                    pos = gt + 1;
                }
            }
            return results;
        }

        std::optional<std::string> extractFirstText(std::string_view xml, std::string_view localName) {
            auto elems = extractElements(xml, localName);
            if (elems.empty())
                return std::nullopt;
            return trimWhitespace(xmlUnescape(elems.front()));
        }

        bool hasElement(std::string_view xml, std::string_view localName) {
            return !extractElements(xml, localName).empty();
        }

        std::optional<std::int64_t> parseHttpDate(std::string_view dateStr) {
            std::string s = trimWhitespace(dateStr);
            if (s.empty())
                return std::nullopt;

            std::tm tm {};
            // RFC 1123: "Sat, 19 Dec 2026 15:05:11 GMT"
            std::istringstream ss(s);
            ss.imbue(std::locale::classic());
            ss >> std::get_time(&tm, "%a, %d %b %Y %H:%M:%S");
            if (!ss.fail()) {
#if defined(_WIN32)
                return static_cast<std::int64_t>(_mkgmtime(&tm));
#else
                return static_cast<std::int64_t>(timegm(&tm));
#endif
            }

            // ISO 8601: "2026-12-19T15:05:11Z"
            std::tm isoTm {};
            std::istringstream iso(s);
            iso.imbue(std::locale::classic());
            iso >> std::get_time(&isoTm, "%Y-%m-%dT%H:%M:%S");
            if (!iso.fail()) {
#if defined(_WIN32)
                return static_cast<std::int64_t>(_mkgmtime(&isoTm));
#else
                return static_cast<std::int64_t>(timegm(&isoTm));
#endif
            }
            return std::nullopt;
        }

        std::string extractPathFromHref(std::string_view href) {
            std::string decodedHref = trimWhitespace(href);
            // If full URL (http://host/path), extract path portion
            if (const std::size_t schemePos = decodedHref.find("://"); schemePos != std::string::npos) {
                const std::size_t slashPos = decodedHref.find('/', schemePos + 3);
                if (slashPos == std::string::npos)
                    decodedHref = "/";
                else
                    decodedHref = decodedHref.substr(slashPos);
            }
            if (const std::size_t qPos = decodedHref.find('?'); qPos != std::string::npos)
                decodedHref.resize(qPos);
            return Uri::normalizePath(Uri::percentDecode(decodedHref));
        }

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

        std::vector<Entry> entries;
        const auto responses = extractElements(responseBody, "response");
        const std::string baseNormalizedPath = target.path();

        for (std::string_view respXml : responses) {
            auto hrefOpt = extractFirstText(respXml, "href");
            if (!hrefOpt)
                continue;

            const std::string normPath = extractPathFromHref(*hrefOpt);
            if (depth > 0 && normPath == baseNormalizedPath)
                continue;

            // Choose the 200 OK propstat if multiple exist
            std::string_view chosenProp;
            const auto propstats = extractElements(respXml, "propstat");
            for (std::string_view ps : propstats) {
                auto statusText = extractFirstText(ps, "status");
                if (!statusText || statusText->find(" 200 ") != std::string::npos) {
                    auto props = extractElements(ps, "prop");
                    if (!props.empty()) {
                        chosenProp = props.front();
                        break;
                    }
                }
            }
            if (chosenProp.empty()) {
                auto props = extractElements(respXml, "prop");
                if (!props.empty())
                    chosenProp = props.front();
            }

            const Uri entryUri = target.withoutCredentials().withPath(normPath);
            Entry e;
            e.uri = entryUri.toString(false);
            e.name = entryUri.filename();
            if (e.name.empty())
                e.name = "/";
            e.hidden = !e.name.empty() && e.name.front() == '.';

            bool isCollection = false;
            auto resTypes = extractElements(chosenProp, "resourcetype");
            if (!resTypes.empty() && hasElement(resTypes.front(), "collection"))
                isCollection = true;
            if (!isCollection && !hrefOpt->empty() && hrefOpt->back() == '/')
                isCollection = true;

            e.type = isCollection ? EntryType::Directory : EntryType::File;

            if (!isCollection) {
                if (auto lenStr = extractFirstText(chosenProp, "getcontentlength"); lenStr) {
                    std::uint64_t sz = 0;
                    auto [ptr, ec] = std::from_chars(lenStr->data(), lenStr->data() + lenStr->size(), sz);
                    if (ec == std::errc() && ptr == lenStr->data() + lenStr->size())
                        e.size = sz;
                }
            }
            if (auto mtimeStr = extractFirstText(chosenProp, "getlastmodified"); mtimeStr)
                e.modifiedTimeUnix = parseHttpDate(*mtimeStr);
            if (auto mime = extractFirstText(chosenProp, "getcontenttype"); mime)
                e.mimeType = *mime;

            entries.push_back(std::move(e));
        }

        if (depth > 0) {
            std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
                if (a.isDirectory() != b.isDirectory())
                    return a.isDirectory() > b.isDirectory();
                return toLowerCopy(a.name) < toLowerCopy(b.name);
            });
        }

        return entries;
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

    Result<std::unique_ptr<InputStream>> WebDavBackend::openRead(
        const Uri& target,
        const std::optional<Credentials>& creds
    ) {
        detail::CurlEasy curl;
        if (!curl)
            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");

        char errBuf[CURL_ERROR_SIZE] {};
        std::vector<std::uint8_t> body;
        RangeHeaderCapture rangeCap;
        const std::string url = toHttpUrl(target, false);
        const std::string initialRange = "0-" + std::to_string(WebDavRangeInputStream::kChunkBytes - 1);

        detail::applyCommonCurlOptions(curl.get(), errBuf, creds, true);
        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_HTTPGET, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_RANGE, initialRange.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, headerRangeCallback);
        curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &rangeCap);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeToVectorCallback);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &body);

        const CURLcode rc = curl_easy_perform(curl.get());
        long httpCode = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);
        const bool hadCreds = creds.has_value() && !creds->empty();

        if (rc == CURLE_OK && httpCode == 416) {
            // Empty 0-byte file on a strict Range server
            return std::unique_ptr<InputStream>(new MemoryInputStream(std::vector<std::uint8_t> {}));
        }

        if (rc != CURLE_OK || (httpCode < 200 || httpCode >= 300)) {
            return detail::mapCurlError(rc, httpCode, errBuf, true, false, false, hadCreds);
        }

        if (httpCode == 206 && rangeCap.totalSize.has_value()) {
            return std::unique_ptr<InputStream>(
                new WebDavRangeInputStream(url, creds, *rangeCap.totalSize, std::move(body))
            );
        }

        return std::unique_ptr<InputStream>(new MemoryInputStream(std::move(body)));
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
