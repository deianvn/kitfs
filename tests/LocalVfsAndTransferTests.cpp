#include "TestHarness.hpp"

#include "kitfs/kitfs.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>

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

int main() {
    return kitfs::test::runAll();
}
