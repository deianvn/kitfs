#include "Output.hpp"

#include <cstring>
#include <zlib.h>

namespace kitfs::archive {

    struct CentralDirectory {
        std::uint64_t entries;
        std::vector<std::uint8_t> bytes;
    };

    static Result<CentralDirectory> readCentralDirectory(const std::filesystem::path& zipPath) {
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
        return CentralDirectory {cdEntries, std::move(cd)};
    }

    static void readZip64Extra(const std::uint8_t* extra, std::size_t extraLen, std::uint64_t& uncompSize,
                               std::uint64_t& compSize, std::uint64_t& localOff) {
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
    }

    Result<std::vector<ZipParsedEntry>> parseZipCentralDirectory(
        const std::filesystem::path& zipPath,
        TextEncoding fallbackEncoding
    ) {
        auto directory = readCentralDirectory(zipPath);
        if (!directory) return directory.error();
        const auto& cd = directory->bytes;
        const auto cdEntries = directory->entries;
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

            readZip64Extra(h + 46 + nameLen, extraLen, uncompSize, compSize, localOff);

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

    struct EntryDecoder {
        std::ifstream& ifs;
        const ZipParsedEntry& e;
        DestinationWriter::FileSink& sink;
        const ArchiveExtractOptions& options;
        ArchiveExtractProgress& prog;
        std::vector<std::uint8_t>& inBuf;
        std::vector<std::uint8_t>& outBuf;
        uLong runningCrc = crc32(0L, Z_NULL, 0);
        std::uint64_t remainingComp = e.info.compressedSize;
        std::uint64_t writtenFileBytes = 0;

        Result<std::size_t> readChunk() {
            const auto count = std::min<std::uint64_t>(remainingComp, inBuf.size());
            ifs.read(reinterpret_cast<char*>(inBuf.data()), static_cast<std::streamsize>(count));
            const auto got = static_cast<std::size_t>(ifs.gcount());
            if (!got) return Error::make(ErrorCode::IoError, "Unexpected EOF in ZIP entry " + e.info.path);
            remainingComp -= got;
            return got;
        }

        Result<void> writeChunk(const std::uint8_t* data, std::size_t size) {
            if (auto written = sink.write(data, size); !written) return written;
            runningCrc = crc32(runningCrc, data, static_cast<uInt>(size));
            writtenFileBytes += size;
            prog.bytesCompleted += size;
            if (options.onProgress && !options.onProgress(prog))
                return Error::make(ErrorCode::Cancelled, "Extraction cancelled");
            return Result<void>::success();
        }

        Result<void> copyStored() {
            while (remainingComp) {
                const auto count = readChunk();
                if (!count) return count.error();
                if (auto written = writeChunk(inBuf.data(), *count); !written) return written;
            }
            return Result<void>::success();
        }

        Result<void> inflateData() {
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
                    const auto count = readChunk();
                    if (!count) return count.error();
                    zs.next_in = inBuf.data();
                    zs.avail_in = static_cast<uInt>(*count);
                }

                zs.next_out = outBuf.data();
                zs.avail_out = static_cast<uInt>(outBuf.size());
                zret = inflate(&zs, Z_NO_FLUSH);
                if (zret != Z_OK && zret != Z_STREAM_END && zret != Z_BUF_ERROR) {
                    return Error::make(ErrorCode::IoError, "ZIP deflate stream corrupted in " + e.info.path);
                }

                const std::size_t produced = outBuf.size() - zs.avail_out;
                if (produced > 0) {
                    if (auto written = writeChunk(outBuf.data(), produced); !written) return written;
                }
                if (zret == Z_BUF_ERROR && remainingComp == 0 && zs.avail_in == 0) {
                    break;
                }
            }
            return Result<void>::success();
        }
    };

    static Result<std::uint64_t> extractZipEntry(std::ifstream& ifs, const ZipParsedEntry& e,
        DestinationWriter& writer, const ArchiveExtractOptions& options, ArchiveExtractProgress& prog,
        std::vector<std::uint8_t>& inBuf, std::vector<std::uint8_t>& outBuf) {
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

        EntryDecoder decoder {ifs, e, sink, options, prog, inBuf, outBuf};
        auto status = e.method == 0 ? decoder.copyStored() : decoder.inflateData();
        if (!status) return status.error();
        if (auto c = sink.close(); !c) return c.error();

        if ((e.expectedCrc != 0 || decoder.writtenFileBytes > 0) &&
            static_cast<std::uint32_t>(decoder.runningCrc) != e.expectedCrc) {
            return Error::make(ErrorCode::IoError, "CRC-32 mismatch while extracting " + e.info.path);
        }
        return decoder.writtenFileBytes;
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

            auto bytes = extractZipEntry(ifs, e, writer, options, prog, inBuf, outBuf);
            if (!bytes) return bytes.error();
            ++result.extractedFiles;
            result.extractedBytes += *bytes;
            ++prog.entriesCompleted;
        }

        if (options.onProgress) {
            prog.entriesCompleted = prog.totalEntries;
            prog.bytesCompleted = prog.totalBytes;
            (void)options.onProgress(prog);
        }
        return result;
    }

} // namespace kitfs::archive
