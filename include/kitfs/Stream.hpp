#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "Types.hpp"

namespace kitfs {

    class InputStream {
    public:
        virtual ~InputStream() = default;

        // Reads up to `count` bytes into `buffer`. Returns 0 on EOF.
        virtual Result<std::size_t> read(void* buffer, std::size_t count) = 0;

        virtual bool canSeek() const noexcept { return false; }
        virtual Result<std::uint64_t> seek(std::uint64_t offset) {
            (void)offset;
            return Error::make(ErrorCode::UnsupportedOperation, "Stream is not seekable");
        }
        virtual std::uint64_t tell() const noexcept { return 0; }
        virtual std::optional<std::uint64_t> size() const noexcept { return std::nullopt; }
        virtual void close() noexcept {}

        Result<std::vector<std::uint8_t>> readAll(std::size_t maxBytes = 256ULL * 1024 * 1024);
        Result<std::string> readAllText(std::size_t maxBytes = 64ULL * 1024 * 1024);
    };

    class OutputStream {
    public:
        virtual ~OutputStream() = default;

        // Writes `count` bytes from `buffer`. Returns number of bytes written.
        virtual Result<std::size_t> write(const void* buffer, std::size_t count) = 0;
        virtual Result<void> flush() { return Result<void>::success(); }

        // Finalizes/commits the upload (e.g. FTP STOR / WebDAV PUT completion).
        // Always check the return value of close() to ensure remote commits succeeded.
        virtual Result<void> close() = 0;

        Result<void> writeAll(std::span<const std::uint8_t> data);
        Result<void> writeText(std::string_view text);
    };

    class MemoryInputStream final : public InputStream {
    public:
        explicit MemoryInputStream(std::vector<std::uint8_t> data);

        Result<std::size_t> read(void* buffer, std::size_t count) override;
        bool canSeek() const noexcept override { return true; }
        Result<std::uint64_t> seek(std::uint64_t offset) override;
        std::uint64_t tell() const noexcept override { return cursor; }
        std::optional<std::uint64_t> size() const noexcept override { return buffer.size(); }

    private:
        std::vector<std::uint8_t> buffer;
        std::size_t cursor { 0 };
    };

    class MemoryOutputStream final : public OutputStream {
    public:
        using CommitCallback = std::function<Result<void>(std::vector<std::uint8_t>&&)>;

        explicit MemoryOutputStream(CommitCallback onCommit);
        ~MemoryOutputStream() override;

        Result<std::size_t> write(const void* data, std::size_t count) override;
        Result<void> flush() override;
        Result<void> close() override;

    private:
        CommitCallback commitCallback;
        std::vector<std::uint8_t> buffer;
        bool closed { false };
    };

} // namespace kitfs
