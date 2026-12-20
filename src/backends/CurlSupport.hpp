#pragma once

#if KITFS_HAS_CURL

#include "kitfs/Types.hpp"
#include "kitfs/Uri.hpp"

#include <curl/curl.h>
#include <optional>
#include <string>
#include <string_view>

namespace kitfs::detail {

    void ensureCurlInitialized();

    class CurlEasy {
    public:
        CurlEasy();
        ~CurlEasy();
        CurlEasy(const CurlEasy&) = delete;
        CurlEasy& operator=(const CurlEasy&) = delete;
        CurlEasy(CurlEasy&& other) noexcept;
        CurlEasy& operator=(CurlEasy&& other) noexcept;

        CURL* get() const noexcept { return handle; }
        explicit operator bool() const noexcept { return handle != nullptr; }
        void reset();

    private:
        CURL* handle { nullptr };
    };

    class CurlSlist {
    public:
        CurlSlist() = default;
        ~CurlSlist();
        CurlSlist(const CurlSlist&) = delete;
        CurlSlist& operator=(const CurlSlist&) = delete;

        void append(const char* value);
        void append(const std::string& value);
        curl_slist* get() const noexcept { return list; }

    private:
        curl_slist* list { nullptr };
    };

    void applyCommonCurlOptions(
        CURL* handle,
        char* errorBuffer,
        const std::optional<Credentials>& creds,
        bool isHttp,
        bool isSmb = false
    );

    Error mapCurlError(
        CURLcode code,
        long responseCode,
        std::string_view errBuf,
        bool isHttp,
        bool isFtp,
        bool isSmb,
        bool hadCredentials
    );

} // namespace kitfs::detail

#endif // KITFS_HAS_CURL
