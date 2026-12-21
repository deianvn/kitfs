#include "kitfs/Archive.hpp"
#include "kitfs/FileSystem.hpp"

#include <zlib.h>

#if defined(KITFS_HAS_LIBARCHIVE) && KITFS_HAS_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <unordered_set>

namespace kitfs {

    namespace {

        std::string toLowerAscii(std::string_view sv) {
            std::string out(sv);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        std::uint16_t readU16Le(const std::uint8_t* p) noexcept {
            return static_cast<std::uint16_t>(p[0]) |
                   (static_cast<std::uint16_t>(p[1]) << 8);
        }

        std::uint32_t readU32Le(const std::uint8_t* p) noexcept {
            return static_cast<std::uint32_t>(p[0]) |
                   (static_cast<std::uint32_t>(p[1]) << 8) |
                   (static_cast<std::uint32_t>(p[2]) << 16) |
                   (static_cast<std::uint32_t>(p[3]) << 24);
        }

        std::uint64_t readU64Le(const std::uint8_t* p) noexcept {
            return static_cast<std::uint64_t>(readU32Le(p)) |
                   (static_cast<std::uint64_t>(readU32Le(p + 4)) << 32);
        }

        // Normalizes archive path separators and rejects Zip-Slip traversal ("..", absolute paths, drives).
        std::optional<std::string> sanitizeArchivePath(std::string_view raw, bool& outEndedWithSlash) {
            outEndedWithSlash = false;
            std::string s(raw);
            std::replace(s.begin(), s.end(), '\\', '/');
            while (!s.empty() && s.front() == '/') {
                s.erase(s.begin());
            }
            if (!s.empty() && s.back() == '/') {
                outEndedWithSlash = true;
                while (!s.empty() && s.back() == '/') {
                    s.pop_back();
                }
            }
            if (s.empty()) {
                return std::nullopt;
            }
            // Reject Windows drive prefix like "C:/..."
            if (s.size() >= 2 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':') {
                return std::nullopt;
            }

            std::vector<std::string> segments;
            std::size_t pos = 0;
            while (pos <= s.size()) {
                const auto slash = s.find('/', pos);
                const std::string_view seg = (slash == std::string_view::npos)
                    ? std::string_view(s).substr(pos)
                    : std::string_view(s).substr(pos, slash - pos);
                if (seg == "..") {
                    return std::nullopt; // Zip Slip rejected!
                }
                if (!seg.empty() && seg != ".") {
                    segments.emplace_back(seg);
                }
                if (slash == std::string_view::npos) break;
                pos = slash + 1;
            }
            if (segments.empty()) {
                return std::nullopt;
            }

            std::string normalized;
            for (std::size_t i = 0; i < segments.size(); ++i) {
                if (i > 0) normalized.push_back('/');
                normalized += segments[i];
            }
            return normalized;
        }

        bool isJunkMetadataEntry(std::string_view normalizedPath) noexcept {
            if (normalizedPath == "__MACOSX" || normalizedPath.rfind("__MACOSX/", 0) == 0) {
                return true;
            }
            const auto slash = normalizedPath.rfind('/');
            const std::string_view base = (slash == std::string_view::npos)
                ? normalizedPath
                : normalizedPath.substr(slash + 1);
            if (base == ".DS_Store" || base == "Thumbs.db" || base.rfind("._", 0) == 0) {
                return true;
            }
            return false;
        }

        Uri appendRelativeUriPath(const Uri& baseDir, std::string_view relPath) {
            Uri cur = baseDir;
            std::size_t pos = 0;
            while (pos < relPath.size()) {
                const auto slash = relPath.find('/', pos);
                const std::string_view seg = (slash == std::string_view::npos)
                    ? relPath.substr(pos)
                    : relPath.substr(pos, slash - pos);
                if (!seg.empty()) {
                    cur = cur.child(seg);
                }
                if (slash == std::string_view::npos) break;
                pos = slash + 1;
            }
            return cur;
        }

        // Unified destination writer supporting both fast local filesystem and remote KitFS destinations.
        class DestinationWriter {
        public:
            DestinationWriter(FileSystem& fs, const Uri& destDir)
                : fileSystem(fs), destUri(destDir), localRoot(destDir.toLocalPath()) {}

            Result<void> ensureRoot() {
                if (localRoot.has_value()) {
                    std::error_code ec;
                    std::filesystem::create_directories(*localRoot, ec);
                    if (ec) {
                        return Error::make(ErrorCode::IoError, "Could not create destination folder: " + ec.message());
                    }
                    return Result<void>::success();
                }
                return fileSystem.mkdir(destUri, true);
            }

            Result<void> makeDirectory(std::string_view relPath) {
                if (localRoot.has_value()) {
                    std::error_code ec;
                    std::filesystem::create_directories(*localRoot / std::filesystem::path(relPath), ec);
                    if (ec) {
                        return Error::make(ErrorCode::IoError, "Failed to create folder: " + ec.message());
                    }
                    return Result<void>::success();
                }
                return fileSystem.mkdir(appendRelativeUriPath(destUri, relPath), true);
            }

            struct FileSink {
                std::ofstream localOut;
                std::unique_ptr<OutputStream> remoteOut;

                Result<void> write(const std::uint8_t* data, std::size_t len) {
                    if (len == 0) return Result<void>::success();
                    if (remoteOut) {
                        return remoteOut->writeAll(std::span<const std::uint8_t>(data, len));
                    }
                    localOut.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
                    if (!localOut) {
                        return Error::make(ErrorCode::IoError, "Failed writing extracted file");
                    }
                    return Result<void>::success();
                }

                Result<void> close() {
                    if (remoteOut) {
                        return remoteOut->close();
                    }
                    localOut.flush();
                    if (!localOut) {
                        return Error::make(ErrorCode::IoError, "Failed flushing extracted file");
                    }
                    localOut.close();
                    return Result<void>::success();
                }
            };

            Result<FileSink> createFile(std::string_view relPath) {
                FileSink sink;
                if (localRoot.has_value()) {
                    const auto fullPath = *localRoot / std::filesystem::path(relPath);
                    std::error_code ec;
                    if (fullPath.has_parent_path()) {
                        std::filesystem::create_directories(fullPath.parent_path(), ec);
                        if (ec) {
                            return Error::make(ErrorCode::IoError, "Failed creating parent folder: " + ec.message());
                        }
                    }
                    sink.localOut.open(fullPath, std::ios::binary | std::ios::trunc);
                    if (!sink.localOut) {
                        return Error::make(ErrorCode::IoError, "Could not create extracted file: " + fullPath.string());
                    }
                    return sink;
                }

                const auto slash = relPath.rfind('/');
                if (slash != std::string_view::npos) {
                    const std::string_view parentRel = relPath.substr(0, slash);
                    if (createdRemoteDirs.find(std::string(parentRel)) == createdRemoteDirs.end()) {
                        auto mk = fileSystem.mkdir(appendRelativeUriPath(destUri, parentRel), true);
                        if (!mk) return mk.error();
                        createdRemoteDirs.insert(std::string(parentRel));
                    }
                }
                auto outRes = fileSystem.openWrite(appendRelativeUriPath(destUri, relPath), WriteMode::Truncate);
                if (!outRes) return outRes.error();
                sink.remoteOut = std::move(*outRes);
                return sink;
            }

            const std::optional<std::filesystem::path>& localRootPath() const noexcept { return localRoot; }

        private:
            FileSystem& fileSystem;
            Uri destUri;
            std::optional<std::filesystem::path> localRoot;
            std::unordered_set<std::string> createdRemoteDirs;
        };

        // =========================================================================
        // Built-in In-Process ZIP Parser & Streaming Extractor (ZIP32/ZIP64 + zlib)
        // =========================================================================
        struct ZipParsedEntry {
            ArchiveEntryInfo info;
            std::uint16_t method { 0 };
            std::uint16_t flags { 0 };
            std::uint32_t expectedCrc { 0 };
            std::uint64_t localHeaderOffset { 0 };
        };

        Result<std::vector<ZipParsedEntry>> parseZipCentralDirectory(
            const std::filesystem::path& zipPath,
            TextEncoding fallbackEncoding
        ) {
            std::ifstream ifs(zipPath, std::ios::binary | std::ios::ate);
            if (!ifs) {
                return Error::make(ErrorCode::IoError, "Could not open ZIP archive");
            }
            const auto endPos = ifs.tellg();
            if (endPos < 22) {
                return Error::make(ErrorCode::InvalidArgument, "File is too small to be a valid ZIP archive");
            }
            const std::uint64_t fileSize = static_cast<std::uint64_t>(endPos);
            const std::uint64_t tailSize = std::min<std::uint64_t>(fileSize, 65557u);
            const std::uint64_t tailStart = fileSize - tailSize;

            std::vector<std::uint8_t> tail(static_cast<std::size_t>(tailSize));
            ifs.seekg(static_cast<std::streamoff>(tailStart), std::ios::beg);
            ifs.read(reinterpret_cast<char*>(tail.data()), static_cast<std::streamsize>(tail.size()));
            if (!ifs) {
                return Error::make(ErrorCode::IoError, "Failed reading ZIP footer");
            }

            // Find End of Central Directory signature 0x06054b50 scanning backward
            std::optional<std::size_t> eocdRel;
            for (std::size_t i = tail.size() - 22; ; --i) {
                if (readU32Le(tail.data() + i) == 0x06054b50u) {
                    const std::uint16_t commentLen = readU16Le(tail.data() + i + 20);
                    if (i + 22 + commentLen == tail.size()) {
                        eocdRel = i;
                        break;
                    }
                }
                if (i == 0) break;
            }
            if (!eocdRel.has_value()) {
                return Error::make(ErrorCode::InvalidArgument, "ZIP End-of-Central-Directory record not found");
            }

            const std::uint8_t* eocd = tail.data() + *eocdRel;
            std::uint64_t cdEntries = readU16Le(eocd + 10);
            std::uint64_t cdSize = readU32Le(eocd + 12);
            std::uint64_t cdOffset = readU32Le(eocd + 16);

            // Check ZIP64 EOCD Locator (20 bytes immediately before EOCD)
            const std::uint64_t eocdAbs = tailStart + *eocdRel;
            if (eocdAbs >= 20 && *eocdRel >= 20) {
                const std::uint8_t* loc = eocd - 20;
                if (readU32Le(loc) == 0x07064b50u) {
                    const std::uint64_t z64Off = readU64Le(loc + 8);
                    if (z64Off + 56 <= fileSize) {
                        std::uint8_t z64[56] {};
                        ifs.seekg(static_cast<std::streamoff>(z64Off), std::ios::beg);
                        ifs.read(reinterpret_cast<char*>(z64), sizeof(z64));
                        if (ifs && readU32Le(z64) == 0x06064b50u) {
                            cdEntries = readU64Le(z64 + 32);
                            cdSize = readU64Le(z64 + 40);
                            cdOffset = readU64Le(z64 + 48);
                        }
                    }
                }
            }

            if (cdOffset + cdSize > fileSize || cdSize > 256ULL * 1024 * 1024) {
                return Error::make(ErrorCode::InvalidArgument, "ZIP Central Directory bounds are invalid");
            }

            std::vector<std::uint8_t> cd(static_cast<std::size_t>(cdSize));
            ifs.seekg(static_cast<std::streamoff>(cdOffset), std::ios::beg);
            ifs.read(reinterpret_cast<char*>(cd.data()), static_cast<std::streamsize>(cd.size()));
            if (!ifs) {
                return Error::make(ErrorCode::IoError, "Failed reading ZIP Central Directory");
            }

            std::vector<ZipParsedEntry> entries;
            entries.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(cdEntries, 65536u)));

            std::size_t pos = 0;
            while (pos + 46 <= cd.size()) {
                const std::uint8_t* h = cd.data() + pos;
                if (readU32Le(h) != 0x02014b50u) {
                    break;
                }
                const std::uint16_t flags = readU16Le(h + 8);
                const std::uint16_t method = readU16Le(h + 10);
                const std::uint32_t crc = readU32Le(h + 16);
                std::uint64_t compSize = readU32Le(h + 20);
                std::uint64_t uncompSize = readU32Le(h + 24);
                const std::uint16_t nameLen = readU16Le(h + 28);
                const std::uint16_t extraLen = readU16Le(h + 30);
                const std::uint16_t commentLen = readU16Le(h + 32);
                const std::uint32_t extAttr = readU32Le(h + 38);
                std::uint64_t localOff = readU32Le(h + 42);

                const std::size_t nextPos = pos + 46u + nameLen + extraLen + commentLen;
                if (nextPos > cd.size()) {
                    return Error::make(ErrorCode::InvalidArgument, "Truncated ZIP Central Directory entry");
                }

                // Parse ZIP64 extra field if needed
                const std::uint8_t* extra = h + 46 + nameLen;
                std::size_t epos = 0;
                while (epos + 4 <= extraLen) {
                    const std::uint16_t tag = readU16Le(extra + epos);
                    const std::uint16_t sz = readU16Le(extra + epos + 2);
                    epos += 4;
                    if (epos + sz > extraLen) break;
                    if (tag == 0x0001u) {
                        std::size_t zpos = epos;
                        if (uncompSize == 0xFFFFFFFFu && zpos + 8 <= epos + sz) {
                            uncompSize = readU64Le(extra + zpos);
                            zpos += 8;
                        }
                        if (compSize == 0xFFFFFFFFu && zpos + 8 <= epos + sz) {
                            compSize = readU64Le(extra + zpos);
                            zpos += 8;
                        }
                        if (localOff == 0xFFFFFFFFu && zpos + 8 <= epos + sz) {
                            localOff = readU64Le(extra + zpos);
                        }
                    }
                    epos += sz;
                }

                const std::string_view rawName(reinterpret_cast<const char*>(h + 46), nameLen);
                const std::string decodedName = (flags & 0x0800u)
                    ? std::string(rawName)
                    : decodeFilenameToUtf8(rawName, fallbackEncoding);

                bool endedSlash = false;
                auto safePath = sanitizeArchivePath(decodedName, endedSlash);
                if (safePath.has_value()) {
                    const bool isDirAttr = ((extAttr & 0x10u) != 0) || (((extAttr >> 16) & 0xF000u) == 0x4000u);
                    ZipParsedEntry item;
                    item.info.path = std::move(*safePath);
                    item.info.uncompressedSize = uncompSize;
                    item.info.compressedSize = compSize;
                    item.info.isDirectory = endedSlash || (isDirAttr && uncompSize == 0);
                    item.info.isEncrypted = (flags & 0x0001u) != 0;
                    item.method = method;
                    item.flags = flags;
                    item.expectedCrc = crc;
                    item.localHeaderOffset = localOff;
                    entries.push_back(std::move(item));
                }

                pos = nextPos;
            }
            return entries;
        }

        Result<ArchiveExtractResult> extractZipLocalFile(
            const std::filesystem::path& zipPath,
            const std::vector<ZipParsedEntry>& entries,
            FileSystem& fs,
            const Uri& outputDir,
            bool createdSubfolder,
            const std::string& subfolderName,
            const ArchiveExtractOptions& options
        ) {
            std::ifstream ifs(zipPath, std::ios::binary);
            if (!ifs) {
                return Error::make(ErrorCode::IoError, "Could not open ZIP archive for extraction");
            }

            DestinationWriter writer(fs, outputDir);
            if (auto r = writer.ensureRoot(); !r) {
                return r.error();
            }

            std::uint64_t totalBytes = 0;
            for (const auto& e : entries) {
                if (!e.info.isDirectory) totalBytes += e.info.uncompressedSize;
            }

            ArchiveExtractResult result;
            result.outputDirectory = outputDir;
            result.createdSubfolder = createdSubfolder;
            result.subfolderName = subfolderName;

            ArchiveExtractProgress prog;
            prog.totalEntries = entries.size();
            prog.totalBytes = totalBytes;

            constexpr std::size_t kChunk = 65536u;
            std::vector<std::uint8_t> inBuf(kChunk);
            std::vector<std::uint8_t> outBuf(kChunk);

            for (const auto& e : entries) {
                prog.currentEntry = e.info.path;
                if (options.onProgress && !options.onProgress(prog)) {
                    return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                }

                if (e.info.isDirectory) {
                    if (auto mk = writer.makeDirectory(e.info.path); !mk) {
                        return mk.error();
                    }
                    ++result.extractedDirectories;
                    ++prog.entriesCompleted;
                    continue;
                }

                if (e.info.isEncrypted) {
                    return Error::make(
                        ErrorCode::UnsupportedOperation,
                        "Encrypted ZIP archives are not supported (" + e.info.path + ")"
                    );
                }
                if (e.method != 0 && e.method != 8) {
                    return Error::make(
                        ErrorCode::UnsupportedOperation,
                        "Unsupported ZIP compression method " + std::to_string(e.method) + " for " + e.info.path
                    );
                }

                // Read Local File Header to locate compressed payload start
                ifs.clear();
                ifs.seekg(static_cast<std::streamoff>(e.localHeaderOffset), std::ios::beg);
                std::uint8_t lfh[30] {};
                ifs.read(reinterpret_cast<char*>(lfh), sizeof(lfh));
                if (!ifs || readU32Le(lfh) != 0x04034b50u) {
                    return Error::make(ErrorCode::InvalidArgument, "Invalid ZIP local file header for " + e.info.path);
                }
                const std::uint16_t localNameLen = readU16Le(lfh + 26);
                const std::uint16_t localExtraLen = readU16Le(lfh + 28);
                ifs.seekg(static_cast<std::streamoff>(localNameLen + localExtraLen), std::ios::cur);
                if (!ifs) {
                    return Error::make(ErrorCode::IoError, "Failed seeking to ZIP payload for " + e.info.path);
                }

                auto sinkRes = writer.createFile(e.info.path);
                if (!sinkRes) return sinkRes.error();
                auto sink = std::move(*sinkRes);

                uLong runningCrc = crc32(0L, Z_NULL, 0);
                std::uint64_t remainingComp = e.info.compressedSize;
                std::uint64_t writtenFileBytes = 0;

                if (e.method == 0) {
                    // Store (uncompressed)
                    while (remainingComp > 0) {
                        const std::size_t toRead = static_cast<std::size_t>(std::min<std::uint64_t>(remainingComp, inBuf.size()));
                        ifs.read(reinterpret_cast<char*>(inBuf.data()), static_cast<std::streamsize>(toRead));
                        const auto got = static_cast<std::size_t>(ifs.gcount());
                        if (got == 0) {
                            return Error::make(ErrorCode::IoError, "Unexpected EOF in ZIP entry " + e.info.path);
                        }
                        if (auto w = sink.write(inBuf.data(), got); !w) return w.error();
                        runningCrc = crc32(runningCrc, inBuf.data(), static_cast<uInt>(got));
                        remainingComp -= got;
                        writtenFileBytes += got;
                        prog.bytesCompleted += got;
                        if (options.onProgress && !options.onProgress(prog)) {
                            return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                        }
                    }
                } else {
                    // Deflate via zlib raw stream (-MAX_WBITS)
                    z_stream zs {};
                    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
                        return Error::make(ErrorCode::IoError, "Failed initializing zlib inflater");
                    }
                    struct ZGuard {
                        z_stream* s;
                        ~ZGuard() { inflateEnd(s); }
                    } zguard { &zs };

                    int zret = Z_OK;
                    while (zret != Z_STREAM_END) {
                        if (zs.avail_in == 0) {
                            if (remainingComp == 0) {
                                break;
                            }
                            const std::size_t toRead = static_cast<std::size_t>(std::min<std::uint64_t>(remainingComp, inBuf.size()));
                            ifs.read(reinterpret_cast<char*>(inBuf.data()), static_cast<std::streamsize>(toRead));
                            const auto got = static_cast<std::size_t>(ifs.gcount());
                            if (got == 0) {
                                return Error::make(ErrorCode::IoError, "Unexpected EOF in deflated ZIP entry " + e.info.path);
                            }
                            remainingComp -= got;
                            zs.next_in = inBuf.data();
                            zs.avail_in = static_cast<uInt>(got);
                        }

                        zs.next_out = outBuf.data();
                        zs.avail_out = static_cast<uInt>(outBuf.size());
                        zret = inflate(&zs, Z_NO_FLUSH);
                        if (zret != Z_OK && zret != Z_STREAM_END && zret != Z_BUF_ERROR) {
                            return Error::make(ErrorCode::IoError, "ZIP deflate stream corrupted in " + e.info.path);
                        }

                        const std::size_t produced = outBuf.size() - zs.avail_out;
                        if (produced > 0) {
                            if (auto w = sink.write(outBuf.data(), produced); !w) return w.error();
                            runningCrc = crc32(runningCrc, outBuf.data(), static_cast<uInt>(produced));
                            writtenFileBytes += produced;
                            prog.bytesCompleted += produced;
                            if (options.onProgress && !options.onProgress(prog)) {
                                return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                            }
                        }
                        if (zret == Z_BUF_ERROR && remainingComp == 0 && zs.avail_in == 0) {
                            break;
                        }
                    }
                }

                if (auto c = sink.close(); !c) return c.error();

                if ((e.expectedCrc != 0 || writtenFileBytes > 0) &&
                    static_cast<std::uint32_t>(runningCrc) != e.expectedCrc) {
                    return Error::make(ErrorCode::IoError, "CRC-32 mismatch while extracting " + e.info.path);
                }

                ++result.extractedFiles;
                result.extractedBytes += writtenFileBytes;
                ++prog.entriesCompleted;
            }

            if (options.onProgress) {
                prog.entriesCompleted = prog.totalEntries;
                prog.bytesCompleted = prog.totalBytes;
                (void)options.onProgress(prog);
            }
            return result;
        }

        // =========================================================================
        // In-Process RAR4 & RAR5 Header Parser (+ Store Extractor)
        // =========================================================================
        struct RarParsedEntry {
            ArchiveEntryInfo info;
            bool isStored { false };
            std::uint64_t dataOffset { 0 };
            bool hasCrc32 { false };
            std::uint32_t expectedCrc32 { 0 };
        };

        bool readRar5Vint(const std::uint8_t* data, std::size_t len, std::size_t& pos, std::uint64_t& out) noexcept {
            out = 0;
            unsigned shift = 0;
            for (int i = 0; i < 10 && pos < len; ++i) {
                const std::uint8_t b = data[pos++];
                out |= static_cast<std::uint64_t>(b & 0x7Fu) << shift;
                if ((b & 0x80u) == 0) {
                    return true;
                }
                shift += 7;
            }
            return false;
        }

        bool readFileVint(std::ifstream& ifs, std::uint64_t& out, std::size_t& bytesRead) {
            out = 0;
            bytesRead = 0;
            unsigned shift = 0;
            for (int i = 0; i < 10; ++i) {
                char ch = 0;
                if (!ifs.get(ch)) return false;
                const auto b = static_cast<std::uint8_t>(ch);
                ++bytesRead;
                out |= static_cast<std::uint64_t>(b & 0x7Fu) << shift;
                if ((b & 0x80u) == 0) return true;
                shift += 7;
            }
            return false;
        }

        Result<std::vector<RarParsedEntry>> parseRarHeaders(
            const std::filesystem::path& rarPath,
            TextEncoding fallbackEncoding
        ) {
            std::ifstream ifs(rarPath, std::ios::binary | std::ios::ate);
            if (!ifs) {
                return Error::make(ErrorCode::IoError, "Could not open RAR archive");
            }
            const auto endPos = ifs.tellg();
            if (endPos < 8) {
                return Error::make(ErrorCode::InvalidArgument, "File is too small to be a valid RAR archive");
            }
            const std::uint64_t fileSize = static_cast<std::uint64_t>(endPos);
            ifs.seekg(0, std::ios::beg);

            std::uint8_t sig[8] {};
            ifs.read(reinterpret_cast<char*>(sig), 8);
            if (!ifs) {
                return Error::make(ErrorCode::IoError, "Failed reading RAR signature");
            }

            static constexpr std::uint8_t kRar5Sig[8] = { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x01, 0x00 };
            static constexpr std::uint8_t kRar4Sig[7] = { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x00 };

            std::vector<RarParsedEntry> entries;

            if (std::memcmp(sig, kRar5Sig, 8) == 0) {
                // RAR 5.0 format
                std::uint64_t offset = 8;
                while (offset + 6 <= fileSize) {
                    ifs.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
                    std::uint8_t crcBytes[4] {};
                    if (!ifs.read(reinterpret_cast<char*>(crcBytes), 4)) break;
                    std::uint64_t hdrSize = 0;
                    std::size_t vintLen = 0;
                    if (!readFileVint(ifs, hdrSize, vintLen) || hdrSize == 0 || hdrSize > 16ULL * 1024 * 1024) {
                        break;
                    }
                    const std::uint64_t bodyStart = offset + 4 + vintLen;
                    if (bodyStart + hdrSize > fileSize) break;

                    std::vector<std::uint8_t> hdr(static_cast<std::size_t>(hdrSize));
                    if (!ifs.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdrSize))) {
                        break;
                    }

                    std::size_t p = 0;
                    std::uint64_t hdrType = 0;
                    std::uint64_t hdrFlags = 0;
                    if (!readRar5Vint(hdr.data(), hdr.size(), p, hdrType) ||
                        !readRar5Vint(hdr.data(), hdr.size(), p, hdrFlags)) {
                        break;
                    }
                    std::uint64_t extraSize = 0;
                    std::uint64_t dataSize = 0;
                    if (hdrFlags & 0x0001u) {
                        if (!readRar5Vint(hdr.data(), hdr.size(), p, extraSize)) break;
                    }
                    if (hdrFlags & 0x0002u) {
                        if (!readRar5Vint(hdr.data(), hdr.size(), p, dataSize)) break;
                    }

                    const std::uint64_t dataOffset = bodyStart + hdrSize;

                    if (hdrType == 4) {
                        // Archive encryption header
                        return Error::make(ErrorCode::UnsupportedOperation, "Header-encrypted RAR archives are not supported");
                    }
                    if (hdrType == 5) {
                        // End of archive
                        break;
                    }
                    if (hdrType == 2) {
                        // File header
                        std::uint64_t fileFlags = 0;
                        std::uint64_t unpSize = 0;
                        std::uint64_t attrs = 0;
                        std::uint64_t compInfo = 0;
                        std::uint64_t hostOs = 0;
                        std::uint64_t nameLen = 0;
                        if (readRar5Vint(hdr.data(), hdr.size(), p, fileFlags) &&
                            readRar5Vint(hdr.data(), hdr.size(), p, unpSize) &&
                            readRar5Vint(hdr.data(), hdr.size(), p, attrs)) {
                            if (fileFlags & 0x0002u) {
                                if (p + 4 <= hdr.size()) p += 4; // mtime
                            }
                            bool hasCrc = false;
                            std::uint32_t dataCrc = 0;
                            if (fileFlags & 0x0004u) {
                                if (p + 4 <= hdr.size()) {
                                    hasCrc = true;
                                    dataCrc = readU32Le(hdr.data() + p);
                                    p += 4;
                                }
                            }
                            if (readRar5Vint(hdr.data(), hdr.size(), p, compInfo) &&
                                readRar5Vint(hdr.data(), hdr.size(), p, hostOs) &&
                                readRar5Vint(hdr.data(), hdr.size(), p, nameLen) &&
                                p + nameLen <= hdr.size()) {
                                const std::string_view rawName(reinterpret_cast<const char*>(hdr.data() + p), static_cast<std::size_t>(nameLen));
                                const std::string decoded = decodeFilenameToUtf8(rawName, fallbackEncoding);
                                bool endedSlash = false;
                                if (auto safe = sanitizeArchivePath(decoded, endedSlash); safe.has_value()) {
                                    RarParsedEntry item;
                                    item.info.path = std::move(*safe);
                                    item.info.uncompressedSize = unpSize;
                                    item.info.compressedSize = dataSize;
                                    item.info.isDirectory = endedSlash || ((fileFlags & 0x0001u) != 0);
                                    // Compression method in bits 7..9 (0 = store)
                                    const std::uint64_t method = (compInfo >> 7) & 0x07u;
                                    item.isStored = (method == 0);
                                    item.dataOffset = dataOffset;
                                    item.hasCrc32 = hasCrc;
                                    item.expectedCrc32 = dataCrc;
                                    entries.push_back(std::move(item));
                                }
                            }
                        }
                    }

                    if (dataOffset + dataSize > fileSize) break;
                    offset = dataOffset + dataSize;
                }
                return entries;
            }

            if (std::memcmp(sig, kRar4Sig, 7) == 0) {
                // RAR 1.5 - 4.x format
                std::uint64_t offset = 7;
                while (offset + 7 <= fileSize) {
                    ifs.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
                    std::uint8_t base[7] {};
                    if (!ifs.read(reinterpret_cast<char*>(base), 7)) break;

                    const std::uint8_t headType = base[2];
                    const std::uint16_t headFlags = readU16Le(base + 3);
                    const std::uint16_t headSize = readU16Le(base + 5);
                    if (headSize < 7 || offset + headSize > fileSize) break;

                    std::uint64_t addSize = 0;
                    if (headType == 0x74u && headSize >= 32) {
                        std::vector<std::uint8_t> fh(headSize);
                        std::memcpy(fh.data(), base, 7);
                        if (!ifs.read(reinterpret_cast<char*>(fh.data() + 7), headSize - 7)) break;

                        std::uint64_t packSize = readU32Le(fh.data() + 7);
                        std::uint64_t unpSize = readU32Le(fh.data() + 11);
                        const std::uint32_t fileCrc = readU32Le(fh.data() + 16);
                        const std::uint8_t method = fh[25];
                        const std::uint16_t nameSize = readU16Le(fh.data() + 26);

                        std::size_t nameOff = 32;
                        if (headFlags & 0x0100u) { // LHD_LARGE (64-bit sizes)
                            if (nameOff + 8 <= fh.size()) {
                                packSize |= static_cast<std::uint64_t>(readU32Le(fh.data() + nameOff)) << 32;
                                unpSize |= static_cast<std::uint64_t>(readU32Le(fh.data() + nameOff + 4)) << 32;
                                nameOff += 8;
                            }
                        }
                        addSize = packSize;

                        if (nameOff + nameSize <= fh.size()) {
                            std::string_view rawName(reinterpret_cast<const char*>(fh.data() + nameOff), nameSize);
                            // RAR4 unicode filenames (LHD_UNICODE) put an OEM/ASCII part up to NUL
                            const auto nul = rawName.find('\0');
                            if (nul != std::string_view::npos) {
                                rawName = rawName.substr(0, nul);
                            }
                            const std::string decoded = decodeFilenameToUtf8(rawName, fallbackEncoding);
                            bool endedSlash = false;
                            if (auto safe = sanitizeArchivePath(decoded, endedSlash); safe.has_value()) {
                                RarParsedEntry item;
                                item.info.path = std::move(*safe);
                                item.info.uncompressedSize = unpSize;
                                item.info.compressedSize = packSize;
                                item.info.isDirectory = endedSlash || ((headFlags & 0x00E0u) == 0x00E0u);
                                item.info.isEncrypted = (headFlags & 0x0004u) != 0;
                                item.isStored = (method == 0x30u);
                                item.dataOffset = offset + headSize;
                                item.hasCrc32 = true;
                                item.expectedCrc32 = fileCrc;
                                entries.push_back(std::move(item));
                            }
                        }
                    } else if (headFlags & 0x8000u) {
                        if (headSize >= 11) {
                            std::uint8_t szBytes[4] {};
                            if (ifs.read(reinterpret_cast<char*>(szBytes), 4)) {
                                addSize = readU32Le(szBytes);
                            }
                        }
                    }

                    if (headType == 0x7Bu) break; // End of archive
                    offset += headSize + addSize;
                }
                return entries;
            }

            return Error::make(ErrorCode::InvalidArgument, "Not a valid RAR4 or RAR5 archive");
        }

        Result<ArchiveExtractResult> extractStoredRarInProcess(
            const std::filesystem::path& rarPath,
            const std::vector<RarParsedEntry>& entries,
            FileSystem& fs,
            const Uri& outputDir,
            bool createdSubfolder,
            const std::string& subfolderName,
            const ArchiveExtractOptions& options
        ) {
            std::ifstream ifs(rarPath, std::ios::binary);
            if (!ifs) {
                return Error::make(ErrorCode::IoError, "Could not open RAR archive for extraction");
            }

            DestinationWriter writer(fs, outputDir);
            if (auto r = writer.ensureRoot(); !r) return r.error();

            std::uint64_t totalBytes = 0;
            for (const auto& e : entries) {
                if (!e.info.isDirectory) totalBytes += e.info.uncompressedSize;
            }

            ArchiveExtractResult result;
            result.outputDirectory = outputDir;
            result.createdSubfolder = createdSubfolder;
            result.subfolderName = subfolderName;

            ArchiveExtractProgress prog;
            prog.totalEntries = entries.size();
            prog.totalBytes = totalBytes;

            std::vector<std::uint8_t> buf(65536u);
            for (const auto& e : entries) {
                prog.currentEntry = e.info.path;
                if (options.onProgress && !options.onProgress(prog)) {
                    return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                }
                if (e.info.isDirectory) {
                    if (auto mk = writer.makeDirectory(e.info.path); !mk) return mk.error();
                    ++result.extractedDirectories;
                    ++prog.entriesCompleted;
                    continue;
                }
                if (e.info.isEncrypted) {
                    return Error::make(ErrorCode::UnsupportedOperation, "Encrypted RAR entries are not supported");
                }

                auto sinkRes = writer.createFile(e.info.path);
                if (!sinkRes) return sinkRes.error();
                auto sink = std::move(*sinkRes);

                ifs.clear();
                ifs.seekg(static_cast<std::streamoff>(e.dataOffset), std::ios::beg);
                std::uint64_t remaining = e.info.compressedSize;
                uLong runningCrc = crc32(0L, Z_NULL, 0);
                while (remaining > 0) {
                    const std::size_t toRead = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, buf.size()));
                    ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(toRead));
                    const auto got = static_cast<std::size_t>(ifs.gcount());
                    if (got == 0) {
                        return Error::make(ErrorCode::IoError, "Unexpected EOF in RAR entry " + e.info.path);
                    }
                    if (auto w = sink.write(buf.data(), got); !w) return w.error();
                    runningCrc = crc32(runningCrc, buf.data(), static_cast<uInt>(got));
                    remaining -= got;
                    prog.bytesCompleted += got;
                    result.extractedBytes += got;
                    if (options.onProgress && !options.onProgress(prog)) {
                        return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                    }
                }
                if (auto c = sink.close(); !c) return c.error();

                if (e.hasCrc32 && static_cast<std::uint32_t>(runningCrc) != e.expectedCrc32) {
                    return Error::make(ErrorCode::IoError, "CRC-32 mismatch while extracting " + e.info.path);
                }

                ++result.extractedFiles;
                ++prog.entriesCompleted;
            }
            if (options.onProgress) {
                prog.entriesCompleted = prog.totalEntries;
                prog.bytesCompleted = prog.totalBytes;
                (void)options.onProgress(prog);
            }
            return result;
        }

#if defined(KITFS_HAS_LIBARCHIVE) && KITFS_HAS_LIBARCHIVE
        Result<ArchiveExtractResult> extractViaLibArchive(
            const std::filesystem::path& archivePath,
            FileSystem& fs,
            const Uri& outputDir,
            bool createdSubfolder,
            const std::string& subfolderName,
            TextEncoding fallbackEncoding,
            const ArchiveExtractOptions& options,
            std::uint64_t knownTotalEntries,
            std::uint64_t knownTotalBytes
        ) {
            struct archive* a = archive_read_new();
            archive_read_support_format_rar(a);
            archive_read_support_format_rar5(a);
            archive_read_support_format_zip(a);
            archive_read_support_filter_all(a);

            struct Guard {
                struct archive* ar;
                ~Guard() { archive_read_free(ar); }
            } guard { a };

            if (archive_read_open_filename(a, archivePath.c_str(), 65536) != ARCHIVE_OK) {
                return Error::make(ErrorCode::IoError, archive_error_string(a) ? archive_error_string(a) : "Failed opening archive");
            }

            DestinationWriter writer(fs, outputDir);
            if (auto r = writer.ensureRoot(); !r) return r.error();

            ArchiveExtractResult result;
            result.outputDirectory = outputDir;
            result.createdSubfolder = createdSubfolder;
            result.subfolderName = subfolderName;

            ArchiveExtractProgress prog;
            prog.totalEntries = knownTotalEntries;
            prog.totalBytes = knownTotalBytes;

            struct archive_entry* entry = nullptr;
            std::vector<std::uint8_t> buf(65536u);
            while (true) {
                const int r = archive_read_next_header(a, &entry);
                if (r == ARCHIVE_EOF) break;
                if (r != ARCHIVE_OK && r != ARCHIVE_WARN) {
                    return Error::make(ErrorCode::IoError, archive_error_string(a) ? archive_error_string(a) : "Failed reading archive header");
                }
                const char* rawName = archive_entry_pathname(entry);
                if (!rawName) continue;
                const std::string decoded = decodeFilenameToUtf8(rawName, fallbackEncoding);
                bool endedSlash = false;
                auto safe = sanitizeArchivePath(decoded, endedSlash);
                if (!safe.has_value()) continue;

                prog.currentEntry = *safe;
                if (options.onProgress && !options.onProgress(prog)) {
                    return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                }

                const bool isDir = endedSlash || (archive_entry_filetype(entry) == AE_IFDIR);
                if (isDir) {
                    if (auto mk = writer.makeDirectory(*safe); !mk) return mk.error();
                    ++result.extractedDirectories;
                    ++prog.entriesCompleted;
                    continue;
                }

                auto sinkRes = writer.createFile(*safe);
                if (!sinkRes) return sinkRes.error();
                auto sink = std::move(*sinkRes);

                while (true) {
                    const la_ssize_t n = archive_read_data(a, buf.data(), buf.size());
                    if (n < 0) {
                        return Error::make(ErrorCode::IoError, archive_error_string(a) ? archive_error_string(a) : "Failed decompressing archive entry");
                    }
                    if (n == 0) break;
                    if (auto w = sink.write(buf.data(), static_cast<std::size_t>(n)); !w) return w.error();
                    prog.bytesCompleted += static_cast<std::uint64_t>(n);
                    result.extractedBytes += static_cast<std::uint64_t>(n);
                    if (options.onProgress && !options.onProgress(prog)) {
                        return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                    }
                }
                if (auto c = sink.close(); !c) return c.error();
                ++result.extractedFiles;
                ++prog.entriesCompleted;
            }
            return result;
        }
#endif

#if !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_IPHONE) && !defined(__ANDROID__)
        int runCommandArgv(const std::vector<std::string>& argv) {
            if (argv.empty()) return -1;
            const pid_t pid = fork();
            if (pid < 0) return -1;
            if (pid == 0) {
                std::vector<char*> cargs;
                cargs.reserve(argv.size() + 1);
                for (const auto& s : argv) cargs.push_back(const_cast<char*>(s.c_str()));
                cargs.push_back(nullptr);
                // Silence child stdout/stderr
                if (FILE* devnull = std::fopen("/dev/null", "wb")) {
                    dup2(fileno(devnull), STDOUT_FILENO);
                    dup2(fileno(devnull), STDERR_FILENO);
                    std::fclose(devnull);
                }
                execvp(cargs[0], cargs.data());
                _exit(127);
            }
            int status = 0;
            while (waitpid(pid, &status, 0) < 0) {
                if (errno != EINTR) return -1;
            }
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        }

        std::string findDesktopRarExtractor() {
            static constexpr std::array<const char*, 5> kCandidates {
                "/usr/bin/bsdtar", "bsdtar", "unrar", "7zz", "7z"
            };
            for (const char* tool : kCandidates) {
                if (tool[0] == '/') {
                    if (access(tool, X_OK) == 0) return tool;
                } else {
                    if (const char* pathEnv = std::getenv("PATH")) {
                        std::string_view psv(pathEnv);
                        std::size_t pos = 0;
                        while (pos <= psv.size()) {
                            const auto colon = psv.find(':', pos);
                            const std::string_view dir = (colon == std::string_view::npos)
                                ? psv.substr(pos)
                                : psv.substr(pos, colon - pos);
                            if (!dir.empty()) {
                                const std::string full = std::string(dir) + "/" + tool;
                                if (access(full.c_str(), X_OK) == 0) return full;
                            }
                            if (colon == std::string_view::npos) break;
                            pos = colon + 1;
                        }
                    }
                }
            }
            return {};
        }

        Result<ArchiveExtractResult> extractCompressedRarViaDesktopTool(
            const std::filesystem::path& rarPath,
            FileSystem& fs,
            const Uri& outputDir,
            bool createdSubfolder,
            const std::string& subfolderName,
            const ArchiveExtractOptions& options,
            std::uint64_t knownTotalEntries,
            std::uint64_t knownTotalBytes
        ) {
            const std::string tool = findDesktopRarExtractor();
            if (tool.empty()) {
                return Error::make(
                    ErrorCode::UnsupportedOperation,
                    "Compressed RAR extraction requires libarchive, bsdtar, unrar, or 7z"
                );
            }

            // Stage into an isolated temp directory first so we verify every extracted path cleanly
            // and can write to either Local OR remote (SMB/WebDAV/FTP) KitFS destinations!
            std::random_device rd;
            const auto stageDir = std::filesystem::temp_directory_path() /
                ("kitfs_rar_extract_" + std::to_string(rd()) + "_" + std::to_string(getpid()));
            std::error_code ec;
            std::filesystem::create_directories(stageDir, ec);
            if (ec) {
                return Error::make(ErrorCode::IoError, "Could not create temp staging directory: " + ec.message());
            }
            struct StageCleanup {
                std::filesystem::path p;
                ~StageCleanup() {
                    std::error_code ignored;
                    std::filesystem::remove_all(p, ignored);
                }
            } cleanup { stageDir };

            ArchiveExtractProgress prog;
            prog.totalEntries = knownTotalEntries;
            prog.totalBytes = knownTotalBytes;
            prog.currentEntry = "Decompressing RAR archive...";
            if (options.onProgress && !options.onProgress(prog)) {
                return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
            }

            const std::string base = std::filesystem::path(tool).filename().string();
            std::vector<std::string> argv;
            if (base == "bsdtar") {
                argv = { tool, "-xf", rarPath.string(), "-C", stageDir.string() };
            } else if (base == "unrar") {
                argv = { tool, "x", "-o+", "-y", rarPath.string(), stageDir.string() + "/" };
            } else {
                // 7z / 7zz
                argv = { tool, "x", "-y", "-o" + stageDir.string(), rarPath.string() };
            }

            const int rc = runCommandArgv(argv);
            if (rc != 0) {
                return Error::make(
                    ErrorCode::IoError,
                    "RAR extraction failed (" + base + " exited with code " + std::to_string(rc) + ")"
                );
            }

            DestinationWriter writer(fs, outputDir);
            if (auto r = writer.ensureRoot(); !r) return r.error();

            ArchiveExtractResult result;
            result.outputDirectory = outputDir;
            result.createdSubfolder = createdSubfolder;
            result.subfolderName = subfolderName;

            std::vector<std::uint8_t> buf(65536u);
            for (auto it = std::filesystem::recursive_directory_iterator(stageDir, ec);
                 !ec && it != std::filesystem::recursive_directory_iterator();
                 it.increment(ec)) {
                const auto rel = std::filesystem::relative(it->path(), stageDir, ec).generic_string();
                if (ec || rel.empty()) continue;
                bool endedSlash = false;
                auto safe = sanitizeArchivePath(rel, endedSlash);
                if (!safe.has_value()) continue;

                prog.currentEntry = *safe;
                if (options.onProgress && !options.onProgress(prog)) {
                    return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                }

                if (it->is_directory(ec)) {
                    if (auto mk = writer.makeDirectory(*safe); !mk) return mk.error();
                    ++result.extractedDirectories;
                    ++prog.entriesCompleted;
                    continue;
                }
                if (!it->is_regular_file(ec)) continue;

                std::ifstream src(it->path(), std::ios::binary);
                if (!src) return Error::make(ErrorCode::IoError, "Could not read staged extracted file");
                auto sinkRes = writer.createFile(*safe);
                if (!sinkRes) return sinkRes.error();
                auto sink = std::move(*sinkRes);

                while (src) {
                    src.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
                    const auto got = static_cast<std::size_t>(src.gcount());
                    if (got == 0) break;
                    if (auto w = sink.write(buf.data(), got); !w) return w.error();
                    prog.bytesCompleted += got;
                    result.extractedBytes += got;
                    if (options.onProgress && !options.onProgress(prog)) {
                        return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
                    }
                }
                if (auto c = sink.close(); !c) return c.error();
                ++result.extractedFiles;
                ++prog.entriesCompleted;
            }

            if (options.onProgress) {
                prog.entriesCompleted = std::max(prog.entriesCompleted, prog.totalEntries);
                prog.bytesCompleted = std::max(prog.bytesCompleted, prog.totalBytes);
                (void)options.onProgress(prog);
            }
            return result;
        }
#endif

    } // namespace

    ArchiveFormat detectArchiveFormat(std::string_view filename) noexcept {
        const auto dot = filename.rfind('.');
        if (dot == std::string_view::npos || dot + 1 >= filename.size()) {
            return ArchiveFormat::Unknown;
        }
        const std::string ext = toLowerAscii(filename.substr(dot));
        if (ext == ".zip") return ArchiveFormat::Zip;
        if (ext == ".rar") return ArchiveFormat::Rar;
        return ArchiveFormat::Unknown;
    }

    bool isSupportedArchiveName(std::string_view filename) noexcept {
        return detectArchiveFormat(filename) != ArchiveFormat::Unknown;
    }

    std::string archiveStemName(std::string_view filename) {
        std::string name(filename);
        const auto dot = name.rfind('.');
        if (dot != std::string::npos && dot > 0) {
            name.resize(dot);
        }
        // Strip multi-part suffix like ".part1" / ".part01" from "Movie.part01.rar"
        const auto partDot = name.rfind('.');
        if (partDot != std::string::npos && partDot > 0) {
            const std::string suffix = toLowerAscii(std::string_view(name).substr(partDot + 1));
            if (suffix.rfind("part", 0) == 0 && suffix.size() > 4) {
                bool allDigits = true;
                for (std::size_t i = 4; i < suffix.size(); ++i) {
                    if (!std::isdigit(static_cast<unsigned char>(suffix[i]))) {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits) {
                    name.resize(partDot);
                }
            }
        }
        return name.empty() ? "Extracted" : name;
    }

    std::optional<std::string> detectSingleTopLevelFolder(const std::vector<ArchiveEntryInfo>& entries) {
        std::string singleTop;
        bool sawAnyValid = false;

        for (const auto& entry : entries) {
            if (entry.path.empty() || isJunkMetadataEntry(entry.path)) {
                continue;
            }
            sawAnyValid = true;
            const auto slash = entry.path.find('/');
            if (slash == std::string::npos) {
                if (!entry.isDirectory) {
                    // A loose file directly at the archive root -> needs a subfolder!
                    return std::nullopt;
                }
                if (singleTop.empty()) {
                    singleTop = entry.path;
                } else if (singleTop != entry.path) {
                    return std::nullopt;
                }
            } else {
                const std::string top = entry.path.substr(0, slash);
                if (singleTop.empty()) {
                    singleTop = top;
                } else if (singleTop != top) {
                    return std::nullopt;
                }
            }
        }

        if (!sawAnyValid || singleTop.empty()) {
            return std::nullopt;
        }
        return singleTop;
    }

    Result<std::vector<ArchiveEntryInfo>> listArchiveEntries(
        FileSystem& fs,
        const Uri& archiveUri,
        std::optional<TextEncoding> encodingOverride
    ) {
        const TextEncoding enc = encodingOverride.value_or(fs.effectiveFilenameEncodingForUri(archiveUri));
        const std::string displayName = decodeFilenameToUtf8(archiveUri.filename(), enc);
        const ArchiveFormat fmt = detectArchiveFormat(displayName);
        if (fmt == ArchiveFormat::Unknown) {
            return Error::make(ErrorCode::UnsupportedOperation, "Unsupported archive format: " + displayName);
        }

        auto mat = fs.materializeToLocalFile(archiveUri);
        if (!mat) return mat.error();

        if (fmt == ArchiveFormat::Zip) {
            auto parsed = parseZipCentralDirectory(mat->path(), enc);
            if (!parsed) return parsed.error();
            std::vector<ArchiveEntryInfo> out;
            out.reserve(parsed->size());
            for (auto& e : *parsed) out.push_back(std::move(e.info));
            return out;
        }

        auto parsed = parseRarHeaders(mat->path(), enc);
        if (!parsed) return parsed.error();
        std::vector<ArchiveEntryInfo> out;
        out.reserve(parsed->size());
        for (auto& e : *parsed) out.push_back(std::move(e.info));
        return out;
    }

    Result<ArchiveExtractResult> extractArchive(
        FileSystem& fs,
        const Uri& archiveUri,
        const Uri& destinationDirectory,
        const ArchiveExtractOptions& options
    ) {
        const TextEncoding enc = options.fallbackFilenameEncoding.value_or(
            fs.effectiveFilenameEncodingForUri(archiveUri)
        );
        const std::string displayName = decodeFilenameToUtf8(archiveUri.filename(), enc);
        const ArchiveFormat fmt = detectArchiveFormat(displayName);
        if (fmt == ArchiveFormat::Unknown) {
            return Error::make(ErrorCode::UnsupportedOperation, "Unsupported archive format: " + displayName);
        }

        auto mat = fs.materializeToLocalFile(archiveUri);
        if (!mat) return mat.error();

        auto resolveOutputDir = [&](const std::vector<ArchiveEntryInfo>& infos,
                                    Uri& outDir,
                                    bool& createdSub,
                                    std::string& subName) {
            outDir = destinationDirectory;
            createdSub = false;
            subName.clear();
            if (options.mode == ExtractMode::AutoSubfolder) {
                if (auto existingTop = detectSingleTopLevelFolder(infos); existingTop.has_value()) {
                    // Archive already wraps all contents in one top-level folder -> extract directly here!
                    subName = *existingTop;
                } else {
                    // Loose files or multiple top-level items -> create <archive_stem>/ subfolder!
                    subName = archiveStemName(displayName);
                    outDir = destinationDirectory.child(subName);
                    createdSub = true;
                }
            }
        };

        if (fmt == ArchiveFormat::Zip) {
            auto parsed = parseZipCentralDirectory(mat->path(), enc);
            if (!parsed) return parsed.error();

            std::vector<ArchiveEntryInfo> infos;
            infos.reserve(parsed->size());
            for (const auto& e : *parsed) infos.push_back(e.info);

            Uri outDir;
            bool createdSub = false;
            std::string subName;
            resolveOutputDir(infos, outDir, createdSub, subName);

            return extractZipLocalFile(
                mat->path(), *parsed, fs, outDir, createdSub, subName, options
            );
        }

        // RAR archive
        auto parsed = parseRarHeaders(mat->path(), enc);
        if (!parsed) return parsed.error();

        std::vector<ArchiveEntryInfo> infos;
        infos.reserve(parsed->size());
        bool allStored = true;
        std::uint64_t totalBytes = 0;
        for (const auto& e : *parsed) {
            infos.push_back(e.info);
            if (!e.info.isDirectory) {
                totalBytes += e.info.uncompressedSize;
                if (!e.isStored) allStored = false;
            }
        }

        Uri outDir;
        bool createdSub = false;
        std::string subName;
        resolveOutputDir(infos, outDir, createdSub, subName);

        if (allStored) {
            return extractStoredRarInProcess(
                mat->path(), *parsed, fs, outDir, createdSub, subName, options
            );
        }

#if defined(KITFS_HAS_LIBARCHIVE) && KITFS_HAS_LIBARCHIVE
        return extractViaLibArchive(
            mat->path(), fs, outDir, createdSub, subName, enc, options, parsed->size(), totalBytes
        );
#elif !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_IPHONE) && !defined(__ANDROID__)
        return extractCompressedRarViaDesktopTool(
            mat->path(), fs, outDir, createdSub, subName, options, parsed->size(), totalBytes
        );
#else
        (void)totalBytes;
        return Error::make(
            ErrorCode::UnsupportedOperation,
            "Compressed RAR extraction requires building KitFS with libarchive enabled"
        );
#endif
    }

} // namespace kitfs
