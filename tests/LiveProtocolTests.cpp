#include "TestHarness.hpp"

#include "kitfs/kitfs.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

using namespace kitfs;

namespace {

    // Base64 encoder for verifying HTTP Basic auth header in the mini WebDAV server
    std::string base64Encode(std::string_view in) {
        static constexpr char kTable[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        int val = 0;
        int valb = -6;
        for (unsigned char c : in) {
            val = (val << 8) + c;
            valb += 8;
            while (valb >= 0) {
                out.push_back(kTable[(val >> valb) & 0x3F]);
                valb -= 6;
            }
        }
        if (valb > -6)
            out.push_back(kTable[((val << 8) >> (valb + 8)) & 0x3F]);
        while (out.size() % 4)
            out.push_back('=');
        return out;
    }

    int createLoopbackListener(std::uint16_t& outPort) {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            return -1;
        int opt = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            const int saved = errno;
            ::close(fd);
            errno = saved;
            return -1;
        }
        if (::listen(fd, 16) < 0) {
            const int saved = errno;
            ::close(fd);
            errno = saved;
            return -1;
        }
        socklen_t len = sizeof(addr);
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
        outPort = ntohs(addr.sin_port);
        return fd;
    }

    // Minimal real HTTP/WebDAV server over loopback TCP
    class MiniWebDavServer {
    public:
        std::atomic<int> dropNextRequests { 0 };
        std::string expectedAuth { "Basic " + base64Encode("davuser:davpass") };

        bool start() {
            listenFd = createLoopbackListener(listenPort);
            if (listenFd < 0)
                return false;
            dirs.insert("/");
            dirs.insert("/roms");
            files["/roms/space game.bin"] = "WEBDAV_ROM_PAYLOAD";
            running = true;
            serverThread = std::thread([this]() { serveLoop(); });
            return true;
        }

        void stop() {
            running = false;
            if (listenFd >= 0) {
                ::shutdown(listenFd, SHUT_RDWR);
                ::close(listenFd);
                listenFd = -1;
            }
            const int cfd = activeClientFd.exchange(-1);
            if (cfd >= 0)
                ::shutdown(cfd, SHUT_RDWR);
            if (serverThread.joinable())
                serverThread.join();
        }

        ~MiniWebDavServer() { stop(); }

        std::uint16_t port() const noexcept { return listenPort; }

    private:
        void serveLoop() {
            while (running) {
                sockaddr_in cli {};
                socklen_t len = sizeof(cli);
                const int client = ::accept(listenFd, reinterpret_cast<sockaddr*>(&cli), &len);
                if (client < 0)
                    break;
                activeClientFd.store(client);
                handleClient(client);
                activeClientFd.store(-1);
                ::close(client);
            }
        }

        void handleClient(int fd) {
            std::string raw;
            char buf[4096];
            std::size_t headerEnd = std::string::npos;
            std::size_t contentLen = 0;

            while (headerEnd == std::string::npos) {
                const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                if (n <= 0)
                    return;
                raw.append(buf, static_cast<std::size_t>(n));
                headerEnd = raw.find("\r\n\r\n");
            }

            if (dropNextRequests.load() > 0) {
                --dropNextRequests;
                return; // Abrupt close simulates connection drop
            }

            const std::string headerPart = raw.substr(0, headerEnd);
            std::string body = raw.substr(headerEnd + 4);

            std::istringstream hs(headerPart);
            std::string method, rawTarget, httpVer;
            hs >> method >> rawTarget >> httpVer;

            std::string authHeader;
            std::string depthHeader = "0";
            std::string destHeader;
            std::string line;
            std::getline(hs, line);
            while (std::getline(hs, line)) {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                const auto colon = line.find(':');
                if (colon == std::string::npos)
                    continue;
                std::string k = line.substr(0, colon);
                std::string v = line.substr(colon + 1);
                while (!v.empty() && v.front() == ' ')
                    v.erase(v.begin());
                for (char& c : k)
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (k == "content-length")
                    contentLen = static_cast<std::size_t>(std::stoul(v));
                else if (k == "authorization")
                    authHeader = v;
                else if (k == "depth")
                    depthHeader = v;
                else if (k == "destination")
                    destHeader = v;
            }

            while (body.size() < contentLen) {
                const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                if (n <= 0)
                    break;
                body.append(buf, static_cast<std::size_t>(n));
            }

            auto sendResp = [&](const std::string& status, const std::string& extraHeaders,
                                const std::string& respBody) {
                std::ostringstream oss;
                oss << "HTTP/1.1 " << status << "\r\n"
                    << "Content-Length: " << respBody.size() << "\r\n"
                    << "Connection: close\r\n"
                    << extraHeaders << "\r\n"
                    << respBody;
                const std::string data = oss.str();
                ::send(fd, data.data(), data.size(), 0);
            };

            if (authHeader != expectedAuth) {
                sendResp("401 Unauthorized", "WWW-Authenticate: Basic realm=\"KitFS\"\r\n", "");
                return;
            }

            const std::string path = Uri::normalizePath(Uri::percentDecode(rawTarget));
            std::lock_guard<std::mutex> lock(mutex);

            if (method == "PROPFIND") {
                const bool isDir = dirs.count(path) > 0;
                const bool isFile = files.count(path) > 0;
                if (!isDir && !isFile) {
                    sendResp("404 Not Found", "", "");
                    return;
                }
                std::ostringstream xml;
                xml << "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                    << "<d:multistatus xmlns:d=\"DAV:\">";

                auto emitEntry = [&](const std::string& p, bool dir, std::size_t sz) {
                    std::string href = Uri::percentEncodePath(p);
                    if (dir && href.back() != '/')
                        href.push_back('/');
                    xml << "<d:response><d:href>" << href << "</d:href>"
                        << "<d:propstat><d:prop>"
                        << "<d:resourcetype>" << (dir ? "<d:collection/>" : "") << "</d:resourcetype>";
                    if (!dir)
                        xml << "<d:getcontentlength>" << sz << "</d:getcontentlength>";
                    xml << "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>";
                };

                emitEntry(path, isDir, isFile ? files[path].size() : 0);

                if (isDir && depthHeader == "1") {
                    auto isDirectChild = [&](const std::string& p) {
                        if (p == path)
                            return false;
                        if (path == "/")
                            return p.size() > 1 && p.find('/', 1) == std::string::npos;
                        if (!p.starts_with(path + "/"))
                            return false;
                        return p.find('/', path.size() + 1) == std::string::npos;
                    };
                    for (const auto& d : dirs) {
                        if (isDirectChild(d))
                            emitEntry(d, true, 0);
                    }
                    for (const auto& [fp, fbody] : files) {
                        if (isDirectChild(fp))
                            emitEntry(fp, false, fbody.size());
                    }
                }
                xml << "</d:multistatus>";
                sendResp("207 Multi-Status", "Content-Type: application/xml; charset=utf-8\r\n", xml.str());
                return;
            }

            if (method == "GET") {
                auto it = files.find(path);
                if (it == files.end()) {
                    sendResp("404 Not Found", "", "");
                    return;
                }
                sendResp("200 OK", "Content-Type: application/octet-stream\r\n", it->second);
                return;
            }

            if (method == "PUT") {
                files[path] = body;
                sendResp("201 Created", "", "");
                return;
            }

            if (method == "MKCOL") {
                if (dirs.count(path) || files.count(path)) {
                    sendResp("405 Method Not Allowed", "", "");
                    return;
                }
                dirs.insert(path);
                sendResp("201 Created", "", "");
                return;
            }

            if (method == "DELETE") {
                if (files.erase(path) || dirs.erase(path)) {
                    sendResp("204 No Content", "", "");
                } else {
                    sendResp("404 Not Found", "", "");
                }
                return;
            }

            if (method == "MOVE") {
                auto destUri = Uri::parse(destHeader);
                if (!destUri) {
                    sendResp("400 Bad Request", "", "");
                    return;
                }
                const std::string destPath = destUri->path();
                if (auto it = files.find(path); it != files.end()) {
                    files[destPath] = std::move(it->second);
                    files.erase(it);
                    sendResp("201 Created", "", "");
                    return;
                }
                sendResp("404 Not Found", "", "");
                return;
            }

            sendResp("501 Not Implemented", "", "");
        }

        int listenFd { -1 };
        std::atomic<int> activeClientFd { -1 };
        std::uint16_t listenPort { 0 };
        std::atomic<bool> running { false };
        std::thread serverThread;
        std::mutex mutex;
        std::unordered_set<std::string> dirs;
        std::map<std::string, std::string> files;
    };

    // Minimal real FTP server over loopback TCP (supports USER/PASS, PASV/EPSV, MLSD, RETR, STOR, MKD, DELE, RMD)
    class MiniFtpServer {
    public:
        std::atomic<int> dropNextCommands { 0 };

        bool start() {
            listenFd = createLoopbackListener(listenPort);
            if (listenFd < 0)
                return false;
            dirs.insert("/");
            dirs.insert("/games");
            files["/games/contra.nes"] = "KONAMI_CODE_BYTES";
            running = true;
            serverThread = std::thread([this]() { serveLoop(); });
            return true;
        }

        void stop() {
            running = false;
            if (listenFd >= 0) {
                ::shutdown(listenFd, SHUT_RDWR);
                ::close(listenFd);
                listenFd = -1;
            }
            const int cfd = activeClientFd.exchange(-1);
            if (cfd >= 0)
                ::shutdown(cfd, SHUT_RDWR);
            if (serverThread.joinable())
                serverThread.join();
        }

        ~MiniFtpServer() { stop(); }
        std::uint16_t port() const noexcept { return listenPort; }

    private:
        void serveLoop() {
            while (running) {
                sockaddr_in cli {};
                socklen_t len = sizeof(cli);
                const int client = ::accept(listenFd, reinterpret_cast<sockaddr*>(&cli), &len);
                if (client < 0)
                    break;
                activeClientFd.store(client);
                handleClient(client);
                activeClientFd.store(-1);
                ::close(client);
            }
        }

        static void sendLine(int fd, const std::string& line) {
            std::string s = line + "\r\n";
            ::send(fd, s.data(), s.size(), 0);
        }

        static bool readLine(int fd, std::string& out) {
            out.clear();
            char ch = 0;
            while (true) {
                const ssize_t n = ::recv(fd, &ch, 1, 0);
                if (n <= 0)
                    return !out.empty();
                if (ch == '\n')
                    break;
                if (ch != '\r')
                    out.push_back(ch);
            }
            return true;
        }

        void handleClient(int ctrlFd) {
            sendLine(ctrlFd, "220 KitFS Test FTP Server ready");
            std::string user;
            bool authed = false;
            std::string cwd = "/";
            int dataListenFd = -1;
            std::string rnfrPath;

            auto closeDataListen = [&]() {
                if (dataListenFd >= 0) {
                    ::close(dataListenFd);
                    dataListenFd = -1;
                }
            };

            auto resolvePath = [&](const std::string& arg) {
                if (arg.empty())
                    return cwd;
                if (arg.front() == '/')
                    return Uri::normalizePath(arg);
                return Uri::normalizePath(cwd + "/" + arg);
            };

            std::string line;
            while (readLine(ctrlFd, line)) {
                const auto sp = line.find(' ');
                std::string cmd = (sp == std::string::npos) ? line : line.substr(0, sp);
                std::string arg = (sp == std::string::npos) ? "" : line.substr(sp + 1);
                for (char& c : cmd)
                    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

                if (cmd == "USER") {
                    user = arg;
                    sendLine(ctrlFd, "331 Password required");
                    continue;
                }
                if (cmd == "PASS") {
                    if (user == "ftpuser" && arg == "ftppass") {
                        authed = true;
                        sendLine(ctrlFd, "230 User logged in");
                    } else {
                        authed = false;
                        sendLine(ctrlFd, "530 Login incorrect");
                    }
                    continue;
                }
                if (cmd == "QUIT") {
                    sendLine(ctrlFd, "221 Goodbye");
                    break;
                }
                if (!authed) {
                    sendLine(ctrlFd, "530 Not logged in");
                    continue;
                }

                if (cmd == "PWD") {
                    sendLine(ctrlFd, "257 \"" + cwd + "\" is current directory");
                    continue;
                }
                if (cmd == "SYST") {
                    sendLine(ctrlFd, "215 UNIX Type: L8");
                    continue;
                }
                if (cmd == "TYPE") {
                    sendLine(ctrlFd, "200 Type set");
                    continue;
                }
                if (cmd == "FEAT") {
                    sendLine(ctrlFd, "211-Features:");
                    sendLine(ctrlFd, " MLSD");
                    sendLine(ctrlFd, "211 End");
                    continue;
                }
                if (cmd == "CWD") {
                    const std::string target = resolvePath(arg);
                    std::lock_guard<std::mutex> lock(mutex);
                    if (dirs.count(target)) {
                        cwd = target;
                        sendLine(ctrlFd, "250 CWD successful");
                    } else {
                        sendLine(ctrlFd, "550 Directory not found");
                    }
                    continue;
                }
                if (cmd == "EPSV" || cmd == "PASV") {
                    closeDataListen();
                    std::uint16_t dport = 0;
                    dataListenFd = createLoopbackListener(dport);
                    if (dataListenFd < 0) {
                        sendLine(ctrlFd, "425 Cannot open data connection");
                        continue;
                    }
                    if (cmd == "EPSV") {
                        sendLine(ctrlFd, "229 Entering Extended Passive Mode (|||" + std::to_string(dport) + "|)");
                    } else {
                        sendLine(
                            ctrlFd,
                            "227 Entering Passive Mode (127,0,0,1," +
                                std::to_string(dport / 256) + "," + std::to_string(dport % 256) + ")"
                        );
                    }
                    continue;
                }
                if (cmd == "MLSD" || cmd == "LIST") {
                    if (dropNextCommands.load() > 0) {
                        --dropNextCommands;
                        sendLine(ctrlFd, "421 Service not available, closing control connection");
                        break;
                    }
                    const std::string target = resolvePath(arg);
                    std::string payload;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        if (!dirs.count(target)) {
                            sendLine(ctrlFd, "550 Not found");
                            closeDataListen();
                            continue;
                        }
                        auto isDirect = [&](const std::string& p) {
                            if (p == target)
                                return false;
                            if (target == "/")
                                return p.size() > 1 && p.find('/', 1) == std::string::npos;
                            if (!p.starts_with(target + "/"))
                                return false;
                            return p.find('/', target.size() + 1) == std::string::npos;
                        };
                        for (const auto& d : dirs) {
                            if (isDirect(d)) {
                                std::string nm = d.substr(d.rfind('/') + 1);
                                payload += "type=dir; " + nm + "\r\n";
                            }
                        }
                        for (const auto& [fp, fbody] : files) {
                            if (isDirect(fp)) {
                                std::string nm = fp.substr(fp.rfind('/') + 1);
                                payload += "type=file;size=" + std::to_string(fbody.size()) + "; " + nm + "\r\n";
                            }
                        }
                    }
                    sendLine(ctrlFd, "150 Opening data connection");
                    const int dfd = ::accept(dataListenFd, nullptr, nullptr);
                    closeDataListen();
                    if (dfd >= 0) {
                        ::send(dfd, payload.data(), payload.size(), 0);
                        ::close(dfd);
                    }
                    sendLine(ctrlFd, "226 Transfer complete");
                    continue;
                }
                if (cmd == "RETR") {
                    const std::string target = resolvePath(arg);
                    std::string payload;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        auto it = files.find(target);
                        if (it == files.end()) {
                            sendLine(ctrlFd, "550 File not found");
                            closeDataListen();
                            continue;
                        }
                        payload = it->second;
                    }
                    sendLine(ctrlFd, "150 Opening data connection");
                    const int dfd = ::accept(dataListenFd, nullptr, nullptr);
                    closeDataListen();
                    if (dfd >= 0) {
                        ::send(dfd, payload.data(), payload.size(), 0);
                        ::close(dfd);
                    }
                    sendLine(ctrlFd, "226 Transfer complete");
                    continue;
                }
                if (cmd == "STOR") {
                    const std::string target = resolvePath(arg);
                    sendLine(ctrlFd, "150 Ready to receive");
                    const int dfd = ::accept(dataListenFd, nullptr, nullptr);
                    closeDataListen();
                    std::string received;
                    if (dfd >= 0) {
                        char dbuf[4096];
                        ssize_t n = 0;
                        while ((n = ::recv(dfd, dbuf, sizeof(dbuf), 0)) > 0)
                            received.append(dbuf, static_cast<std::size_t>(n));
                        ::close(dfd);
                    }
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        files[target] = std::move(received);
                    }
                    sendLine(ctrlFd, "226 Transfer complete");
                    continue;
                }
                if (cmd == "SIZE") {
                    const std::string target = resolvePath(arg);
                    std::lock_guard<std::mutex> lock(mutex);
                    if (auto it = files.find(target); it != files.end())
                        sendLine(ctrlFd, "213 " + std::to_string(it->second.size()));
                    else
                        sendLine(ctrlFd, "550 Not found");
                    continue;
                }
                if (cmd == "MKD") {
                    const std::string target = resolvePath(arg);
                    std::lock_guard<std::mutex> lock(mutex);
                    dirs.insert(target);
                    sendLine(ctrlFd, "257 Directory created");
                    continue;
                }
                if (cmd == "DELE") {
                    const std::string target = resolvePath(arg);
                    std::lock_guard<std::mutex> lock(mutex);
                    if (files.erase(target))
                        sendLine(ctrlFd, "250 Deleted");
                    else
                        sendLine(ctrlFd, "550 Not found");
                    continue;
                }
                if (cmd == "RMD") {
                    const std::string target = resolvePath(arg);
                    std::lock_guard<std::mutex> lock(mutex);
                    if (dirs.erase(target))
                        sendLine(ctrlFd, "250 Removed");
                    else
                        sendLine(ctrlFd, "550 Not found");
                    continue;
                }
                if (cmd == "RNFR") {
                    rnfrPath = resolvePath(arg);
                    sendLine(ctrlFd, "350 Ready for RNTO");
                    continue;
                }
                if (cmd == "RNTO") {
                    const std::string dst = resolvePath(arg);
                    std::lock_guard<std::mutex> lock(mutex);
                    if (auto it = files.find(rnfrPath); it != files.end()) {
                        files[dst] = std::move(it->second);
                        files.erase(it);
                        sendLine(ctrlFd, "250 Renamed");
                    } else {
                        sendLine(ctrlFd, "550 Not found");
                    }
                    continue;
                }
                sendLine(ctrlFd, "502 Command not implemented");
            }
            closeDataListen();
        }

        int listenFd { -1 };
        std::atomic<int> activeClientFd { -1 };
        std::uint16_t listenPort { 0 };
        std::atomic<bool> running { false };
        std::thread serverThread;
        std::mutex mutex;
        std::unordered_set<std::string> dirs;
        std::map<std::string, std::string> files;
    };

    bool canConnectLoopback(std::uint16_t port) {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            return false;
        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        const int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        const int saved = errno;
        ::close(fd);
        if (rc == 0)
            return true;
        errno = saved;
        return false;
    }

} // namespace

KITFS_TEST(RealWebDavAndFtpLoopbackWithReconnectAndCrossProtocolCopy) {
    MiniWebDavServer dav;
    if (!dav.start()) {
        if (errno == EPERM || errno == EACCES) {
            std::cout << "  [SKIP] Loopback socket bind blocked by sandbox environment\n";
            return;
        }
        CHECK_MSG(false, "Failed to bind loopback WebDAV test server");
    }
    if (!canConnectLoopback(dav.port())) {
        if (errno == EPERM || errno == EACCES) {
            dav.stop();
            std::cout << "  [SKIP] Loopback socket connect blocked by sandbox environment\n";
            return;
        }
    }

    MiniFtpServer ftp;
    CHECK(ftp.start());

    FileSystem fs;
    int davPrompts = 0;
    int ftpPrompts = 0;
    fs.setCredentialProvider([&](const AuthChallenge& ch) -> std::optional<Credentials> {
        if (ch.scheme == "webdav") {
            ++davPrompts;
            return Credentials { "davuser", "davpass", "", false };
        }
        if (ch.scheme == "ftp") {
            ++ftpPrompts;
            return Credentials { "ftpuser", "ftppass", "", false };
        }
        return std::nullopt;
    });

    const std::string davBase = "webdav://127.0.0.1:" + std::to_string(dav.port());
    const std::string ftpBase = "ftp://127.0.0.1:" + std::to_string(ftp.port());

    // 1. WebDAV auto-auth on 401 -> PROPFIND -> read file with spaces in name
    auto davRoms = fs.resolve(davBase + "/roms").value();
    auto davList = davRoms.list();
    CHECK_MSG(davList.ok(), "davList failed: " + davList.error().message);
    CHECK_EQ(davPrompts, 1);
    CHECK_EQ(davList->size(), static_cast<std::size_t>(1));
    CHECK_EQ((*davList)[0].name, std::string("space game.bin"));

    // 2. Simulate abrupt WebDAV TCP drop -> silent reconnect without re-prompting!
    dav.dropNextRequests = 1;
    auto davFile = davRoms.child("space game.bin");
    auto davRead = davFile.readText();
    CHECK_MSG(davRead.ok(), "davRead failed: " + davRead.error().message);
    CHECK_EQ(davRead.value(), std::string("WEBDAV_ROM_PAYLOAD"));
    CHECK_EQ(davPrompts, 1);

    // 3. FTP auto-auth on 530 -> MLSD -> read file
    auto ftpGames = fs.resolve(ftpBase + "/games").value();
    auto ftpList = ftpGames.list();
    CHECK_MSG(ftpList.ok(), "ftpList failed: " + ftpList.error().message);
    CHECK_EQ(ftpPrompts, 1);
    CHECK_EQ(ftpList->size(), static_cast<std::size_t>(1));
    CHECK_EQ((*ftpList)[0].name, std::string("contra.nes"));

    // 4. Simulate FTP 421 drop -> silent reconnect without re-prompting!
    ftp.dropNextCommands = 1;
    auto ftpListAfterDrop = ftpGames.list();
    CHECK_MSG(ftpListAfterDrop.ok(), "ftpListAfterDrop failed: " + ftpListAfterDrop.error().message);
    CHECK_EQ(ftpPrompts, 1);

    // 5. Cross-protocol Copy: Real FTP -> Real WebDAV AND Real WebDAV -> Real FTP!
    auto ftpContra = ftpGames.child("contra.nes");
    auto copiedToDav = ftpContra.copyToDirectory(davRoms);
    CHECK_MSG(copiedToDav.ok(), "copiedToDav failed: " + copiedToDav.error().message);
    CHECK_EQ(copiedToDav->readText().value(), std::string("KONAMI_CODE_BYTES"));

    auto copiedToFtp = davFile.copyToDirectory(ftpGames);
    CHECK_MSG(copiedToFtp.ok(), "copiedToFtp failed: " + copiedToFtp.error().message);
    CHECK_EQ(copiedToFtp->readText().value(), std::string("WEBDAV_ROM_PAYLOAD"));

    // 6. Real MKDIR & DELETE on both WebDAV and FTP
    auto davNewDir = davRoms.child("saves");
    auto mkDav = davNewDir.mkdir();
    CHECK_MSG(mkDav.ok(), "davNewDir.mkdir failed: " + mkDav.error().message);
    CHECK(davNewDir.isDirectory().value());
    auto rmDav = davNewDir.remove();
    CHECK_MSG(rmDav.ok(), "davNewDir.remove failed: " + rmDav.error().message);

    auto ftpNewDir = ftpGames.child("saves");
    auto mkFtp = ftpNewDir.mkdir();
    CHECK_MSG(mkFtp.ok(), "ftpNewDir.mkdir failed: " + mkFtp.error().message);
    CHECK(ftpNewDir.isDirectory().value());
    auto rmFtp = ftpNewDir.remove();
    CHECK_MSG(rmFtp.ok(), "ftpNewDir.remove failed: " + rmFtp.error().message);

    fs.disconnectAll();
    ftp.stop();
    dav.stop();
}

int main() {
    return kitfs::test::runAll();
}
