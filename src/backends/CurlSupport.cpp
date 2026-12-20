#include "backends/CurlSupport.hpp"

#if KITFS_HAS_CURL

#include <mutex>

namespace kitfs::detail {

    namespace {
        struct CurlGlobalGuard {
            CurlGlobalGuard() { curl_global_init(CURL_GLOBAL_DEFAULT); }
            ~CurlGlobalGuard() { curl_global_cleanup(); }
        };
    } // namespace

    void ensureCurlInitialized() {
        static CurlGlobalGuard guard;
        (void)guard;
    }

    CurlEasy::CurlEasy() {
        ensureCurlInitialized();
        handle = curl_easy_init();
    }

    CurlEasy::~CurlEasy() {
        if (handle)
            curl_easy_cleanup(handle);
    }

    CurlEasy::CurlEasy(CurlEasy&& other) noexcept : handle(other.handle) {
        other.handle = nullptr;
    }

    CurlEasy& CurlEasy::operator=(CurlEasy&& other) noexcept {
        if (this != &other) {
            if (handle)
                curl_easy_cleanup(handle);
            handle = other.handle;
            other.handle = nullptr;
        }
        return *this;
    }

    void CurlEasy::reset() {
        if (handle)
            curl_easy_reset(handle);
    }

    CurlSlist::~CurlSlist() {
        if (list)
            curl_slist_free_all(list);
    }

    void CurlSlist::append(const char* value) {
        list = curl_slist_append(list, value);
    }

    void CurlSlist::append(const std::string& value) {
        list = curl_slist_append(list, value.c_str());
    }

    void applyCommonCurlOptions(
        CURL* handle,
        char* errorBuffer,
        const std::optional<Credentials>& creds,
        bool isHttp,
        bool isSmb
    ) {
        curl_easy_setopt(handle, CURLOPT_ERRORBUFFER, errorBuffer);
        curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(handle, CURLOPT_TIMEOUT, 60L);
        curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(handle, CURLOPT_MAXREDIRS, 5L);

        if (creds.has_value() && !creds->anonymous && !creds->username.empty()) {
            if (isSmb && !creds->domain.empty()) {
                std::string userWithDomain = creds->domain + "\\" + creds->username;
                curl_easy_setopt(handle, CURLOPT_USERNAME, userWithDomain.c_str());
            } else {
                curl_easy_setopt(handle, CURLOPT_USERNAME, creds->username.c_str());
            }
            curl_easy_setopt(handle, CURLOPT_PASSWORD, creds->password.c_str());
            if (isHttp) {
                curl_easy_setopt(handle, CURLOPT_HTTPAUTH, CURLAUTH_BASIC | CURLAUTH_DIGEST);
            }
        } else {
            curl_easy_setopt(handle, CURLOPT_USERNAME, nullptr);
            curl_easy_setopt(handle, CURLOPT_PASSWORD, nullptr);
        }
    }

    Error mapCurlError(
        CURLcode code,
        long responseCode,
        std::string_view errBuf,
        bool isHttp,
        bool isFtp,
        bool isSmb,
        bool hadCredentials
    ) {
        auto makeMsg = [&](const char* fallback) {
            std::string msg = !errBuf.empty() ? std::string(errBuf) : std::string(fallback);
            if (code != CURLE_OK && errBuf.empty())
                msg += std::string(" (") + curl_easy_strerror(code) + ")";
            if (responseCode > 0)
                msg += " [status " + std::to_string(responseCode) + "]";
            return msg;
        };

        if (isHttp) {
            if (responseCode == 401 || responseCode == 407)
                return Error::make(ErrorCode::AuthRequired, makeMsg("HTTP authentication required"), static_cast<int>(responseCode));
            if (responseCode == 403) {
                if (!hadCredentials)
                    return Error::make(ErrorCode::AuthRequired, makeMsg("HTTP access denied without credentials"), static_cast<int>(responseCode));
                return Error::make(ErrorCode::PermissionDenied, makeMsg("HTTP access forbidden"), static_cast<int>(responseCode));
            }
            if (responseCode == 404 || responseCode == 410)
                return Error::make(ErrorCode::NotFound, makeMsg("WebDAV resource not found"), static_cast<int>(responseCode));
            if (responseCode == 405 || responseCode == 412)
                return Error::make(ErrorCode::AlreadyExists, makeMsg("WebDAV conflict or resource exists"), static_cast<int>(responseCode));
            if (responseCode == 409)
                return Error::make(ErrorCode::NotFound, makeMsg("WebDAV parent collection missing or conflict"), static_cast<int>(responseCode));
            if (responseCode >= 500)
                return Error::make(ErrorCode::IoError, makeMsg("WebDAV server error"), static_cast<int>(responseCode));
        }

        if (isFtp) {
            if (responseCode == 530 || responseCode == 331 || responseCode == 332 ||
                code == CURLE_LOGIN_DENIED) {
                return Error::make(ErrorCode::AuthRequired, makeMsg("FTP login required or rejected"), static_cast<int>(responseCode));
            }
            if (responseCode == 421 || responseCode == 425 || responseCode == 426) {
                return Error::make(ErrorCode::Disconnected, makeMsg("FTP connection dropped by server"), static_cast<int>(responseCode));
            }
            if (responseCode == 550 || code == CURLE_REMOTE_FILE_NOT_FOUND) {
                return Error::make(ErrorCode::NotFound, makeMsg("FTP resource not found"), static_cast<int>(responseCode));
            }
            if (code == CURLE_REMOTE_ACCESS_DENIED) {
                if (!hadCredentials)
                    return Error::make(ErrorCode::AuthRequired, makeMsg("FTP access denied"), static_cast<int>(responseCode));
                return Error::make(ErrorCode::PermissionDenied, makeMsg("FTP access denied"), static_cast<int>(responseCode));
            }
        }

        if (isSmb) {
            if (code == CURLE_LOGIN_DENIED || code == CURLE_REMOTE_ACCESS_DENIED) {
                return Error::make(ErrorCode::AuthRequired, makeMsg("SMB authentication required or denied"), static_cast<int>(code));
            }
            if (code == CURLE_REMOTE_FILE_NOT_FOUND) {
                return Error::make(ErrorCode::NotFound, makeMsg("SMB resource not found"), static_cast<int>(code));
            }
        }

        switch (code) {
            case CURLE_OK:
                return Error::ok();
            case CURLE_LOGIN_DENIED:
                return Error::make(ErrorCode::AuthRequired, makeMsg("Authentication failed"), static_cast<int>(code));
            case CURLE_REMOTE_ACCESS_DENIED:
                return Error::make(
                    hadCredentials ? ErrorCode::PermissionDenied : ErrorCode::AuthRequired,
                    makeMsg("Remote access denied"),
                    static_cast<int>(code)
                );
            case CURLE_REMOTE_FILE_NOT_FOUND:
                return Error::make(ErrorCode::NotFound, makeMsg("Remote resource not found"), static_cast<int>(code));
            case CURLE_REMOTE_FILE_EXISTS:
                return Error::make(ErrorCode::AlreadyExists, makeMsg("Remote file already exists"), static_cast<int>(code));
            case CURLE_OPERATION_TIMEDOUT:
                return Error::make(ErrorCode::Timeout, makeMsg("Network operation timed out"), static_cast<int>(code));
            case CURLE_COULDNT_CONNECT:
            case CURLE_COULDNT_RESOLVE_HOST:
            case CURLE_COULDNT_RESOLVE_PROXY:
                return Error::make(ErrorCode::ConnectionFailed, makeMsg("Could not connect to server"), static_cast<int>(code));
            case CURLE_RECV_ERROR:
            case CURLE_SEND_ERROR:
            case CURLE_GOT_NOTHING:
            case CURLE_PARTIAL_FILE:
            case CURLE_FTP_WEIRD_SERVER_REPLY:
            case CURLE_FTP_ACCEPT_FAILED:
            case CURLE_FTP_COULDNT_USE_REST:
                return Error::make(ErrorCode::Disconnected, makeMsg("Connection interrupted"), static_cast<int>(code));
            default:
                return Error::make(ErrorCode::IoError, makeMsg("Network I/O error"), static_cast<int>(code));
        }
    }

} // namespace kitfs::detail

#endif // KITFS_HAS_CURL
