#include "kitfs/Stream.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace kitfs {

    Result<std::vector<std::uint8_t>> InputStream::readAll(std::size_t maxBytes) {
        std::vector<std::uint8_t> out;
        if (const auto knownSize = size(); knownSize.has_value()) {
            if (*knownSize > maxBytes)
                return Error::make(ErrorCode::IoError, "Resource exceeds readAll byte limit");
            out.reserve(static_cast<std::size_t>(*knownSize));
        }

        std::array<std::uint8_t, 32768> chunk {};
        while (true) {
            auto res = read(chunk.data(), chunk.size());
            if (!res)
                return res.error();
            const std::size_t n = res.value();
            if (n == 0)
                break;
            if (out.size() + n > maxBytes)
                return Error::make(ErrorCode::IoError, "Resource exceeds readAll byte limit");
            out.insert(out.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n));
        }
        return out;
    }

    Result<std::string> InputStream::readAllText(std::size_t maxBytes) {
        auto bytes = readAll(maxBytes);
        if (!bytes)
            return bytes.error();
        return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    }

    Result<void> OutputStream::writeAll(std::span<const std::uint8_t> data) {
        std::size_t offset = 0;
        while (offset < data.size()) {
            auto res = write(data.data() + offset, data.size() - offset);
            if (!res)
                return res.error();
            if (res.value() == 0)
                return Error::make(ErrorCode::IoError, "Zero-byte write on OutputStream");
            offset += res.value();
        }
        return Result<void>::success();
    }

    Result<void> OutputStream::writeText(std::string_view text) {
        return writeAll(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(text.data()), text.size()
        ));
    }

    MemoryInputStream::MemoryInputStream(std::vector<std::uint8_t> data)
        : buffer(std::move(data)) {}

    Result<std::size_t> MemoryInputStream::read(void* dest, std::size_t count) {
        if (count == 0 || cursor >= buffer.size())
            return static_cast<std::size_t>(0);
        const std::size_t toRead = std::min(count, buffer.size() - cursor);
        std::memcpy(dest, buffer.data() + cursor, toRead);
        cursor += toRead;
        return toRead;
    }

    Result<std::uint64_t> MemoryInputStream::seek(std::uint64_t offset) {
        if (offset > buffer.size())
            cursor = buffer.size();
        else
            cursor = static_cast<std::size_t>(offset);
        return static_cast<std::uint64_t>(cursor);
    }

    MemoryOutputStream::MemoryOutputStream(CommitCallback onCommit)
        : commitCallback(std::move(onCommit)) {}

    MemoryOutputStream::~MemoryOutputStream() {
        if (!closed && commitCallback) {
            (void)close();
        }
    }

    Result<std::size_t> MemoryOutputStream::write(const void* data, std::size_t count) {
        if (closed)
            return Error::make(ErrorCode::InvalidOperation, "Cannot write to closed stream");
        if (count == 0)
            return static_cast<std::size_t>(0);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        buffer.insert(buffer.end(), bytes, bytes + count);
        return count;
    }

    Result<void> MemoryOutputStream::flush() {
        return Result<void>::success();
    }

    Result<void> MemoryOutputStream::close() {
        if (closed)
            return Result<void>::success();
        closed = true;
        if (commitCallback)
            return commitCallback(std::move(buffer));
        return Result<void>::success();
    }

} // namespace kitfs
