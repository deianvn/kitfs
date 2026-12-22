#include "kitfs/ui/BrowserOptions.hpp"

namespace kitfs::ui {
    namespace {
        bool equalExtension(std::string_view a, std::string_view b) noexcept {
            if (!b.empty() && b.front() == '.')
                b.remove_prefix(1);
            if (a.size() != b.size())
                return false;
            auto lower = [](unsigned char ch) { return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch; };
            for (std::size_t i = 0; i < a.size(); ++i)
                if (lower(a[i]) != lower(b[i]))
                    return false;
            return true;
        }
        struct Format {
            Filter flag;
            const char* extensions;
        };
        constexpr Format formats[]{
            { Filter::AVI, "avi" },           { Filter::MP4, "mp4 m4v" },
            { Filter::MKV, "mkv" },           { Filter::MOV, "mov qt" },
            { Filter::WEBM, "webm" },         { Filter::TS, "ts m2ts mts" },
            { Filter::MPEG, "mpg mpeg m2v" }, { Filter::WMV, "wmv" },
            { Filter::FLV, "flv" },           { Filter::OGV, "ogv" },
            { Filter::THREE_GP, "3gp 3g2" },  { Filter::VOB, "vob" },
            { Filter::ASF, "asf" },           { Filter::DIVX, "divx" },
            { Filter::RMVB, "rmvb rm f4v" },  { Filter::JPEG, "jpg jpeg jpe jfif" },
            { Filter::PNG, "png" },           { Filter::GIF, "gif" },
            { Filter::BMP, "bmp dib" },       { Filter::WEBP, "webp" },
            { Filter::TIFF, "tif tiff" },     { Filter::HEIF, "heif heic" },
            { Filter::AVIF, "avif" },         { Filter::SVG, "svg svgz" },
            { Filter::MP3, "mp3" },           { Filter::AAC, "aac m4a" },
            { Filter::FLAC, "flac" },         { Filter::WAV, "wav" },
            { Filter::OGG, "ogg oga" },       { Filter::OPUS, "opus" },
            { Filter::WMA, "wma" },           { Filter::AIFF, "aif aiff" },
            { Filter::ZIP, "zip" },           { Filter::RAR, "rar" },
            { Filter::SEVEN_Z, "7z" },        { Filter::TAR, "tar gz bz2 xz tgz tbz2 txz" },
            { Filter::SRT, "srt" },           { Filter::SUB, "sub" },
            { Filter::VTT, "vtt" },           { Filter::ASS, "ass" },
            { Filter::SSA, "ssa" },           { Filter::TXT, "txt log md csv json xml yaml yml" },
            { Filter::PDF, "pdf" },           { Filter::OFFICE, "doc docx xls xlsx ppt pptx odt ods odp rtf" },
            { Filter::APK, "apk" },           { Filter::EXE, "exe com msi" },
            { Filter::APPIMAGE, "appimage" }, { Filter::SCRIPT, "sh bash bat cmd ps1" }
        };
    }
    bool FileFilter::matches(std::string_view filename) const noexcept {
        if (types == Filter::ALL)
            return true;
        const auto dot = filename.find_last_of('.');
        if (dot == std::string_view::npos)
            return false;
        const auto extension = filename.substr(dot + 1);
        for (const auto& extra : extensions)
            if (equalExtension(extension, extra))
                return true;
        for (const auto& format : formats) {
            if ((types & format.flag) == Filter::NONE)
                continue;
            std::string_view names(format.extensions);
            while (!names.empty()) {
                const auto space = names.find(' ');
                if (equalExtension(extension, names.substr(0, space)))
                    return true;
                if (space == std::string_view::npos)
                    break;
                names.remove_prefix(space + 1);
            }
        }
        return false;
    }
}
