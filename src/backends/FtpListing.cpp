#include "DirectoryListings.hpp"
#include "StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace kitfs::detail {

    namespace {
        std::string trimCrLf(std::string_view line) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
                line.remove_suffix(1);
            return std::string(line);
        }

        std::optional<std::int64_t> parseMlsdTime(std::string_view val) {
            if (val.size() < 14)
                return std::nullopt;
            std::tm tm {};
            std::istringstream ss(std::string(val.substr(0, 14)));
            ss.imbue(std::locale::classic());
            ss >> std::get_time(&tm, "%Y%m%d%H%M%S");
            if (ss.fail())
                return std::nullopt;
#if defined(_WIN32)
            return static_cast<std::int64_t>(_mkgmtime(&tm));
#else
            return static_cast<std::int64_t>(timegm(&tm));
#endif
        }

        std::optional<Entry> parseMlsdLine(const Uri& dirUri, std::string_view rawLine) {
            const std::string line = trimCrLf(rawLine);
            if (line.empty())
                return std::nullopt;

            const std::size_t spacePos = line.find(' ');
            if (spacePos == std::string::npos || spacePos + 1 >= line.size())
                return std::nullopt;

            const std::string_view factsPart = std::string_view(line).substr(0, spacePos);
            std::string name = line.substr(spacePos + 1);
            if (name.empty() || name == "." || name == "..")
                return std::nullopt;

            Entry e;
            e.name = name;
            e.uri = dirUri.withoutCredentials().child(name).toString(false);
            e.type = EntryType::File;
            e.hidden = !name.empty() && name.front() == '.';

            std::size_t start = 0;
            while (start < factsPart.size()) {
                const std::size_t semi = factsPart.find(';', start);
                const std::string_view fact = (semi == std::string_view::npos)
                    ? factsPart.substr(start)
                    : factsPart.substr(start, semi - start);
                if (const std::size_t eq = fact.find('='); eq != std::string_view::npos) {
                    const std::string key = toLowerCopy(fact.substr(0, eq));
                    const std::string_view val = fact.substr(eq + 1);
                    if (key == "type") {
                        const std::string v = toLowerCopy(val);
                        if (v == "cdir" || v == "pdir")
                            return std::nullopt;
                        if (v == "dir")
                            e.type = EntryType::Directory;
                        else if (v == "os.unix=symlink" || v == "symlink")
                            e.type = EntryType::Symlink;
                        else
                            e.type = EntryType::File;
                    } else if (key == "size") {
                        std::uint64_t sz = 0;
                        auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), sz);
                        if (ec == std::errc() && ptr == val.data() + val.size())
                            e.size = sz;
                    } else if (key == "modify") {
                        e.modifiedTimeUnix = parseMlsdTime(val);
                    }
                }
                if (semi == std::string_view::npos)
                    break;
                start = semi + 1;
            }
            return e;
        }

        std::optional<Entry> parseUnixOrDosListLine(const Uri& dirUri, std::string_view rawLine) {
            const std::string line = trimCrLf(rawLine);
            if (line.empty() || line.starts_with("total "))
                return std::nullopt;

            // Unix format: drwxr-xr-x 2 user group 4096 Dec 19 15:00 filename
            if (line.size() > 10 &&
                (line[0] == '-' || line[0] == 'd' || line[0] == 'l' || line[0] == 'b' || line[0] == 'c')) {
                EntryType type = EntryType::File;
                if (line[0] == 'd')
                    type = EntryType::Directory;
                else if (line[0] == 'l')
                    type = EntryType::Symlink;

                // Tokenize first 8 whitespace-separated columns; column 9+ is filename (preserves spaces)
                std::size_t pos = 0;
                std::vector<std::string_view> cols;
                cols.reserve(8);
                while (cols.size() < 8 && pos < line.size()) {
                    while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos])))
                        ++pos;
                    if (pos >= line.size())
                        break;
                    const std::size_t start = pos;
                    while (pos < line.size() && !std::isspace(static_cast<unsigned char>(line[pos])))
                        ++pos;
                    cols.push_back(std::string_view(line).substr(start, pos - start));
                }
                if (cols.size() < 8)
                    return std::nullopt;
                while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos])))
                    ++pos;
                if (pos >= line.size())
                    return std::nullopt;

                std::string name = line.substr(pos);
                if (type == EntryType::Symlink) {
                    if (const std::size_t arrow = name.find(" -> "); arrow != std::string::npos)
                        name.resize(arrow);
                }
                if (name.empty() || name == "." || name == "..")
                    return std::nullopt;

                Entry e;
                e.name = name;
                e.uri = dirUri.withoutCredentials().child(name).toString(false);
                e.type = type;
                e.hidden = !name.empty() && name.front() == '.';
                if (type == EntryType::File) {
                    std::uint64_t sz = 0;
                    const auto szCol = cols[4];
                    auto [ptr, ec] = std::from_chars(szCol.data(), szCol.data() + szCol.size(), sz);
                    if (ec == std::errc() && ptr == szCol.data() + szCol.size())
                        e.size = sz;
                }
                return e;
            }

            // DOS/IIS format: 12-19-26  03:00PM       <DIR>          Games
            //                 12-19-26  03:00PM                12345 rom.bin
            if (line.size() > 20 && std::isdigit(static_cast<unsigned char>(line[0]))) {
                std::size_t pos = 0;
                auto nextToken = [&]() -> std::string_view {
                    while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos])))
                        ++pos;
                    const std::size_t start = pos;
                    while (pos < line.size() && !std::isspace(static_cast<unsigned char>(line[pos])))
                        ++pos;
                    return std::string_view(line).substr(start, pos - start);
                };
                (void)nextToken(); // date
                (void)nextToken(); // time
                const std::string_view sizeOrDir = nextToken();
                while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos])))
                    ++pos;
                if (pos >= line.size())
                    return std::nullopt;
                std::string name = line.substr(pos);
                if (name.empty() || name == "." || name == "..")
                    return std::nullopt;

                Entry e;
                e.name = name;
                e.uri = dirUri.withoutCredentials().child(name).toString(false);
                e.hidden = !name.empty() && name.front() == '.';
                if (sizeOrDir == "<DIR>") {
                    e.type = EntryType::Directory;
                } else {
                    e.type = EntryType::File;
                    std::uint64_t sz = 0;
                    auto [ptr, ec] = std::from_chars(
                        sizeOrDir.data(), sizeOrDir.data() + sizeOrDir.size(), sz
                    );
                    if (ec == std::errc() && ptr == sizeOrDir.data() + sizeOrDir.size())
                        e.size = sz;
                }
                return e;
            }

            return std::nullopt;
        }
    }

    std::vector<Entry> parseFtpListing(const Uri& dirUri, const std::string& raw, bool isMlsd) {
        std::vector<Entry> out;
        std::istringstream ss(raw);
        std::string line;
        while (std::getline(ss, line)) {
            auto entry = isMlsd ? parseMlsdLine(dirUri, line) : parseUnixOrDosListLine(dirUri, line);
            if (entry)
                out.push_back(std::move(*entry));
        }
        std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
            if (a.isDirectory() != b.isDirectory())
                return a.isDirectory() > b.isDirectory();
            return toLowerCopy(a.name) < toLowerCopy(b.name);
        });
        return out;
    }

} // namespace kitfs::detail
