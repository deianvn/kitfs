#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "kitfs/Resource.hpp"

namespace kitfs::ui {

    enum class Flags : std::uint32_t {
        NONE          = 0,
        LOOK_MODERN   = 1u << 0, // High-resolution anti-aliased system/TrueType fonts
        LOOK_RETRO    = 1u << 1, // Classic pixel-art 5x7 bitmap font look
        START_AT_HOME = 1u << 2, // Open the current user's home directory on startup
        SMOOTH_SCROLL = 1u << 3, // Smooth inertial pixel scrolling for mouse wheel & trackpad
    };
    constexpr Flags operator|(Flags a, Flags b) noexcept {
        return static_cast<Flags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
    }
    constexpr Flags operator&(Flags a, Flags b) noexcept {
        return static_cast<Flags>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
    }
    constexpr Flags operator~(Flags value) noexcept {
        return static_cast<Flags>(~static_cast<std::uint32_t>(value));
    }
    constexpr Flags& operator|=(Flags& a, Flags b) noexcept {
        return a = a | b;
    }
    constexpr Flags& operator&=(Flags& a, Flags b) noexcept {
        return a = a & b;
    }
    constexpr bool hasFlag(Flags flags, Flags bit) noexcept {
        return (flags & bit) != Flags::NONE;
    }

    enum class Actions : std::uint32_t {
        NONE = 0,
        CLIPBOARD = 1u << 0,
        OPEN_WITH = 1u << 1,
        ARCHIVE = 1u << 2,
        RUN = 1u << 3,
        SELECT = 1u << 4,
        FAVOURITES = 1u << 5,
        COPY_PATH = 1u << 6,
        RECYCLE = 1u << 7,
        DELETE = 1u << 8,
        CREATE_FOLDER = 1u << 9,
        ALL = (1u << 10) - 1
    };
    constexpr Actions operator|(Actions a, Actions b) noexcept {
        return static_cast<Actions>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
    }
    constexpr Actions operator&(Actions a, Actions b) noexcept {
        return static_cast<Actions>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
    }
    constexpr Actions operator~(Actions value) noexcept {
        return static_cast<Actions>(~static_cast<std::uint32_t>(value));
    }
    constexpr Actions& operator|=(Actions& a, Actions b) noexcept {
        return a = a | b;
    }
    constexpr Actions& operator&=(Actions& a, Actions b) noexcept {
        return a = a & b;
    }
    constexpr bool hasAction(Actions flags, Actions group) noexcept {
        return (flags & group) != Actions::NONE;
    }

    // Groups are unions of individual formats. Custom extensions are accepted by
    // FileFilter, so new formats never require changes to this enumeration.
    enum class Filter : std::uint64_t {
        NONE = 0,
        AVI = 1ull << 0,
        MP4 = 1ull << 1,
        MKV = 1ull << 2,
        MOV = 1ull << 3,
        WEBM = 1ull << 4,
        TS = 1ull << 5,
        MPEG = 1ull << 6,
        WMV = 1ull << 7,
        FLV = 1ull << 8,
        OGV = 1ull << 9,
        THREE_GP = 1ull << 10,
        VOB = 1ull << 11,
        ASF = 1ull << 12,
        DIVX = 1ull << 13,
        RMVB = 1ull << 14,
        JPEG = 1ull << 15,
        PNG = 1ull << 16,
        GIF = 1ull << 17,
        BMP = 1ull << 18,
        WEBP = 1ull << 19,
        TIFF = 1ull << 20,
        HEIF = 1ull << 21,
        AVIF = 1ull << 22,
        SVG = 1ull << 23,
        MP3 = 1ull << 24,
        AAC = 1ull << 25,
        FLAC = 1ull << 26,
        WAV = 1ull << 27,
        OGG = 1ull << 28,
        OPUS = 1ull << 29,
        WMA = 1ull << 30,
        AIFF = 1ull << 31,
        ZIP = 1ull << 32,
        RAR = 1ull << 33,
        SEVEN_Z = 1ull << 34,
        TAR = 1ull << 35,
        SRT = 1ull << 36,
        SUB = 1ull << 37,
        VTT = 1ull << 38,
        ASS = 1ull << 39,
        SSA = 1ull << 40,
        TXT = 1ull << 41,
        PDF = 1ull << 42,
        OFFICE = 1ull << 43,
        APK = 1ull << 44,
        EXE = 1ull << 45,
        APPIMAGE = 1ull << 46,
        SCRIPT = 1ull << 47,
        VIDEO = (1ull << 15) - 1,
        IMAGE = ((1ull << 24) - 1) ^ ((1ull << 15) - 1),
        IMAGES = IMAGE,
        AUDIO = ((1ull << 32) - 1) ^ ((1ull << 24) - 1),
        ARCHIVE = ((1ull << 36) - 1) ^ ((1ull << 32) - 1),
        SUBTITLE = ((1ull << 41) - 1) ^ ((1ull << 36) - 1),
        DOCUMENT = ((1ull << 44) - 1) ^ ((1ull << 41) - 1),
        EXECUTABLE = ((1ull << 48) - 1) ^ ((1ull << 44) - 1),
        ALL = ~0ull
    };
    constexpr Filter operator|(Filter a, Filter b) noexcept {
        return static_cast<Filter>(static_cast<std::uint64_t>(a) | static_cast<std::uint64_t>(b));
    }
    constexpr Filter operator&(Filter a, Filter b) noexcept {
        return static_cast<Filter>(static_cast<std::uint64_t>(a) & static_cast<std::uint64_t>(b));
    }
    constexpr Filter& operator|=(Filter& a, Filter b) noexcept {
        return a = a | b;
    }

    struct FileFilter {
        Filter types{ Filter::ALL };
        std::vector<std::string> extensions; // Additional extensions, with or without a leading dot.
        FileFilter() = default;
        FileFilter(Filter types) : types(types) {}
        FileFilter(Filter types, std::vector<std::string> extensions)
            : types(types), extensions(std::move(extensions)) {}
        bool matches(std::string_view filename) const noexcept;
    };

    enum class ActionTarget { Files, Directories, Both };
    struct CustomAction {
        CustomAction() = default;
        CustomAction(std::string id, std::string label, std::function<void(Resource)> handler)
            : id(std::move(id)), label(std::move(label)), onInvoke(std::move(handler)) {}
        std::string id; // Unique, stable identifier used when retrying after authentication.
        std::string label;
        std::function<void(Resource)> onInvoke;
        ActionTarget target{ ActionTarget::Files };
        FileFilter filter;
        std::function<bool(const Resource&)> isVisible;
        std::function<bool(const Resource&)> isEnabled;
    };

    struct BrowserOptions {
        Actions actions{ Actions::ALL };
        FileFilter filter;
        std::vector<CustomAction> customActions;
        bool directoriesOnly{ false }; // When true, only folders are listed (folder-only picker mode).

        static BrowserOptions foldersOnly(Actions actions = Actions::CREATE_FOLDER | Actions::FAVOURITES) {
            BrowserOptions opts;
            opts.actions = actions;
            opts.filter = FileFilter(Filter::NONE);
            opts.directoriesOnly = true;
            return opts;
        }
    };

} // namespace kitfs::ui
