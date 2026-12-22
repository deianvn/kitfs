#include "kitfs/Archive.hpp"
#include "kitfs/FileSystem.hpp"
#include <zlib.h>
#include <algorithm>
#include <array>
#include <limits>
#include <unordered_set>

namespace kitfs {
    namespace {
        struct ZipFailure {
            Error error;
        };
        [[noreturn]] void fail(ErrorCode code, const char* message) {
            throw ZipFailure{ Error::make(code, message) };
        }
        template <class T> T checked(Result<T> value) {
            if (!value)
                throw ZipFailure{ value.error() };
            return std::move(value).value();
        }
        void checked(Result<void> value) {
            if (!value)
                throw ZipFailure{ value.error() };
        }
        void u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
            out.push_back(static_cast<std::uint8_t>(value));
            out.push_back(static_cast<std::uint8_t>(value >> 8));
        }
        void u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
            u16(out, value);
            u16(out, value >> 16);
        }
        struct Item {
            Uri uri;
            std::string path;
            Entry entry;
            std::uint32_t crc = 0, compressed = 0, size = 0, offset = 0;
        };
        bool validName(std::string_view name) {
            return !name.empty() && name != "." && name != ".." &&
                   name.find_first_of("/\\:") == std::string_view::npos;
        }

        class ZipWriter {
        public:
            ZipWriter(FileSystem& fs, const ArchiveCreateOptions& options) : fs(fs), options(options) {}

            ArchiveCreateResult create(const std::vector<Uri>& sources, const Uri& destination) {
                for (const auto& source : sources) {
                    if (!validName(source.filename()))
                        fail(ErrorCode::InvalidArgument, "Select named files or folders for ZIP creation");
                    gather(source,
                           decodeFilenameToUtf8(source.filename(), fs.effectiveFilenameEncodingForUri(source)), 0);
                }
                output = checked(fs.openWrite(destination, WriteMode::CreateExclusive));
                result.archiveUri = destination;
                for (auto& item : items)
                    writeEntry(item);
                writeDirectory();
                checked(output->close());
                return result;
            }

            void discard(const Uri& destination) {
                if (!output)
                    return;
                (void)output->close();
                output.reset();
                (void)fs.remove(destination, false);
            }

        private:
            void report() const {
                if (options.onProgress && !options.onProgress(progress))
                    fail(ErrorCode::Cancelled, "ZIP creation cancelled");
            }

            void gather(const Uri& uri, std::string path, unsigned depth) {
                if (depth > 128)
                    fail(ErrorCode::InvalidArgument, "ZIP source nesting is too deep");
                auto entry = checked(fs.stat(uri));
                if (!entry.isDirectory() && !entry.isFile())
                    fail(ErrorCode::UnsupportedOperation, "ZIP creation supports regular files and directories");
                if (entry.size > std::numeric_limits<std::uint32_t>::max())
                    fail(ErrorCode::UnsupportedOperation, "Source exceeds classic ZIP limits");
                if (!paths.insert(path).second)
                    fail(ErrorCode::InvalidArgument, "ZIP source names overlap");
                if (entry.isDirectory())
                    path += '/';
                items.push_back({ uri, path, entry });
                if (items.size() > 65535)
                    fail(ErrorCode::UnsupportedOperation, "Too many entries for classic ZIP");
                progress.currentEntry = path;
                progress.totalEntries = items.size();
                if (!entry.isDirectory())
                    progress.totalBytes += entry.size;
                report();
                if (entry.isDirectory()) {
                    const auto children = checked(fs.list(uri));
                    for (const auto& child : children) {
                        if (!validName(child.name))
                            fail(ErrorCode::InvalidArgument, "Invalid ZIP source filename");
                        auto childUri = checked(Uri::parse(child.uri));
                        gather(childUri, path + child.name, depth + 1);
                    }
                }
            }

            void write(const std::uint8_t* data, std::size_t count) {
                if (position + count >= std::numeric_limits<std::uint32_t>::max())
                    fail(ErrorCode::UnsupportedOperation, "Archive exceeds classic ZIP limits");
                checked(output->writeAll(std::span<const std::uint8_t>(data, count)));
                position += count;
            }

            void writeHeader(const std::vector<std::uint8_t>& header) { write(header.data(), header.size()); }

            void compress(Item& item) {
                auto input = checked(fs.openRead(item.uri));
                z_stream stream{};
                if (deflateInit2(&stream, options.compressionLevel, Z_DEFLATED, -MAX_WBITS, 8,
                                 Z_DEFAULT_STRATEGY) != Z_OK)
                    fail(ErrorCode::IoError, "Cannot initialize ZIP compression");
                struct EndDeflate {
                    z_stream* stream;
                    ~EndDeflate() { deflateEnd(stream); }
                } end{ &stream };
                const auto start = position;
                uLong crc = crc32(0, Z_NULL, 0);
                bool finished = false;
                while (!finished) {
                    const auto count = checked(input->read(inputBuffer.data(), inputBuffer.size()));
                    if (static_cast<std::uint64_t>(item.size) + count > std::numeric_limits<std::uint32_t>::max())
                        fail(ErrorCode::UnsupportedOperation, "Source exceeds classic ZIP limits");
                    item.size += static_cast<std::uint32_t>(count);
                    crc = crc32(crc, inputBuffer.data(), static_cast<uInt>(count));
                    stream.next_in = inputBuffer.data();
                    stream.avail_in = static_cast<uInt>(count);
                    int status;
                    do {
                        stream.next_out = compressedBuffer.data();
                        stream.avail_out = compressedBuffer.size();
                        status = deflate(&stream, count ? Z_NO_FLUSH : Z_FINISH);
                        if (status != Z_OK && status != Z_STREAM_END)
                            fail(ErrorCode::IoError, "ZIP compression failed");
                        write(compressedBuffer.data(), compressedBuffer.size() - stream.avail_out);
                    } while (stream.avail_in || stream.avail_out == 0 || (!count && status != Z_STREAM_END));
                    finished = status == Z_STREAM_END;
                    progress.bytesCompleted += count;
                    report();
                }
                item.crc = static_cast<std::uint32_t>(crc);
                item.compressed = static_cast<std::uint32_t>(position - start);
            }

            void writeEntry(Item& item) {
                if (item.path.size() > 65535)
                    fail(ErrorCode::InvalidArgument, "ZIP entry name is too long");
                item.offset = static_cast<std::uint32_t>(position);
                progress.currentEntry = item.path;
                report();
                std::vector<std::uint8_t> header;
                u32(header, 0x04034b50);
                u16(header, 20);
                u16(header, 0x0808);
                u16(header, item.entry.isDirectory() ? 0 : 8);
                u16(header, 0);
                u16(header, 33);
                u32(header, 0);
                u32(header, 0);
                u32(header, 0);
                u16(header, static_cast<std::uint16_t>(item.path.size()));
                u16(header, 0);
                header.insert(header.end(), item.path.begin(), item.path.end());
                writeHeader(header);
                if (!item.entry.isDirectory()) {
                    compress(item);
                    result.uncompressedBytes += item.size;
                    ++result.files;
                } else
                    ++result.directories;
                header.clear();
                u32(header, 0x08074b50);
                u32(header, item.crc);
                u32(header, item.compressed);
                u32(header, item.size);
                writeHeader(header);
                ++progress.entriesCompleted;
                report();
            }

            void writeDirectory() {
                const auto centralStart = position;
                for (const auto& item : items) {
                    std::vector<std::uint8_t> header;
                    u32(header, 0x02014b50);
                    u16(header, 20);
                    u16(header, 20);
                    u16(header, 0x0808);
                    u16(header, item.entry.isDirectory() ? 0 : 8);
                    u16(header, 0);
                    u16(header, 33);
                    u32(header, item.crc);
                    u32(header, item.compressed);
                    u32(header, item.size);
                    u16(header, static_cast<std::uint16_t>(item.path.size()));
                    u16(header, 0);
                    u16(header, 0);
                    u16(header, 0);
                    u16(header, 0);
                    u32(header, item.entry.isDirectory() ? 0x10 : 0);
                    u32(header, item.offset);
                    header.insert(header.end(), item.path.begin(), item.path.end());
                    writeHeader(header);
                }
                std::vector<std::uint8_t> end;
                u32(end, 0x06054b50);
                u16(end, 0);
                u16(end, 0);
                u16(end, static_cast<std::uint16_t>(items.size()));
                u16(end, static_cast<std::uint16_t>(items.size()));
                u32(end, static_cast<std::uint32_t>(position - centralStart));
                u32(end, static_cast<std::uint32_t>(centralStart));
                u16(end, 0);
                writeHeader(end);
            }

            FileSystem& fs;
            const ArchiveCreateOptions& options;
            ArchiveCreateResult result;
            ArchiveExtractProgress progress;
            std::vector<Item> items;
            std::unordered_set<std::string> paths;
            std::unique_ptr<OutputStream> output;
            std::uint64_t position{};
            std::array<std::uint8_t, 65536> inputBuffer{}, compressedBuffer{};
        };

    } // namespace

    Result<ArchiveCreateResult> createZipArchive(FileSystem& fs, const std::vector<Uri>& sources,
                                                 const Uri& destination, const ArchiveCreateOptions& options) {
        ZipWriter writer(fs, options);
        try {
            if (sources.empty() || !destination.isValid() || options.compressionLevel < 0 ||
                options.compressionLevel > 9)
                fail(ErrorCode::InvalidArgument,
                     "ZIP creation needs sources, a valid output and compression level 0..9");
            return writer.create(sources, destination);
        } catch (const ZipFailure& failure) {
            writer.discard(destination);
            return failure.error;
        } catch (const std::exception& error) {
            writer.discard(destination);
            return Error::make(ErrorCode::IoError, error.what());
        }
    }
}
