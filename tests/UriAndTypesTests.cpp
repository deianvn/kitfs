#include "TestHarness.hpp"

#include "kitfs/kitfs.hpp"

using namespace kitfs;

KITFS_TEST(ParseLocalPathsAndFileUris) {
    auto u1 = Uri::parse("/tmp/My Games/Super Mario.nes");
    CHECK(u1.ok());
    CHECK(u1->protocol() == Protocol::Local);
    CHECK(u1->isLocal());
    CHECK_EQ(u1->path(), std::string("/tmp/My Games/Super Mario.nes"));
    CHECK_EQ(u1->filename(), std::string("Super Mario.nes"));
    CHECK_EQ(u1->toString(false), std::string("file:///tmp/My%20Games/Super%20Mario.nes"));

    auto roundTrip = Uri::parse(u1->toString(false));
    CHECK(roundTrip.ok());
    CHECK(*roundTrip == *u1);
    CHECK_EQ(roundTrip->path(), std::string("/tmp/My Games/Super Mario.nes"));
}

KITFS_TEST(ParseRemoteProtocolsAndRedactPassword) {
    auto ftp = Uri::parse("ftp://alice:s3cr3t@nas.local:2121/roms/../roms/nes/mario.nes");
    CHECK(ftp.ok());
    CHECK(ftp->protocol() == Protocol::Ftp);
    CHECK_EQ(ftp->username(), std::string("alice"));
    CHECK_EQ(ftp->password(), std::string("s3cr3t"));
    CHECK_EQ(ftp->host(), std::string("nas.local"));
    CHECK_EQ(ftp->effectivePort(), static_cast<std::uint16_t>(2121));
    CHECK_EQ(ftp->path(), std::string("/roms/nes/mario.nes"));
    // Default toString and displayString MUST never expose password
    CHECK(ftp->toString(false).find("s3cr3t") == std::string::npos);
    CHECK(ftp->displayString().find("s3cr3t") == std::string::npos);
    CHECK_EQ(ftp->endpointKey(), std::string("ftp://nas.local:2121"));

    auto dav = Uri::parse("webdavs://cloud.example.com/remote.php/dav/files/bob/");
    CHECK(dav.ok());
    CHECK(dav->protocol() == Protocol::WebDavs);
    CHECK_EQ(dav->effectivePort(), static_cast<std::uint16_t>(443));
    CHECK_EQ(dav->path(), std::string("/remote.php/dav/files/bob"));

    auto smb = Uri::parse("smb://192.168.1.50/RetroGames/SNES/chrono.sfc");
    CHECK(smb.ok());
    CHECK(smb->protocol() == Protocol::Smb);
    CHECK_EQ(smb->smbShare(), std::string("RetroGames"));
    CHECK_EQ(smb->smbSubPath(), std::string("/SNES/chrono.sfc"));
    CHECK_EQ(smb->endpointKey(), std::string("smb://192.168.1.50:445/RetroGames"));
    CHECK_EQ(smb->hostEndpointKey(), std::string("smb://192.168.1.50:445"));
}

KITFS_TEST(ParentChildAndAncestorChecks) {
    auto base = Uri::parse("ftp://nas/roms/snes").value();
    CHECK_EQ(base.parent().path(), std::string("/roms"));
    CHECK_EQ(base.parent().parent().path(), std::string("/"));
    CHECK_EQ(base.parent().parent().parent().path(), std::string("/"));

    auto child = base.child("zelda.sfc");
    CHECK_EQ(child.path(), std::string("/roms/snes/zelda.sfc"));
    CHECK(base.isSameOrAncestorOf(base));
    CHECK(base.isSameOrAncestorOf(child));
    CHECK(!child.isSameOrAncestorOf(base));

    auto sibling = Uri::parse("ftp://nas/roms/snes2").value();
    CHECK(!base.isSameOrAncestorOf(sibling));
}

KITFS_TEST(PasteDestinationRules) {
    auto curDir = Uri::parse("file:///roms").value();

    // Pasting over a directory pastes INSIDE that directory
    Entry dirEntry;
    dirEntry.name = "nes";
    dirEntry.uri = "file:///roms/nes";
    dirEntry.type = EntryType::Directory;
    auto destOverDir = FileSystem::resolvePasteDestination(curDir, dirEntry);
    CHECK_EQ(destOverDir.path(), std::string("/roms/nes"));

    // Pasting over a file pastes in the directory the file is in
    Entry fileEntry;
    fileEntry.name = "mario.nes";
    fileEntry.uri = "file:///roms/mario.nes";
    fileEntry.type = EntryType::File;
    auto destOverFile = FileSystem::resolvePasteDestination(curDir, fileEntry);
    CHECK_EQ(destOverFile.path(), std::string("/roms"));

    // Empty folder / no focus pastes in current directory
    auto destEmpty = FileSystem::resolvePasteDestination(curDir, std::nullopt);
    CHECK_EQ(destEmpty.path(), std::string("/roms"));
}

KITFS_TEST(FilenameEncodingFallbackAndPerMountOverride) {
    // 1. Valid UTF-8 is ALWAYS preserved untouched, even when fallback is CP1251/CP1253
    const std::string utf8Cyrillic = "Матрица.mkv";
    const std::string utf8Greek = "Ταινία.mkv";
    CHECK(isValidUtf8(utf8Cyrillic));
    CHECK(isValidUtf8(utf8Greek));
    CHECK_EQ(decodeFilenameToUtf8(utf8Cyrillic, TextEncoding::Cp1251), utf8Cyrillic);
    CHECK_EQ(decodeFilenameToUtf8(utf8Greek, TextEncoding::Cp1251), utf8Greek);

    // 2. Legacy CP1251 bytes ("Матрица.mkv") decode cleanly to UTF-8 Cyrillic
    const std::string cp1251Raw = "\xCC\xE0\xF2\xF0\xE8\xF6\xE0.mkv";
    CHECK(!isValidUtf8(cp1251Raw));
    CHECK_EQ(decodeFilenameToUtf8(cp1251Raw, TextEncoding::Cp1251), utf8Cyrillic);

    // 3. Legacy CP1253 bytes ("Ταινία.mkv": D4 E1 E9 ED DF E1) decode cleanly to UTF-8 Greek
    const std::string cp1253Raw = "\xD4\xE1\xE9\xED\xDF\xE1.mkv";
    CHECK(!isValidUtf8(cp1253Raw));
    CHECK_EQ(decodeFilenameToUtf8(cp1253Raw, TextEncoding::Cp1253), utf8Greek);

    // 4. Legacy KOI8-R bytes ("Привет": F0 D2 C9 D7 C5 D4) decode cleanly to UTF-8 Cyrillic
    const std::string koi8Raw = "\xF0\xD2\xC9\xD7\xC5\xD4.txt";
    CHECK(!isValidUtf8(koi8Raw));
    CHECK_EQ(decodeFilenameToUtf8(koi8Raw, TextEncoding::Koi8R), std::string("Привет.txt"));

    // 5. Key round-trips
    for (const auto& info : supportedTextEncodings()) {
        CHECK(textEncodingFromKey(info.key) == info.encoding);
    }

    // 6. FileSystem(TextEncoding::Cp1251) init default + per-mount CP1253 override preserve raw wire URI!
    class RawByteMockFtp final : public VfsBackend {
    public:
        std::string cp1251File { "\xCC\xE0\xF2\xF0\xE8\xF6\xE0.mkv" };
        std::string cp1253File { "\xD4\xE1\xE9\xED\xDF\xE1.mkv" };

        std::string name() const override { return "ftp"; }
        BackendCapabilities capabilities() const noexcept override { return {}; }
        bool buffersWritesUntilClose() const noexcept override { return false; }
        Result<void> connect(const Uri&, const std::optional<Credentials>&) override {
            return Result<void>::success();
        }
        void disconnect(const std::string&) override {}
        bool isConnected(const std::string&) const override { return true; }

        Result<std::vector<Entry>> list(const Uri& dir, const std::optional<Credentials>&) override {
            std::vector<Entry> out;
            const std::string& raw = (dir.host() == "greek.lan") ? cp1253File : cp1251File;
            Entry e;
            e.name = raw;
            e.uri = dir.withoutCredentials().child(raw).toString(false);
            e.type = EntryType::File;
            e.size = 4;
            out.push_back(std::move(e));
            return out;
        }
        Result<Entry> stat(const Uri& target, const std::optional<Credentials>&) override {
            Entry e;
            e.name = target.filename();
            e.uri = target.withoutCredentials().toString(false);
            e.type = EntryType::File;
            e.size = 4;
            return e;
        }
        Result<std::unique_ptr<InputStream>> openRead(const Uri& target, const std::optional<Credentials>&) override {
            const std::string& expected = (target.host() == "greek.lan") ? cp1253File : cp1251File;
            if (target.filename() != expected) {
                return Error::make(ErrorCode::NotFound, "Raw wire byte mismatch");
            }
            return std::unique_ptr<InputStream>(
                new MemoryInputStream(std::vector<std::uint8_t> { 'O', 'K', '!', '!' })
            );
        }
        Result<std::unique_ptr<OutputStream>> openWrite(const Uri&, WriteMode, const std::optional<Credentials>&) override {
            return Error::make(ErrorCode::UnsupportedOperation, "RO");
        }
        Result<void> mkdir(const Uri&, const std::optional<Credentials>&) override { return Result<void>::success(); }
        Result<void> remove(const Uri&, bool, const std::optional<Credentials>&) override { return Result<void>::success(); }
        Result<void> rename(const Uri&, const Uri&, const std::optional<Credentials>&) override { return Result<void>::success(); }
    };

    FileSystem fs(TextEncoding::Cp1251);
    CHECK(fs.fallbackFilenameEncoding() == TextEncoding::Cp1251);
    fs.registerBackend("ftp", std::make_shared<RawByteMockFtp>());

    // Per-mount CP1253 override for greek.lan
    MountConfig greekMount;
    greekMount.id = "greek";
    greekMount.label = "Greek NAS";
    greekMount.rootUri = "ftp://greek.lan/";
    greekMount.filenameEncoding = TextEncoding::Cp1253;
    CHECK(fs.addMount(greekMount).ok());

    // Default CP1251 share lists UTF-8 "Матрица.mkv" AND opens raw wire URI cleanly!
    auto ruList = fs.list(Uri::parse("ftp://ru.lan/").value());
    CHECK(ruList.ok() && ruList->size() == 1);
    CHECK_EQ((*ruList)[0].name, utf8Cyrillic);
    auto ruRes = fs.resolve((*ruList)[0].uri);
    CHECK(ruRes.ok());
    CHECK_EQ(ruRes->displayName(), utf8Cyrillic);
    CHECK_EQ(ruRes->readText().value(), std::string("OK!!"));

    // Per-mount CP1253 share lists UTF-8 "Ταινία.mkv" AND opens raw wire URI cleanly!
    auto grList = fs.list(Uri::parse("ftp://greek.lan/").value());
    CHECK(grList.ok() && grList->size() == 1);
    CHECK_EQ((*grList)[0].name, utf8Greek);
    auto grRes = fs.resolve((*grList)[0].uri);
    CHECK(grRes.ok());
    CHECK_EQ(grRes->displayName(), utf8Greek);
    CHECK_EQ(grRes->readText().value(), std::string("OK!!"));
}

int main() {
    return kitfs::test::runAll();
}
