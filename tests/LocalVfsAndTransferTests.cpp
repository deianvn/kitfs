#include "TestHarness.hpp"

#include "kitfs/kitfs.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include <zlib.h>

using namespace kitfs;

namespace {

    struct TempDir {
        std::filesystem::path root;

        TempDir() {
            static std::atomic<int> counter { 0 };
            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            root = std::filesystem::temp_directory_path() /
                ("kitfs-local-test-" + std::to_string(now) + "-" + std::to_string(++counter));
            std::filesystem::create_directories(root);
        }

        ~TempDir() {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    };

    struct TestArchiveSpec {
        std::string name;
        std::string payload;
        bool deflate { false };
        bool utf8Flag { true };
        bool isDirectory { false };
    };

    void pushU16(std::vector<std::uint8_t>& out, std::uint16_t v) {
        out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    }

    void pushU32(std::vector<std::uint8_t>& out, std::uint32_t v) {
        out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    }

    void pushVint(std::vector<std::uint8_t>& out, std::uint64_t v) {
        while (true) {
            std::uint8_t b = static_cast<std::uint8_t>(v & 0x7Fu);
            v >>= 7;
            if (v != 0) b |= 0x80u;
            out.push_back(b);
            if (v == 0) break;
        }
    }

    std::vector<std::uint8_t> rawDeflate(const std::string& input) {
        z_stream zs {};
        deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
        std::vector<std::uint8_t> out(deflateBound(&zs, static_cast<uLong>(input.size())) + 16u);
        zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
        zs.avail_in = static_cast<uInt>(input.size());
        zs.next_out = out.data();
        zs.avail_out = static_cast<uInt>(out.size());
        deflate(&zs, Z_FINISH);
        out.resize(zs.total_out);
        deflateEnd(&zs);
        return out;
    }

    std::vector<std::uint8_t> buildTestZip(const std::vector<TestArchiveSpec>& items) {
        std::vector<std::uint8_t> buf;
        struct CdRec {
            std::string name;
            std::uint16_t flags;
            std::uint16_t method;
            std::uint32_t crc;
            std::uint32_t compSize;
            std::uint32_t uncompSize;
            std::uint32_t localOff;
        };
        std::vector<CdRec> cds;

        for (const auto& item : items) {
            const std::uint32_t localOff = static_cast<std::uint32_t>(buf.size());
            const std::uint16_t flags = item.utf8Flag ? 0x0800u : 0x0000u;
            const std::uint16_t method = (!item.isDirectory && item.deflate) ? 8u : 0u;
            std::vector<std::uint8_t> comp;
            if (!item.isDirectory) {
                if (item.deflate) {
                    comp = rawDeflate(item.payload);
                } else {
                    comp.assign(item.payload.begin(), item.payload.end());
                }
            }
            const std::uint32_t crc = item.isDirectory
                ? 0u
                : static_cast<std::uint32_t>(crc32(
                    0L,
                    reinterpret_cast<const Bytef*>(item.payload.data()),
                    static_cast<uInt>(item.payload.size())
                ));

            pushU32(buf, 0x04034B50u);
            pushU16(buf, 20u);
            pushU16(buf, flags);
            pushU16(buf, method);
            pushU16(buf, 0u);
            pushU16(buf, 0u);
            pushU32(buf, crc);
            pushU32(buf, static_cast<std::uint32_t>(comp.size()));
            pushU32(buf, static_cast<std::uint32_t>(item.payload.size()));
            pushU16(buf, static_cast<std::uint16_t>(item.name.size()));
            pushU16(buf, 0u);
            buf.insert(buf.end(), item.name.begin(), item.name.end());
            buf.insert(buf.end(), comp.begin(), comp.end());

            cds.push_back({
                item.name, flags, method, crc,
                static_cast<std::uint32_t>(comp.size()),
                static_cast<std::uint32_t>(item.payload.size()),
                localOff
            });
        }

        const std::uint32_t cdStart = static_cast<std::uint32_t>(buf.size());
        for (const auto& r : cds) {
            pushU32(buf, 0x02014B50u);
            pushU16(buf, 20u);
            pushU16(buf, 20u);
            pushU16(buf, r.flags);
            pushU16(buf, r.method);
            pushU16(buf, 0u);
            pushU16(buf, 0u);
            pushU32(buf, r.crc);
            pushU32(buf, r.compSize);
            pushU32(buf, r.uncompSize);
            pushU16(buf, static_cast<std::uint16_t>(r.name.size()));
            pushU16(buf, 0u);
            pushU16(buf, 0u);
            pushU16(buf, 0u);
            pushU16(buf, 0u);
            pushU32(buf, 0u);
            pushU32(buf, r.localOff);
            buf.insert(buf.end(), r.name.begin(), r.name.end());
        }
        const std::uint32_t cdSize = static_cast<std::uint32_t>(buf.size()) - cdStart;

        pushU32(buf, 0x06054B50u);
        pushU16(buf, 0u);
        pushU16(buf, 0u);
        pushU16(buf, static_cast<std::uint16_t>(cds.size()));
        pushU16(buf, static_cast<std::uint16_t>(cds.size()));
        pushU32(buf, cdSize);
        pushU32(buf, cdStart);
        pushU16(buf, 0u);
        return buf;
    }

    std::vector<std::uint8_t> buildTestRar5(const std::vector<TestArchiveSpec>& items) {
        std::vector<std::uint8_t> out { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x01, 0x00 };
        auto appendBlock = [&](const std::vector<std::uint8_t>& body, const std::string& data) {
            std::vector<std::uint8_t> sizeAndBody;
            pushVint(sizeAndBody, body.size());
            sizeAndBody.insert(sizeAndBody.end(), body.begin(), body.end());
            const std::uint32_t hcrc = static_cast<std::uint32_t>(
                crc32(0L, sizeAndBody.data(), static_cast<uInt>(sizeAndBody.size()))
            );
            pushU32(out, hcrc);
            out.insert(out.end(), sizeAndBody.begin(), sizeAndBody.end());
            out.insert(out.end(), data.begin(), data.end());
        };

        // Main archive header (type=1, flags=0, archiveFlags=0)
        {
            std::vector<std::uint8_t> mainBody;
            pushVint(mainBody, 1);
            pushVint(mainBody, 0);
            pushVint(mainBody, 0);
            appendBlock(mainBody, {});
        }
        // File headers (type=2)
        for (const auto& item : items) {
            std::vector<std::uint8_t> fb;
            pushVint(fb, 2); // file header
            const std::uint64_t hdrFlags = item.isDirectory ? 0u : 0x0002u; // HAS_DATA
            pushVint(fb, hdrFlags);
            if (!item.isDirectory) {
                pushVint(fb, item.payload.size()); // dataSize
            }
            const std::uint64_t fileFlags = item.isDirectory ? 0x0001u : 0x0004u; // DIR or HAS_CRC32
            pushVint(fb, fileFlags);
            pushVint(fb, item.isDirectory ? 0u : item.payload.size()); // unpackedSize
            pushVint(fb, item.isDirectory ? 0x41EDu : 0x81A4u); // attrs
            if (!item.isDirectory) {
                const std::uint32_t dcrc = static_cast<std::uint32_t>(crc32(
                    0L,
                    reinterpret_cast<const Bytef*>(item.payload.data()),
                    static_cast<uInt>(item.payload.size())
                ));
                pushU32(fb, dcrc);
            }
            pushVint(fb, 0); // compInfo (method 0 = store)
            pushVint(fb, 1); // hostOs = Unix
            pushVint(fb, item.name.size());
            fb.insert(fb.end(), item.name.begin(), item.name.end());
            appendBlock(fb, item.isDirectory ? std::string {} : item.payload);
        }
        // End of archive header (type=5, flags=0, endFlags=0)
        {
            std::vector<std::uint8_t> endBody;
            pushVint(endBody, 5);
            pushVint(endBody, 0);
            pushVint(endBody, 0);
            appendBlock(endBody, {});
        }
        return out;
    }

    std::vector<std::uint8_t> buildTestRar4(const std::vector<TestArchiveSpec>& items) {
        std::vector<std::uint8_t> out { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x00 };
        auto appendBlock = [&](std::uint8_t type, std::uint16_t flags, const std::vector<std::uint8_t>& body, const std::string& data) {
            std::vector<std::uint8_t> hdr;
            hdr.push_back(type);
            pushU16(hdr, flags);
            pushU16(hdr, static_cast<std::uint16_t>(7 + body.size()));
            hdr.insert(hdr.end(), body.begin(), body.end());
            const std::uint32_t fullCrc = static_cast<std::uint32_t>(
                crc32(0L, hdr.data(), static_cast<uInt>(hdr.size()))
            );
            pushU16(out, static_cast<std::uint16_t>(fullCrc & 0xFFFFu));
            out.insert(out.end(), hdr.begin(), hdr.end());
            out.insert(out.end(), data.begin(), data.end());
        };

        // Main header (0x73)
        appendBlock(0x73u, 0x0000u, { 0, 0, 0, 0, 0, 0 }, {});

        // File headers (0x74)
        for (const auto& item : items) {
            std::vector<std::uint8_t> fb;
            const std::uint32_t sz = item.isDirectory ? 0u : static_cast<std::uint32_t>(item.payload.size());
            const std::uint32_t fcrc = item.isDirectory
                ? 0u
                : static_cast<std::uint32_t>(crc32(
                    0L,
                    reinterpret_cast<const Bytef*>(item.payload.data()),
                    static_cast<uInt>(item.payload.size())
                ));
            pushU32(fb, sz); // packSize
            pushU32(fb, sz); // unpSize
            fb.push_back(3u); // host OS = Unix
            pushU32(fb, fcrc);
            pushU32(fb, 0u); // ftime
            fb.push_back(29u); // unpVer
            fb.push_back(0x30u); // method = Store
            pushU16(fb, static_cast<std::uint16_t>(item.name.size()));
            pushU32(fb, item.isDirectory ? 0x10u : 0x20u); // attr
            fb.insert(fb.end(), item.name.begin(), item.name.end());
            const std::uint16_t flags = item.isDirectory ? 0x80E0u : 0x8000u;
            appendBlock(0x74u, flags, fb, item.isDirectory ? std::string {} : item.payload);
        }

        // End of archive (0x7B)
        appendBlock(0x7Bu, 0x4000u, {}, {});
        return out;
    }

} // namespace

KITFS_TEST(LocalCrudAndStreaming) {
    TempDir tmp;
    FileSystem fs;

    auto root = fs.localResource(tmp.root);
    auto sub = root.child("games");
    CHECK(sub.mkdir().ok());
    CHECK(sub.isDirectory().value());

    auto file = sub.child("readme.txt");
    CHECK(file.writeText("hello kitfs!").ok());
    CHECK(file.exists().value());
    CHECK(file.isFile().value());
    CHECK_EQ(file.readText().value(), std::string("hello kitfs!"));

    // Streaming read + seek
    auto in = file.openRead();
    CHECK(in.ok());
    CHECK((*in)->canSeek());
    CHECK((*in)->seek(6).ok());
    CHECK_EQ((*in)->readAllText().value(), std::string("kitfs!"));

    // Materialize local file returns the direct path without copying
    auto mat = file.materializeToLocalFile();
    CHECK(mat.ok());
    CHECK(!mat->isTemporary());
    CHECK_EQ(mat->path().filename().string(), std::string("readme.txt"));

    // Rename
    auto renamed = file.rename("notes.txt");
    CHECK(renamed.ok());
    CHECK(!file.exists().value());
    CHECK(renamed->exists().value());
    CHECK_EQ(renamed->readText().value(), std::string("hello kitfs!"));

    // Listing order: directories first, then files alphabetically
    CHECK(sub.child("z_dir").mkdir().ok());
    CHECK(sub.child("a_file.bin").writeText("123").ok());
    auto entries = sub.list().value();
    CHECK_EQ(entries.size(), static_cast<std::size_t>(3));
    CHECK_EQ(entries[0].name, std::string("z_dir"));
    CHECK(entries[0].isDirectory());
    CHECK_EQ(entries[1].name, std::string("a_file.bin"));
    CHECK_EQ(entries[2].name, std::string("notes.txt"));
}

KITFS_TEST(CopyMergeKeepExistingVsMergeOverwriteVsOverwrite) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);

    // Prepare source folder: src/pack/{shared.txt="NEW", added.txt="ADDED", sub/deep.txt="DEEP"}
    auto srcPack = root.child("src").child("pack");
    CHECK(srcPack.child("sub").mkdir(true).ok());
    CHECK(srcPack.child("shared.txt").writeText("NEW").ok());
    CHECK(srcPack.child("added.txt").writeText("ADDED").ok());
    CHECK(srcPack.child("sub").child("deep.txt").writeText("DEEP").ok());

    auto setupDest = [&](std::string_view name) {
        auto destBase = root.child(name);
        auto destPack = destBase.child("pack");
        CHECK(destPack.mkdir(true).ok());
        CHECK(destPack.child("shared.txt").writeText("OLD").ok());
        CHECK(destPack.child("existing_only.txt").writeText("KEEP_ME").ok());
        return destBase;
    };

    // 1. ConflictPolicy::Fail detects collision
    {
        auto destBase = setupDest("dest_fail");
        auto conflicts = fs.detectConflicts({ srcPack.uri() }, destBase.uri());
        CHECK(conflicts.ok());
        CHECK_EQ(conflicts->size(), static_cast<std::size_t>(1));
        CHECK(conflicts->front().sourceIsDirectory);
        CHECK(conflicts->front().destinationIsDirectory);

        TransferOptions opts;
        opts.conflictPolicy = ConflictPolicy::Fail;
        auto res = fs.copyItem(srcPack.uri(), destBase.uri(), opts);
        CHECK(!res.ok());
        CHECK(res.error().code == ErrorCode::AlreadyExists);
    }

    // 2. ConflictPolicy::MergeKeepExisting preserves existing_only.txt AND keeps OLD shared.txt
    {
        auto destBase = setupDest("dest_merge_keep");
        TransferOptions opts;
        opts.conflictPolicy = ConflictPolicy::MergeKeepExisting;
        CHECK(fs.copyItem(srcPack.uri(), destBase.uri(), opts).ok());

        auto destPack = destBase.child("pack");
        CHECK_EQ(destPack.child("existing_only.txt").readText().value(), std::string("KEEP_ME"));
        CHECK_EQ(destPack.child("shared.txt").readText().value(), std::string("OLD"));
        CHECK_EQ(destPack.child("added.txt").readText().value(), std::string("ADDED"));
        CHECK_EQ(destPack.child("sub").child("deep.txt").readText().value(), std::string("DEEP"));
    }

    // 3. ConflictPolicy::MergeOverwrite preserves existing_only.txt AND overwrites shared.txt -> NEW
    {
        auto destBase = setupDest("dest_merge_overwrite");
        TransferOptions opts;
        opts.conflictPolicy = ConflictPolicy::MergeOverwrite;
        CHECK(fs.copyItem(srcPack.uri(), destBase.uri(), opts).ok());

        auto destPack = destBase.child("pack");
        CHECK_EQ(destPack.child("existing_only.txt").readText().value(), std::string("KEEP_ME"));
        CHECK_EQ(destPack.child("shared.txt").readText().value(), std::string("NEW"));
        CHECK_EQ(destPack.child("added.txt").readText().value(), std::string("ADDED"));
        CHECK_EQ(destPack.child("sub").child("deep.txt").readText().value(), std::string("DEEP"));
    }

    // 4. ConflictPolicy::Overwrite replaces destination directory completely (existing_only.txt removed!)
    {
        auto destBase = setupDest("dest_overwrite");
        TransferOptions opts;
        opts.conflictPolicy = ConflictPolicy::Overwrite;
        CHECK(fs.copyItem(srcPack.uri(), destBase.uri(), opts).ok());

        auto destPack = destBase.child("pack");
        CHECK(!destPack.child("existing_only.txt").exists().value());
        CHECK_EQ(destPack.child("shared.txt").readText().value(), std::string("NEW"));
        CHECK_EQ(destPack.child("added.txt").readText().value(), std::string("ADDED"));
        CHECK_EQ(destPack.child("sub").child("deep.txt").readText().value(), std::string("DEEP"));
    }
}

KITFS_TEST(SelfAndSubdirectoryPasteProtection) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);
    auto a = root.child("a");
    auto b = a.child("b");
    CHECK(b.mkdir(true).ok());

    // Copying directory a into a/b must fail with InvalidOperation
    auto res = fs.copyItem(a.uri(), b.uri());
    CHECK(!res.ok());
    CHECK(res.error().code == ErrorCode::InvalidOperation);

    // Copying file onto itself must fail cleanly without truncating it
    auto f = a.child("rom.nes");
    CHECK(f.writeText("NESDATA").ok());
    TransferOptions overwriteOpts;
    overwriteOpts.conflictPolicy = ConflictPolicy::Overwrite;
    auto selfCopy = fs.copyItem(f.uri(), a.uri(), overwriteOpts);
    CHECK(!selfCopy.ok());
    CHECK_EQ(f.readText().value(), std::string("NESDATA"));
}

KITFS_TEST(CutMoveMultiFileAndMergeMove) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);

    auto src = root.child("src");
    auto dst = root.child("dst");
    CHECK(src.mkdir().ok());
    CHECK(dst.mkdir().ok());

    auto f1 = src.child("a.rom");
    auto f2 = src.child("b.rom");
    CHECK(f1.writeText("AAA").ok());
    CHECK(f2.writeText("BBB").ok());

    CHECK(fs.moveItems({ f1.uri(), f2.uri() }, dst.uri()).ok());
    CHECK(!f1.exists().value());
    CHECK(!f2.exists().value());
    CHECK_EQ(dst.child("a.rom").readText().value(), std::string("AAA"));
    CHECK_EQ(dst.child("b.rom").readText().value(), std::string("BBB"));
}

KITFS_TEST(CreateZipRoundTripUnicodeEmptyDirectoriesCancellationAndNoOverwrite) {
    TempDir tmp;
    FileSystem fs;
    const auto root = fs.localResource(tmp.root);
    const auto source = root.child("Здравей");
    CHECK(source.mkdir().ok());
    CHECK(source.child("empty").mkdir().ok());
    const std::string payload(200000, 'A');
    CHECK(source.child("κόσμε.txt").writeText(payload).ok());
    CHECK(source.child("zero.txt").writeText("").ok());
    const auto archive = root.child("created.zip");
    const auto created = createZipArchive(fs, {source.uri()}, archive.uri());
    CHECK(created.ok());
    CHECK_EQ(created->files, static_cast<std::uint64_t>(2));
    CHECK(archive.stat()->size < payload.size() / 4);
    const auto listed = archive.listArchiveEntries();
    CHECK(listed.ok());
    CHECK_EQ(listed->size(), static_cast<std::size_t>(4));
    const auto destination = root.child("unpacked");
    CHECK(destination.mkdir().ok());
    CHECK(archive.extractTo(destination).ok());
    CHECK_EQ(destination.child("Здравей").child("κόσμε.txt").readText().value(), payload);
    CHECK(destination.child("Здравей").child("empty").isDirectory().value());
    const auto existing = root.child("existing.zip");
    CHECK(existing.writeText("KEEP").ok());
    const auto collision = createZipArchive(fs, {source.uri()}, existing.uri());
    CHECK(!collision && collision.error().code == ErrorCode::AlreadyExists);
    CHECK_EQ(existing.readText().value(), std::string("KEEP"));
    ArchiveCreateOptions cancel;
    cancel.onProgress = [](const ArchiveExtractProgress& progress) { return progress.bytesCompleted == 0; };
    const auto partial = root.child("cancelled.zip");
    const auto cancelled = createZipArchive(fs, {source.uri()}, partial.uri(), cancel);
    CHECK(!cancelled && cancelled.error().code == ErrorCode::Cancelled);
    CHECK(!partial.exists().value());
}

KITFS_TEST(ZipExtractHereAutoSubfolderCp1251AndZipSlipSafety) {
    TempDir tmp;
    FileSystem fs(TextEncoding::Cp1251);
    auto root = fs.localResource(tmp.root);

    CHECK(isSupportedArchiveName("game.zip"));
    CHECK(isSupportedArchiveName("Movie.RAR"));
    CHECK(!isSupportedArchiveName("notes.txt"));
    CHECK_EQ(archiveStemName("MyPack.part01.rar"), std::string("MyPack"));
    CHECK_EQ(archiveStemName("backup.zip"), std::string("backup"));

    // 1. Loose multi-file ZIP (Store + Deflate + Zip-Slip entry that MUST be ignored!)
    const std::string deflatePayload =
        "Repeated text for real zlib DEFLATE decompression verification! "
        "Repeated text for real zlib DEFLATE decompression verification! "
        "Repeated text for real zlib DEFLATE decompression verification!";
    const auto looseZipBytes = buildTestZip({
        { "hello.txt", "Stored Hello!", false, true, false },
        { "docs/readme.md", deflatePayload, true, true, false },
        { "../../escaped.txt", "SHOULD_NEVER_EXIST", false, true, false },
    });
    auto looseZip = root.child("loose_pack.zip");
    CHECK(looseZip.writeAll(looseZipBytes).ok());
    CHECK(looseZip.isArchive());

    auto looseList = looseZip.listArchiveEntries();
    CHECK(looseList.ok());
    CHECK_EQ(looseList->size(), static_cast<std::size_t>(2)); // escaped.txt rejected by sanitizer!
    CHECK(!detectSingleTopLevelFolder(*looseList).has_value());

    // Extract Here -> puts hello.txt and docs/readme.md directly in destHere/
    auto destHere = root.child("out_here");
    CHECK(destHere.mkdir().ok());
    ArchiveExtractOptions hereOpts;
    hereOpts.mode = ExtractMode::Here;
    auto hereRes = looseZip.extractTo(destHere, hereOpts);
    CHECK(hereRes.ok());
    CHECK(!hereRes->createdSubfolder);
    CHECK_EQ(hereRes->extractedFiles, static_cast<std::uint64_t>(2));
    CHECK_EQ(destHere.child("hello.txt").readText().value(), std::string("Stored Hello!"));
    CHECK_EQ(destHere.child("docs").child("readme.md").readText().value(), deflatePayload);
    CHECK(!std::filesystem::exists(tmp.root / "escaped.txt"));

    // Extract AutoSubfolder -> creates loose_pack/ because archive has multiple loose roots!
    auto destAuto = root.child("out_auto_loose");
    CHECK(destAuto.mkdir().ok());
    ArchiveExtractOptions autoOpts;
    autoOpts.mode = ExtractMode::AutoSubfolder;
    auto autoRes = looseZip.extractTo(destAuto, autoOpts);
    CHECK(autoRes.ok());
    CHECK(autoRes->createdSubfolder);
    CHECK_EQ(autoRes->subfolderName, std::string("loose_pack"));
    CHECK_EQ(destAuto.child("loose_pack").child("hello.txt").readText().value(), std::string("Stored Hello!"));
    CHECK_EQ(destAuto.child("loose_pack").child("docs").child("readme.md").readText().value(), deflatePayload);

    // 2. Single top-level folder ZIP + macOS metadata noise (__MACOSX & .DS_Store)
    const auto singleZipBytes = buildTestZip({
        { "MyAlbum/", "", false, true, true },
        { "MyAlbum/track1.txt", "Track One", true, true, false },
        { "MyAlbum/cover.txt", "Cover Art", false, true, false },
        { "__MACOSX/._MyAlbum", "appledouble", false, true, false },
        { ".DS_Store", "finder", false, true, false },
    });
    auto singleZip = root.child("album_archive.zip");
    CHECK(singleZip.writeAll(singleZipBytes).ok());
    auto singleEntries = singleZip.listArchiveEntries();
    CHECK(singleEntries.ok());
    const auto detectedTop = detectSingleTopLevelFolder(*singleEntries);
    CHECK(detectedTop.has_value());
    CHECK_EQ(*detectedTop, std::string("MyAlbum"));

    auto destSingle = root.child("out_auto_single");
    CHECK(destSingle.mkdir().ok());
    auto singleRes = singleZip.extractTo(destSingle, autoOpts);
    CHECK(singleRes.ok());
    CHECK(!singleRes->createdSubfolder); // Did NOT double-nest album_archive/MyAlbum!
    CHECK_EQ(singleRes->subfolderName, std::string("MyAlbum"));
    CHECK_EQ(destSingle.child("MyAlbum").child("track1.txt").readText().value(), std::string("Track One"));
    CHECK(!destSingle.child("album_archive").exists().value());

    // 3. Legacy CP1251 Cyrillic filename inside ZIP (UTF-8 flag clear -> decoded using CP1251!)
    // "Привет.txt" in CP1251: CF F0 E8 E2 E5 F2
    const std::string cpName = "\xCF\xF0\xE8\xE2\xE5\xF2.txt";
    const auto cpZipBytes = buildTestZip({
        { cpName, "Cyrillic ZIP content", true, false, false },
    });
    auto cpZip = root.child("cyrillic.zip");
    CHECK(cpZip.writeAll(cpZipBytes).ok());
    auto cpEntries = cpZip.listArchiveEntries(TextEncoding::Cp1251);
    CHECK(cpEntries.ok());
    CHECK_EQ(cpEntries->size(), static_cast<std::size_t>(1));
    CHECK_EQ((*cpEntries)[0].path, std::string("Привет.txt"));

    auto destCp = root.child("out_cp1251");
    CHECK(destCp.mkdir().ok());
    CHECK(cpZip.extractTo(destCp, hereOpts).ok());
    CHECK_EQ(destCp.child("Привет.txt").readText().value(), std::string("Cyrillic ZIP content"));
}

KITFS_TEST(TruncatedRar5FileHeaderIsNotAnEmptyListing) {
    TempDir tmp;
    FileSystem fs;
    auto file = fs.localResource(tmp.root / "truncated.rar");
    // A complete RAR5 block containing only the file block type and flags.
    const std::vector<std::uint8_t> bytes {
        0x52, 0x61, 0x72, 0x21, 0x1a, 0x07, 0x01, 0x00,
        0, 0, 0, 0, 2, 2, 0
    };
    CHECK(file.writeAll(bytes));
    const auto entries = file.listArchiveEntries();
    CHECK(!entries && entries.error().code == ErrorCode::InvalidArgument);
}

KITFS_TEST(Rar5AndRar4ListingExtractHereAndAutoSubfolder) {
    TempDir tmp;
    FileSystem fs;
    auto root = fs.localResource(tmp.root);

    // 1. RAR5 loose multi-file archive named "release.part1.rar"
    const auto rar5LooseBytes = buildTestRar5({
        { "notes.txt", "RAR5 Notes", false, true, false },
        { "sub/info.txt", "RAR5 Nested Info", false, true, false },
    });
    auto rar5Loose = root.child("release.part1.rar");
    CHECK(rar5Loose.writeAll(rar5LooseBytes).ok());
    CHECK(rar5Loose.isArchive());

    auto list5 = rar5Loose.listArchiveEntries();
    CHECK(list5.ok());
    CHECK_EQ(list5->size(), static_cast<std::size_t>(2));
    CHECK(!detectSingleTopLevelFolder(*list5).has_value());

    auto out5Auto = root.child("out_rar5_auto");
    CHECK(out5Auto.mkdir().ok());
    ArchiveExtractOptions autoOpts;
    autoOpts.mode = ExtractMode::AutoSubfolder;
    auto res5Auto = rar5Loose.extractTo(out5Auto, autoOpts);
    CHECK(res5Auto.ok());
    CHECK(res5Auto->createdSubfolder);
    CHECK_EQ(res5Auto->subfolderName, std::string("release"));
    CHECK_EQ(out5Auto.child("release").child("notes.txt").readText().value(), std::string("RAR5 Notes"));
    CHECK_EQ(out5Auto.child("release").child("sub").child("info.txt").readText().value(), std::string("RAR5 Nested Info"));

    // 2. RAR5 single top-level folder archive -> AutoSubfolder avoids double-nesting!
    const auto rar5SingleBytes = buildTestRar5({
        { "BundleRoot", "", false, true, true },
        { "BundleRoot/data.txt", "RAR5 Single Folder", false, true, false },
    });
    auto rar5Single = root.child("bundle.rar");
    CHECK(rar5Single.writeAll(rar5SingleBytes).ok());
    auto out5Single = root.child("out_rar5_single");
    CHECK(out5Single.mkdir().ok());
    auto res5Single = rar5Single.extractTo(out5Single, autoOpts);
    CHECK(res5Single.ok());
    CHECK(!res5Single->createdSubfolder);
    CHECK_EQ(res5Single->subfolderName, std::string("BundleRoot"));
    CHECK_EQ(out5Single.child("BundleRoot").child("data.txt").readText().value(), std::string("RAR5 Single Folder"));
    CHECK(!out5Single.child("bundle").exists().value());

    // 3. RAR4 archive -> Extract Here
    const auto rar4Bytes = buildTestRar4({
        { "legacy.txt", "Hello RAR4!", false, true, false },
    });
    auto rar4File = root.child("legacy_v4.rar");
    CHECK(rar4File.writeAll(rar4Bytes).ok());
    auto list4 = rar4File.listArchiveEntries();
    CHECK(list4.ok());
    CHECK_EQ(list4->size(), static_cast<std::size_t>(1));

    auto out4 = root.child("out_rar4");
    CHECK(out4.mkdir().ok());
    ArchiveExtractOptions hereOpts;
    hereOpts.mode = ExtractMode::Here;
    auto res4 = rar4File.extractTo(out4, hereOpts);
    CHECK(res4.ok());
    CHECK_EQ(out4.child("legacy.txt").readText().value(), std::string("Hello RAR4!"));
}

int main() {
    return kitfs::test::runAll();
}
