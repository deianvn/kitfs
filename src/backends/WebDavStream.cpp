#include "WebDavBackend.hpp"
#include "CurlSupport.hpp"
#include "StringUtil.hpp"

#include <charconv>
#include <cstring>

namespace kitfs {

    namespace {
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
            const std::string lower = detail::toLowerCopy(line);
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
        // with a 2 MB sliding chunk buffer, persistent libcurl keep-alive handle, and transient retry.
        class WebDavRangeInputStream final : public InputStream {
        public:
            static constexpr std::size_t kChunkBytes = 2 * 1024 * 1024;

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

                const std::uint64_t chunkLen = std::min<std::uint64_t>(
                    std::min<std::size_t>(maxLen, 4 * 1024 * 1024),
                    totalSize - startOffset
                );
                const std::uint64_t endOffset = startOffset + chunkLen - 1;
                const std::string rangeStr = std::to_string(startOffset) + "-" + std::to_string(endOffset);

                const bool hadCreds = credentials.has_value() && !credentials->empty();
                char errBuf[CURL_ERROR_SIZE] {};
                std::vector<std::uint8_t> fetched;
                CURLcode rc = CURLE_OK;
                long httpCode = 0;

                for (int attempt = 0; attempt < 2; ++attempt) {
                    if (attempt > 0 || !curl) {
                        curl = detail::CurlEasy {};
                        if (!curl)
                            return Error::make(ErrorCode::IoError, "Failed to initialize libcurl handle");
                    } else {
                        curl_easy_reset(curl.get());
                    }

                    errBuf[0] = '\0';
                    fetched.clear();
                    fetched.reserve(static_cast<std::size_t>(chunkLen));

                    detail::applyCommonCurlOptions(curl.get(), errBuf, credentials, true);
                    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
                    curl_easy_setopt(curl.get(), CURLOPT_HTTPGET, 1L);
                    curl_easy_setopt(curl.get(), CURLOPT_RANGE, rangeStr.c_str());
                    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeToVectorCallback);
                    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &fetched);

                    rc = curl_easy_perform(curl.get());
                    httpCode = 0;
                    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);

                    if (rc == CURLE_OK && (httpCode == 206 || httpCode == 200)) {
                        break;
                    }
                    const bool transient =
                        rc == CURLE_RECV_ERROR || rc == CURLE_GOT_NOTHING ||
                        rc == CURLE_SEND_ERROR || rc == CURLE_OPERATION_TIMEDOUT ||
                        rc == CURLE_COULDNT_CONNECT;
                    if (!transient || attempt == 1) {
                        return detail::mapCurlError(rc, httpCode, errBuf, true, false, false, hadCreds);
                    }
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

} // namespace kitfs
