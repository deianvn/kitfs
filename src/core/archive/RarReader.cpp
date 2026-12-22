#include "Output.hpp"

#include <cstring>
#include <zlib.h>

namespace kitfs::archive {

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

    static Result<void> appendRar5Entry(std::vector<RarParsedEntry>& entries, const std::vector<std::uint8_t>& hdr,
                                std::size_t p, std::uint64_t dataOffset, std::uint64_t dataSize,
                                TextEncoding fallbackEncoding) {
        std::uint64_t fileFlags = 0;
        std::uint64_t unpSize = 0;
        std::uint64_t attrs = 0;
        std::uint64_t compInfo = 0;
        std::uint64_t hostOs = 0;
        std::uint64_t nameLen = 0;
        auto read = [&](std::uint64_t& value) { return readRar5Vint(hdr.data(), hdr.size(), p, value); };
        const auto truncated = [] { return Error::make(ErrorCode::InvalidArgument, "Truncated RAR5 file header"); };
        if (!read(fileFlags) || !read(unpSize) || !read(attrs)) return truncated();
        if (fileFlags & 0x0002u) {
            if (hdr.size() - p < 4) return truncated();
            p += 4; // mtime
        }
        RarParsedEntry item;
        if (fileFlags & 0x0004u) {
            if (hdr.size() - p < 4) return truncated();
            item.hasCrc32 = true;
            item.expectedCrc32 = readU32Le(hdr.data() + p);
            p += 4;
        }
        if (!read(compInfo) || !read(hostOs) || !read(nameLen) || nameLen > hdr.size() - p) return truncated();
        const std::string_view name(reinterpret_cast<const char*>(hdr.data() + p), static_cast<std::size_t>(nameLen));
        bool endedSlash = false;
        auto path = sanitizeArchivePath(decodeFilenameToUtf8(name, fallbackEncoding), endedSlash);
        if (!path) return Result<void>::success(); // Skip unusable paths as in the other readers.
        item.info.path = std::move(*path);
        item.info.uncompressedSize = unpSize;
        item.info.compressedSize = dataSize;
        item.info.isDirectory = endedSlash || (fileFlags & 0x0001u);
        item.isStored = ((compInfo >> 7) & 0x07u) == 0;
        item.dataOffset = dataOffset;
        entries.push_back(std::move(item));
        return Result<void>::success();
    }

    static Result<std::vector<RarParsedEntry>> readRar5Entries(
        std::ifstream& ifs, std::uint64_t fileSize, TextEncoding fallbackEncoding
    ) {
        std::vector<RarParsedEntry> entries;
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
                auto entry = appendRar5Entry(entries, hdr, p, dataOffset, dataSize, fallbackEncoding);
                if (!entry) return entry.error();
            }

            if (dataOffset + dataSize > fileSize) break;
            offset = dataOffset + dataSize;
        }
        return entries;
    }

    static Result<std::vector<RarParsedEntry>> readRar4Entries(
        std::ifstream& ifs, std::uint64_t fileSize, TextEncoding fallbackEncoding
    ) {
        std::vector<RarParsedEntry> entries;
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

        if (std::memcmp(sig, kRar5Sig, 8) == 0) return readRar5Entries(ifs, fileSize, fallbackEncoding);
        if (std::memcmp(sig, kRar4Sig, 7) == 0) return readRar4Entries(ifs, fileSize, fallbackEncoding);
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

} // namespace kitfs::archive
