#include "TestHarness.hpp"

#include "kitfs/kitfs.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_set>

using namespace kitfs;

namespace {

    // Full in-memory remote protocol mock supporting credentials, forced drops, password rotation,
    // and full CRUD so we can deterministically verify reconnect + cross-protocol behavior.
    class MockRemoteBackend final : public VfsBackend {
    public:
        explicit MockRemoteBackend(std::string protoName, bool bufferedWrites = true)
            : backendName(std::move(protoName)), buffered(bufferedWrites) {
            dirs.insert("/");
        }

        std::string expectedUser { "retro" };
        std::string expectedPass { "pass1" };
        bool requireAuth { true };
        int failNextOpsWithDisconnect { 0 };
        int connectCount { 0 };
        int disconnectCount { 0 };

        void seedDir(const std::string& path) {
            std::lock_guard<std::mutex> lock(mutex);
            dirs.insert(Uri::normalizePath(path));
        }

        void seedFile(const std::string& path, std::string content) {
            std::lock_guard<std::mutex> lock(mutex);
            const std::string norm = Uri::normalizePath(path);
            files[norm] = std::vector<std::uint8_t>(content.begin(), content.end());
            // Ensure parent dirs exist
            std::string cur = norm;
            while (cur != "/") {
                const auto slash = cur.rfind('/');
                cur = (slash == std::string::npos || slash == 0) ? "/" : cur.substr(0, slash);
                dirs.insert(cur);
            }
        }

        std::string name() const override { return backendName; }

        BackendCapabilities capabilities() const noexcept override {
            BackendCapabilities caps;
            caps.requiresConnection = true;
            return caps;
        }

        bool buffersWritesUntilClose() const noexcept override { return buffered; }

        Result<void> connect(const Uri& endpoint, const std::optional<Credentials>& creds) override {
            std::lock_guard<std::mutex> lock(mutex);
            ++connectCount;
            if (!checkCredsLocked(creds))
                return Error::make(ErrorCode::AuthRequired, "Mock auth failed on connect");
            connectedKeys.insert(endpoint.endpointKey());
            return Result<void>::success();
        }

        void disconnect(const std::string& endpointKey) override {
            std::lock_guard<std::mutex> lock(mutex);
            ++disconnectCount;
            connectedKeys.erase(endpointKey);
        }

        bool isConnected(const std::string& endpointKey) const override {
            std::lock_guard<std::mutex> lock(mutex);
            return connectedKeys.find(endpointKey) != connectedKeys.end();
        }

        Result<std::vector<Entry>> list(
            const Uri& directory,
            const std::optional<Credentials>& creds
        ) override {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto err = checkOpLocked(directory, creds); err)
                return err;

            const std::string dirPath = directory.path();
            if (dirs.find(dirPath) == dirs.end())
                return Error::make(ErrorCode::NotFound, "Dir not found");

            std::vector<Entry> out;
            auto isDirectChild = [&](const std::string& p) {
                if (p == dirPath)
                    return false;
                if (dirPath == "/")
                    return p.size() > 1 && p.find('/', 1) == std::string::npos;
                if (!p.starts_with(dirPath + "/"))
                    return false;
                return p.find('/', dirPath.size() + 1) == std::string::npos;
            };

            for (const auto& d : dirs) {
                if (isDirectChild(d)) {
                    Uri u = directory.withoutCredentials().withPath(d);
                    Entry e;
                    e.name = u.filename();
                    e.uri = u.toString(false);
                    e.type = EntryType::Directory;
                    out.push_back(std::move(e));
                }
            }
            for (const auto& [p, data] : files) {
                if (isDirectChild(p)) {
                    Uri u = directory.withoutCredentials().withPath(p);
                    Entry e;
                    e.name = u.filename();
                    e.uri = u.toString(false);
                    e.type = EntryType::File;
                    e.size = data.size();
                    out.push_back(std::move(e));
                }
            }
            return out;
        }

        Result<Entry> stat(const Uri& target, const std::optional<Credentials>& creds) override {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto err = checkOpLocked(target, creds); err)
                return err;
            const std::string p = target.path();
            if (dirs.find(p) != dirs.end()) {
                Entry e;
                e.name = target.filename().empty() ? "/" : target.filename();
                e.uri = target.withoutCredentials().toString(false);
                e.type = EntryType::Directory;
                return e;
            }
            if (const auto it = files.find(p); it != files.end()) {
                Entry e;
                e.name = target.filename();
                e.uri = target.withoutCredentials().toString(false);
                e.type = EntryType::File;
                e.size = it->second.size();
                return e;
            }
            return Error::make(ErrorCode::NotFound, "Not found: " + p);
        }

        Result<std::unique_ptr<InputStream>> openRead(
            const Uri& target,
            const std::optional<Credentials>& creds
        ) override {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto err = checkOpLocked(target, creds); err)
                return err;
            const auto it = files.find(target.path());
            if (it == files.end())
                return Error::make(ErrorCode::NotFound, "File not found");
            return std::unique_ptr<InputStream>(new MemoryInputStream(it->second));
        }

        Result<std::unique_ptr<OutputStream>> openWrite(
            const Uri& target,
            WriteMode mode,
            const std::optional<Credentials>& creds
        ) override {
            return std::unique_ptr<OutputStream>(new MemoryOutputStream(
                [this, target, mode, creds](std::vector<std::uint8_t>&& data) {
                    return writeAllBytes(target, mode, data, creds);
                }
            ));
        }

        Result<void> writeAllBytes(
            const Uri& target,
            WriteMode mode,
            std::span<const std::uint8_t> data,
            const std::optional<Credentials>& creds
        ) override {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto err = checkOpLocked(target, creds); err)
                return err;
            if (mode == WriteMode::CreateExclusive && files.count(target.path()))
                return Error::make(ErrorCode::AlreadyExists, "Already exists");
            files[target.path()] = std::vector<std::uint8_t>(data.begin(), data.end());
            return Result<void>::success();
        }

        Result<void> mkdir(const Uri& directory, const std::optional<Credentials>& creds) override {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto err = checkOpLocked(directory, creds); err)
                return err;
            if (dirs.count(directory.path()))
                return Error::make(ErrorCode::AlreadyExists, "Dir exists");
            dirs.insert(directory.path());
            return Result<void>::success();
        }

        Result<void> remove(const Uri& target, bool isDirectory, const std::optional<Credentials>& creds) override {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto err = checkOpLocked(target, creds); err)
                return err;
            if (isDirectory) {
                if (!dirs.erase(target.path()))
                    return Error::make(ErrorCode::NotFound, "Dir not found");
            } else {
                if (!files.erase(target.path()))
                    return Error::make(ErrorCode::NotFound, "File not found");
            }
            return Result<void>::success();
        }

        Result<void> rename(
            const Uri& source,
            const Uri& destination,
            const std::optional<Credentials>& creds
        ) override {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto err = checkOpLocked(source, creds); err)
                return err;
            if (auto it = files.find(source.path()); it != files.end()) {
                files[destination.path()] = std::move(it->second);
                files.erase(it);
                return Result<void>::success();
            }
            return Error::make(ErrorCode::NotFound, "Source not found");
        }

    private:
        bool checkCredsLocked(const std::optional<Credentials>& creds) const {
            if (!requireAuth)
                return true;
            if (!creds.has_value())
                return false;
            return creds->username == expectedUser && creds->password == expectedPass;
        }

        Error checkOpLocked(const Uri& uri, const std::optional<Credentials>& creds) {
            if (failNextOpsWithDisconnect > 0) {
                --failNextOpsWithDisconnect;
                connectedKeys.erase(uri.endpointKey());
                return Error::make(ErrorCode::Disconnected, "Simulated TCP disconnect");
            }
            if (!checkCredsLocked(creds))
                return Error::make(ErrorCode::AuthRequired, "Credentials rejected");
            if (connectedKeys.find(uri.endpointKey()) == connectedKeys.end())
                return Error::make(ErrorCode::Disconnected, "Session closed");
            return Error::ok();
        }

        std::string backendName;
        bool buffered { true };
        mutable std::mutex mutex;
        std::unordered_set<std::string> connectedKeys;
        std::unordered_set<std::string> dirs;
        std::map<std::string, std::vector<std::uint8_t>> files;
    };

} // namespace

KITFS_TEST(AutoReconnectOnMissingCredsDropAndPasswordRotation) {
    FileSystem fs;
    auto mockFtp = std::make_shared<MockRemoteBackend>("ftp");
    mockFtp->seedFile("/roms/zelda.sfc", "HYRULE_ROM_BYTES");
    fs.registerBackend("ftp", mockFtp);

    int promptCount = 0;
    std::string suppliedPass = "pass1";
    fs.setCredentialProvider([&](const AuthChallenge& challenge) -> std::optional<Credentials> {
        ++promptCount;
        CHECK_EQ(challenge.host, std::string("nas.local"));
        Credentials c;
        c.username = "retro";
        c.password = suppliedPass;
        return c;
    });

    // Host app accesses Resource WITHOUT knowing anything about FTP or calling connect()
    auto rom = fs.resolve("ftp://nas.local/roms/zelda.sfc").value();
    auto data = rom.readText();
    CHECK(data.ok());
    CHECK_EQ(data.value(), std::string("HYRULE_ROM_BYTES"));
    CHECK_EQ(promptCount, 1);
    CHECK(fs.connectionState(rom.uri()) == ConnectionState::Connected);

    // Simulate sudden TCP session drop -> MUST reconnect silently WITHOUT re-prompting!
    mockFtp->failNextOpsWithDisconnect = 1;
    const int connectsBefore = mockFtp->connectCount;
    auto dataAfterDrop = rom.readText();
    CHECK(dataAfterDrop.ok());
    CHECK_EQ(dataAfterDrop.value(), std::string("HYRULE_ROM_BYTES"));
    CHECK_EQ(promptCount, 1); // Did NOT re-prompt user!
    CHECK(mockFtp->connectCount > connectsBefore);

    // Simulate password rotation on server -> MUST detect AuthRequired, prompt, reconnect, succeed!
    mockFtp->expectedPass = "pass2";
    suppliedPass = "pass2";
    auto dataAfterRotation = rom.readText();
    CHECK(dataAfterRotation.ok());
    CHECK_EQ(dataAfterRotation.value(), std::string("HYRULE_ROM_BYTES"));
    CHECK_EQ(promptCount, 2);

    // Simulate buffered write failing with disconnect right during commit (close) -> reconnects!
    mockFtp->failNextOpsWithDisconnect = 1;
    auto save = fs.resolve("ftp://nas.local/roms/zelda.srm").value();
    CHECK(save.writeText("SAVE_SLOT_1").ok());
    CHECK_EQ(save.readText().value(), std::string("SAVE_SLOT_1"));
}

KITFS_TEST(CrossProtocolCopyAndMaterializeTransparentToHostApp) {
    FileSystem fs;
    auto mockFtp = std::make_shared<MockRemoteBackend>("ftp");
    auto mockSmb = std::make_shared<MockRemoteBackend>("smb");
    mockFtp->requireAuth = false;
    mockSmb->requireAuth = false;
    mockFtp->seedFile("/roms/sonic.md", "SEGA_GENESIS_DATA");
    mockSmb->seedDir("/games");
    fs.registerBackend("ftp", mockFtp);
    fs.registerBackend("smb", mockSmb);

    // Cross-protocol copy: FTP -> SMB via protocol-agnostic Resource API
    auto ftpRom = fs.resolve("ftp://ftpbox/roms/sonic.md").value();
    auto smbGames = fs.resolve("smb://nas/games").value();
    auto copied = ftpRom.copyToDirectory(smbGames);
    CHECK(copied.ok());
    CHECK_EQ(copied->readText().value(), std::string("SEGA_GENESIS_DATA"));

    // Materialize remote SMB resource to a real local temp file for an emulator core
    std::filesystem::path tempFilePath;
    {
        auto mat = copied->materializeToLocalFile();
        CHECK(mat.ok());
        CHECK(mat->isTemporary());
        tempFilePath = mat->path();
        CHECK(std::filesystem::exists(tempFilePath));
        std::ifstream ifs(tempFilePath, std::ios::binary);
        std::string contents((std::istreambuf_iterator<char>(ifs)), {});
        CHECK_EQ(contents, std::string("SEGA_GENESIS_DATA"));
    }
    // RAII cleanup removed temporary file automatically
    CHECK(!std::filesystem::exists(tempFilePath));
}

KITFS_TEST(CredentialVaultPersistenceEncryptionAndAutoReconnect) {
    const auto tmpDir = std::filesystem::temp_directory_path() / "kitfs_vault_persist_test";
    std::filesystem::remove_all(tmpDir);
    const auto vaultPath = tmpDir / "credentials.vault";

    auto mockSmb = std::make_shared<MockRemoteBackend>("smb");
    mockSmb->expectedUser = "cinema";
    mockSmb->expectedPass = "SuperSecretVaultPass!99";
    mockSmb->seedFile("/Movies/Dune.mkv", "SPICE_FLOWS");
    mockSmb->seedFile("/Series/Andor.mkv", "REBELLION");

    auto mockFtp = std::make_shared<MockRemoteBackend>("ftp");
    mockFtp->expectedUser = "temp";
    mockFtp->expectedPass = "ephemeral";
    mockFtp->seedFile("/roms/metroid.nes", "SAMUS");

    // Session 1: persist SMB credentials, keep FTP credentials session-only
    {
        FileSystem fs1;
        fs1.registerBackend("smb", mockSmb);
        fs1.registerBackend("ftp", mockFtp);
        CHECK(fs1.credentials().enablePersistence(vaultPath).ok());

        const auto smbUri = Uri::parse("smb://192.168.1.40/Movies").value();
        const auto ftpUri = Uri::parse("ftp://192.168.1.41/roms").value();

        fs1.credentials().setForUri(smbUri, Credentials { "cinema", "SuperSecretVaultPass!99", "WORKGROUP", false }, true);
        fs1.credentials().setForUri(ftpUri, Credentials { "temp", "ephemeral", "", false }, false);

        CHECK(fs1.credentials().hasSavedCredentialsForUri(smbUri));
        CHECK(!fs1.credentials().hasSavedCredentialsForUri(ftpUri));
        CHECK(std::filesystem::exists(vaultPath));

        // Verify vault file does NOT contain cleartext password!
        std::ifstream ifs(vaultPath, std::ios::binary);
        const std::string rawBytes((std::istreambuf_iterator<char>(ifs)), {});
        CHECK(rawBytes.find("SuperSecretVaultPass!99") == std::string::npos);
        CHECK(rawBytes.find("ephemeral") == std::string::npos);
    }

    // Session 2: brand new FileSystem loads vault -> SMB & sibling share auto-connect with ZERO prompts!
    {
        FileSystem fs2;
        fs2.registerBackend("smb", mockSmb);
        fs2.registerBackend("ftp", mockFtp);
        CHECK(fs2.credentials().enablePersistence(vaultPath).ok());

        int promptCalls = 0;
        fs2.setCredentialProvider([&](const AuthChallenge&) -> std::optional<Credentials> {
            ++promptCalls;
            return std::nullopt;
        });

        auto movie = fs2.resolve("smb://192.168.1.40/Movies/Dune.mkv").value();
        CHECK_EQ(movie.readText().value(), std::string("SPICE_FLOWS"));
        CHECK_EQ(promptCalls, 0);

        // Sibling share on same host also auto-reconnects via hostEndpointKey!
        auto series = fs2.resolve("smb://192.168.1.40/Series/Andor.mkv").value();
        CHECK_EQ(series.readText().value(), std::string("REBELLION"));
        CHECK_EQ(promptCalls, 0);

        // Ephemeral FTP credentials were NOT persisted -> triggers auth prompt
        auto rom = fs2.resolve("ftp://192.168.1.41/roms/metroid.nes").value();
        CHECK(!rom.readText().ok());
        CHECK_EQ(promptCalls, 1);

        // Forget SMB credentials -> must delete from disk vault too
        fs2.credentials().removeForUri(Uri::parse("smb://192.168.1.40/Movies").value());
        CHECK(!fs2.credentials().hasSavedCredentialsForUri(Uri::parse("smb://192.168.1.40/Movies").value()));
    }

    // Session 3: forgotten SMB credentials require auth again
    {
        FileSystem fs3;
        fs3.registerBackend("smb", mockSmb);
        CHECK(fs3.credentials().enablePersistence(vaultPath).ok());
        auto movie = fs3.resolve("smb://192.168.1.40/Movies/Dune.mkv").value();
        auto res = movie.readText();
        CHECK(!res.ok());
        CHECK(res.error().isAuthError());
    }

    // Tampered vault file must fail integrity MAC check cleanly
    {
        std::fstream fsMod(vaultPath, std::ios::in | std::ios::out | std::ios::binary);
        fsMod.seekp(20);
        char b = 0;
        fsMod.read(&b, 1);
        fsMod.seekp(20);
        b ^= 0x55;
        fsMod.write(&b, 1);
        fsMod.close();

        CredentialStore tampered;
        CHECK(!tampered.enablePersistence(vaultPath).ok());
    }

    std::filesystem::remove_all(tmpDir);
}

KITFS_TEST(MdnsWireFormatAndAsyncServerDiscovery) {
    // 1. Verify query builder
    const auto query = buildDnsSdPtrQueryPacket({ "_smb._tcp.local", "_webdavs._tcp.local" });
    CHECK(query.size() > 30);
    CHECK_EQ(query[5], static_cast<std::uint8_t>(2)); // QDCOUNT == 2

    // 2. Build a real RFC 6762/6763 binary DNS-SD response with compression pointers,
    //    advertising both SMB (192.168.1.25:445) and WebDAVS (192.168.1.30:8443, path=/remote.php/dav)
    std::vector<std::uint8_t> pkt {
        0x00, 0x00, 0x84, 0x00, // ID=0, QR=1, AA=1
        0x00, 0x00,             // QDCOUNT=0
        0x00, 0x02,             // ANCOUNT=2 (2 PTRs)
        0x00, 0x00,             // NSCOUNT=0
        0x00, 0x05              // ARCOUNT=5 (2 SRVs, 1 TXT, 2 As)
    };
    auto appendLabel = [&](std::string_view label) {
        pkt.push_back(static_cast<std::uint8_t>(label.size()));
        for (char c : label) pkt.push_back(static_cast<std::uint8_t>(c));
    };
    auto appendBe16 = [&](std::uint16_t v) {
        pkt.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
        pkt.push_back(static_cast<std::uint8_t>(v & 0xFF));
    };
    auto appendBe32 = [&](std::uint32_t v) {
        pkt.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
        pkt.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
        pkt.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
        pkt.push_back(static_cast<std::uint8_t>(v & 0xFF));
    };
    auto appendPtrComp = [&](std::uint16_t off) {
        appendBe16(static_cast<std::uint16_t>(0xC000u | off));
    };

    // AN1: _smb._tcp.local -> Synology NAS._smb._tcp.local
    const std::uint16_t smbSvcOff = static_cast<std::uint16_t>(pkt.size());
    appendLabel("_smb"); appendLabel("_tcp");
    const std::uint16_t localOff = static_cast<std::uint16_t>(pkt.size());
    appendLabel("local"); pkt.push_back(0);
    appendBe16(12); appendBe16(1); appendBe32(120);
    const std::size_t rd1LenPos = pkt.size(); appendBe16(0);
    const std::uint16_t smbInstOff = static_cast<std::uint16_t>(pkt.size());
    appendLabel("Synology NAS"); appendPtrComp(smbSvcOff);
    const std::uint16_t rd1Len = static_cast<std::uint16_t>(pkt.size() - (rd1LenPos + 2));
    pkt[rd1LenPos] = static_cast<std::uint8_t>(rd1Len >> 8);
    pkt[rd1LenPos + 1] = static_cast<std::uint8_t>(rd1Len & 0xFF);

    // AN2: _webdavs._tcp.local -> Nextcloud._webdavs._tcp.local
    const std::uint16_t davSvcOff = static_cast<std::uint16_t>(pkt.size());
    appendLabel("_webdavs"); appendLabel("_tcp"); appendPtrComp(localOff);
    appendBe16(12); appendBe16(1); appendBe32(120);
    const std::size_t rd2LenPos = pkt.size(); appendBe16(0);
    const std::uint16_t davInstOff = static_cast<std::uint16_t>(pkt.size());
    appendLabel("Nextcloud"); appendPtrComp(davSvcOff);
    const std::uint16_t rd2Len = static_cast<std::uint16_t>(pkt.size() - (rd2LenPos + 2));
    pkt[rd2LenPos] = static_cast<std::uint8_t>(rd2Len >> 8);
    pkt[rd2LenPos + 1] = static_cast<std::uint8_t>(rd2Len & 0xFF);

    // AR1: SRV Synology NAS -> nas.local:445
    appendPtrComp(smbInstOff);
    appendBe16(33); appendBe16(1); appendBe32(120);
    const std::size_t srv1LenPos = pkt.size(); appendBe16(0);
    appendBe16(0); appendBe16(0); appendBe16(445);
    const std::uint16_t nasHostOff = static_cast<std::uint16_t>(pkt.size());
    appendLabel("nas"); appendPtrComp(localOff);
    const std::uint16_t srv1Len = static_cast<std::uint16_t>(pkt.size() - (srv1LenPos + 2));
    pkt[srv1LenPos] = static_cast<std::uint8_t>(srv1Len >> 8);
    pkt[srv1LenPos + 1] = static_cast<std::uint8_t>(srv1Len & 0xFF);

    // AR2: SRV Nextcloud -> cloud.local:8443
    appendPtrComp(davInstOff);
    appendBe16(33); appendBe16(1); appendBe32(120);
    const std::size_t srv2LenPos = pkt.size(); appendBe16(0);
    appendBe16(0); appendBe16(0); appendBe16(8443);
    const std::uint16_t cloudHostOff = static_cast<std::uint16_t>(pkt.size());
    appendLabel("cloud"); appendPtrComp(localOff);
    const std::uint16_t srv2Len = static_cast<std::uint16_t>(pkt.size() - (srv2LenPos + 2));
    pkt[srv2LenPos] = static_cast<std::uint8_t>(srv2Len >> 8);
    pkt[srv2LenPos + 1] = static_cast<std::uint8_t>(srv2Len & 0xFF);

    // AR3: TXT Nextcloud -> path=/remote.php/dav
    appendPtrComp(davInstOff);
    appendBe16(16); appendBe16(1); appendBe32(120);
    const std::string txtKv = "path=/remote.php/dav";
    appendBe16(static_cast<std::uint16_t>(txtKv.size() + 1));
    pkt.push_back(static_cast<std::uint8_t>(txtKv.size()));
    pkt.insert(pkt.end(), txtKv.begin(), txtKv.end());

    // AR4: A nas.local -> 192.168.1.25
    appendPtrComp(nasHostOff);
    appendBe16(1); appendBe16(1); appendBe32(120);
    appendBe16(4);
    pkt.push_back(192); pkt.push_back(168); pkt.push_back(1); pkt.push_back(25);

    // AR5: A cloud.local -> 192.168.1.30
    appendPtrComp(cloudHostOff);
    appendBe16(1); appendBe16(1); appendBe32(120);
    appendBe16(4);
    pkt.push_back(192); pkt.push_back(168); pkt.push_back(1); pkt.push_back(30);

    MdnsParsedRecords parsed;
    CHECK(parseDnsSdResponsePacket(pkt.data(), pkt.size(), parsed));
    auto servers = assembleDiscoveredServers(parsed, "mDNS");

    // Deduplicate & sort through FileSystem::discovery() using a mock provider
    class FakeProvider final : public DiscoveryProvider {
    public:
        explicit FakeProvider(std::vector<DiscoveredServer> s) : list(std::move(s)) {}
        std::string name() const override { return "MockLAN"; }
        std::vector<DiscoveredServer> discover(
            const std::vector<Protocol>&,
            std::chrono::milliseconds,
            const std::atomic<bool>&
        ) override {
            return list;
        }
        std::vector<DiscoveredServer> list;
    };

    FileSystem fs;
    fs.discovery().setProvider(std::make_shared<FakeProvider>(servers));
    CHECK(fs.discovery().startScanAsync(std::chrono::milliseconds(500)));
    for (int i = 0; i < 100 && fs.discovery().isScanning(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(!fs.discovery().isScanning());
    CHECK(fs.discovery().hasCompletedScan());

    const auto found = fs.discovery().servers();
    CHECK_EQ(found.size(), static_cast<std::size_t>(2));
    CHECK_EQ(found[0].name, std::string("Synology NAS"));
    CHECK_EQ(found[0].rootUri(), std::string("smb://192.168.1.25/"));
    CHECK_EQ(found[1].name, std::string("Nextcloud"));
    CHECK_EQ(found[1].rootUri(), std::string("webdavs://192.168.1.30:8443/remote.php/dav"));

    // 3. Verify RFC 1002 NetBIOS NBSTAT query & response name extraction
    const auto nbQuery = buildNetBiosNbstatQueryPacket(0x1234);
    CHECK_EQ(nbQuery.size(), static_cast<std::size_t>(50));
    CHECK_EQ(nbQuery[47], static_cast<std::uint8_t>(0x21)); // NBSTAT

    std::vector<std::uint8_t> nbResp(12 + 34 + 10 + 1 + 2 * 18, 0);
    nbResp[0] = 0x12; nbResp[1] = 0x34;
    nbResp[2] = 0x84; // QR=1 response
    nbResp[6] = 0x00; nbResp[7] = 0x01; // ANCOUNT=1
    nbResp[12] = 0x20; // 32-byte encoded name + null terminator at 45
    std::size_t p = 12 + 34; // after name
    nbResp[p + 0] = 0x00; nbResp[p + 1] = 0x21; // NBSTAT
    nbResp[p + 2] = 0x00; nbResp[p + 3] = 0x01; // IN
    nbResp[p + 8] = 0x00; nbResp[p + 9] = static_cast<std::uint8_t>(1 + 2 * 18);
    p += 10;
    nbResp[p++] = 2; // 2 entries
    // Entry 0: WORKGROUP (group flag 0x8000 -> must be skipped!)
    std::memcpy(nbResp.data() + p, "WORKGROUP      ", 15);
    nbResp[p + 15] = 0x00;
    nbResp[p + 16] = 0x84; nbResp[p + 17] = 0x00;
    p += 18;
    // Entry 1: HOMENAS (unique 0x20 File Server service -> must be selected!)
    std::memcpy(nbResp.data() + p, "HOMENAS        ", 15);
    nbResp[p + 15] = 0x20;
    nbResp[p + 16] = 0x04; nbResp[p + 17] = 0x00;

    const auto nbName = parseNetBiosNbstatResponse(nbResp.data(), nbResp.size());
    CHECK(nbName.has_value());
    CHECK_EQ(*nbName, std::string("HOMENAS"));

    // 4. Verify RFC 4918 WebDAV OPTIONS header verification (zero false positives)
    CHECK(httpResponseHasWebDavHeader("HTTP/1.1 200 OK\r\nDAV: 1,2\r\nAllow: OPTIONS, GET\r\n\r\n"));
    CHECK(httpResponseHasWebDavHeader("HTTP/1.1 200 OK\r\nAllow: OPTIONS, GET, PROPFIND, MKCOL\r\n\r\n"));
    CHECK(!httpResponseHasWebDavHeader("HTTP/1.1 200 OK\r\nServer: nginx\r\nAllow: GET, HEAD, POST\r\n\r\n"));

    // 5. Verify deduplication prefers friendly Bonjour/NetBIOS name over generic "SMB Server (...)"
    class DupMergeProvider final : public DiscoveryProvider {
    public:
        std::string name() const override { return "DupMerge"; }
        std::vector<DiscoveredServer> discover(
            const std::vector<Protocol>&,
            std::chrono::milliseconds,
            const std::atomic<bool>&
        ) override {
            return {
                DiscoveredServer { "a", "SMB Server (192.168.1.50)", Protocol::Smb, "192.168.1.50", "", 445, "/", "LAN Scan" },
                DiscoveredServer { "b", "LivingRoom NAS", Protocol::Smb, "192.168.1.50", "nas.local", 445, "/", "Bonjour" }
            };
        }
    };
    fs.discovery().setProvider(std::make_shared<DupMergeProvider>());
    const auto merged = fs.discovery().scanSync(std::chrono::milliseconds(500));
    CHECK_EQ(merged.size(), static_cast<std::size_t>(1));
    CHECK_EQ(merged[0].name, std::string("LivingRoom NAS"));
}

int main() {
    return kitfs::test::runAll();
}
