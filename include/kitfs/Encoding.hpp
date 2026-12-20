#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace kitfs {

    enum class TextEncoding : std::uint8_t {
        Auto = 0, // Strict UTF-8 (no legacy fallback unless configured)
        Utf8,
        Cp1251,   // Cyrillic (Bulgarian, Russian, Serbian, Ukrainian, ...)
        Cp1253,   // Greek (Windows-1253)
        Iso8859_7,// Greek (ISO-8859-7)
        Koi8R,    // Cyrillic (KOI8-R)
        Cp1250,   // Central European
        Cp1252,   // Western European
        Cp1254,   // Turkish
        Cp1255,   // Hebrew
        Cp1256,   // Arabic
        Cp1257,   // Baltic
    };

    struct TextEncodingInfo {
        TextEncoding encoding;
        std::string_view key;
        std::string_view displayName;
    };

    const std::vector<TextEncodingInfo>& supportedTextEncodings();
    std::string_view textEncodingKey(TextEncoding encoding) noexcept;
    std::string_view textEncodingDisplayName(TextEncoding encoding) noexcept;
    TextEncoding textEncodingFromKey(std::string_view key) noexcept;

    bool isValidUtf8(std::string_view bytes) noexcept;
    void appendUtf8(std::string& out, char32_t codepoint);

    // Converts a raw filename/path byte sequence into clean UTF-8 for display.
    // Valid UTF-8 (including ASCII) is ALWAYS returned unchanged.
    // Non-UTF-8 legacy byte sequences are decoded using `fallbackEncoding`.
    std::string decodeFilenameToUtf8(std::string_view rawBytes, TextEncoding fallbackEncoding);

} // namespace kitfs
