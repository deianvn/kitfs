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
        std::string xmlUnescape(std::string_view input) {
            std::string out;
            out.reserve(input.size());
            for (std::size_t i = 0; i < input.size(); ++i) {
                if (input[i] == '&') {
                    const std::size_t semi = input.find(';', i + 1);
                    if (semi != std::string_view::npos && semi - i <= 10) {
                        const std::string_view entity = input.substr(i + 1, semi - i - 1);
                        if (entity == "amp") { out.push_back('&'); i = semi; continue; }
                        if (entity == "lt") { out.push_back('<'); i = semi; continue; }
                        if (entity == "gt") { out.push_back('>'); i = semi; continue; }
                        if (entity == "quot") { out.push_back('"'); i = semi; continue; }
                        if (entity == "apos") { out.push_back('\''); i = semi; continue; }
                        if (entity.size() >= 2 && entity[0] == '#') {
                            unsigned int codepoint = 0;
                            int base = 10;
                            std::string_view num = entity.substr(1);
                            if (!num.empty() && (num[0] == 'x' || num[0] == 'X')) {
                                base = 16;
                                num.remove_prefix(1);
                            }
                            auto [ptr, ec] = std::from_chars(num.data(), num.data() + num.size(), codepoint, base);
                            if (ec == std::errc() && ptr == num.data() + num.size() && codepoint < 128) {
                                out.push_back(static_cast<char>(codepoint));
                                i = semi;
                                continue;
                            }
                        }
                    }
                }
                out.push_back(input[i]);
            }
            return out;
        }

        std::string trimWhitespace(std::string_view sv) {
            while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())))
                sv.remove_prefix(1);
            while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())))
                sv.remove_suffix(1);
            return std::string(sv);
        }

        // Extracts tag local name (stripping optional namespace prefix "d:" / "lp1:") in lowercase.
        std::string tagLocalName(std::string_view rawTag) {
            if (const std::size_t colon = rawTag.rfind(':'); colon != std::string_view::npos)
                rawTag = rawTag.substr(colon + 1);
            return toLowerCopy(rawTag);
        }

        // Finds all direct or nested elements matching `localName` (non-overlapping), returning their inner XML.
        std::vector<std::string_view> extractElements(std::string_view xml, std::string_view localName) {
            std::vector<std::string_view> results;
            const std::string target = toLowerCopy(localName);
            std::size_t pos = 0;

            while (pos < xml.size()) {
                const std::size_t lt = xml.find('<', pos);
                if (lt == std::string_view::npos)
                    break;
                if (lt + 1 >= xml.size())
                    break;
                // Skip comments, processing instructions, CDATA, closing tags
                if (xml[lt + 1] == '!' || xml[lt + 1] == '?' || xml[lt + 1] == '/') {
                    const std::size_t gt = xml.find('>', lt + 1);
                    if (gt == std::string_view::npos)
                        break;
                    pos = gt + 1;
                    continue;
                }

                const std::size_t gt = xml.find('>', lt + 1);
                if (gt == std::string_view::npos)
                    break;

                // Extract opening tag name
                std::size_t nameEnd = lt + 1;
                while (nameEnd < gt && !std::isspace(static_cast<unsigned char>(xml[nameEnd])) &&
                       xml[nameEnd] != '/') {
                    ++nameEnd;
                }
                const std::string_view rawName = xml.substr(lt + 1, nameEnd - (lt + 1));
                const bool selfClosing = (gt > lt + 1 && xml[gt - 1] == '/');

                if (tagLocalName(rawName) != target) {
                    pos = gt + 1;
                    continue;
                }

                if (selfClosing) {
                    results.emplace_back();
                    pos = gt + 1;
                    continue;
                }

                // Scan for matching closing tag (tracking nesting of same localName)
                int depth = 1;
                std::size_t scan = gt + 1;
                std::size_t closeStart = std::string_view::npos;
                std::size_t afterClose = xml.size();

                while (scan < xml.size() && depth > 0) {
                    const std::size_t nextLt = xml.find('<', scan);
                    if (nextLt == std::string_view::npos)
                        break;
                    const std::size_t nextGt = xml.find('>', nextLt + 1);
                    if (nextGt == std::string_view::npos)
                        break;

                    if (nextLt + 1 < xml.size() && xml[nextLt + 1] == '/') {
                        std::size_t cEnd = nextLt + 2;
                        while (cEnd < nextGt && !std::isspace(static_cast<unsigned char>(xml[cEnd])))
                            ++cEnd;
                        if (tagLocalName(xml.substr(nextLt + 2, cEnd - (nextLt + 2))) == target) {
                            --depth;
                            if (depth == 0) {
                                closeStart = nextLt;
                                afterClose = nextGt + 1;
                                break;
                            }
                        }
                    } else if (nextLt + 1 < xml.size() && xml[nextLt + 1] != '!' && xml[nextLt + 1] != '?') {
                        const bool innerSelfClosing = (nextGt > nextLt + 1 && xml[nextGt - 1] == '/');
                        if (!innerSelfClosing) {
                            std::size_t oEnd = nextLt + 1;
                            while (oEnd < nextGt && !std::isspace(static_cast<unsigned char>(xml[oEnd])) &&
                                   xml[oEnd] != '/') {
                                ++oEnd;
                            }
                            if (tagLocalName(xml.substr(nextLt + 1, oEnd - (nextLt + 1))) == target)
                                ++depth;
                        }
                    }
                    scan = nextGt + 1;
                }

                if (closeStart != std::string_view::npos) {
                    results.push_back(xml.substr(gt + 1, closeStart - (gt + 1)));
                    pos = afterClose;
                } else {
                    pos = gt + 1;
                }
            }
            return results;
        }

        std::optional<std::string> extractFirstText(std::string_view xml, std::string_view localName) {
            auto elems = extractElements(xml, localName);
            if (elems.empty())
                return std::nullopt;
            return trimWhitespace(xmlUnescape(elems.front()));
        }

        bool hasElement(std::string_view xml, std::string_view localName) {
            return !extractElements(xml, localName).empty();
        }

        std::optional<std::int64_t> parseHttpDate(std::string_view dateStr) {
            std::string s = trimWhitespace(dateStr);
            if (s.empty())
                return std::nullopt;

            std::tm tm {};
            // RFC 1123: "Sat, 19 Dec 2026 15:05:11 GMT"
            std::istringstream ss(s);
            ss.imbue(std::locale::classic());
            ss >> std::get_time(&tm, "%a, %d %b %Y %H:%M:%S");
            if (!ss.fail()) {
#if defined(_WIN32)
                return static_cast<std::int64_t>(_mkgmtime(&tm));
#else
                return static_cast<std::int64_t>(timegm(&tm));
#endif
            }

            // ISO 8601: "2026-12-19T15:05:11Z"
            std::tm isoTm {};
            std::istringstream iso(s);
            iso.imbue(std::locale::classic());
            iso >> std::get_time(&isoTm, "%Y-%m-%dT%H:%M:%S");
            if (!iso.fail()) {
#if defined(_WIN32)
                return static_cast<std::int64_t>(_mkgmtime(&isoTm));
#else
                return static_cast<std::int64_t>(timegm(&isoTm));
#endif
            }
            return std::nullopt;
        }

        std::string extractPathFromHref(std::string_view href) {
            std::string decodedHref = trimWhitespace(href);
            // If full URL (http://host/path), extract path portion
            if (const std::size_t schemePos = decodedHref.find("://"); schemePos != std::string::npos) {
                const std::size_t slashPos = decodedHref.find('/', schemePos + 3);
                if (slashPos == std::string::npos)
                    decodedHref = "/";
                else
                    decodedHref = decodedHref.substr(slashPos);
            }
            if (const std::size_t qPos = decodedHref.find('?'); qPos != std::string::npos)
                decodedHref.resize(qPos);
            return Uri::normalizePath(Uri::percentDecode(decodedHref));
        }
    }

    std::vector<Entry> parseWebDavListing(const Uri& target, const std::string& responseBody, int depth) {
        std::vector<Entry> entries;
        const auto responses = extractElements(responseBody, "response");
        const std::string baseNormalizedPath = target.path();

        for (std::string_view respXml : responses) {
            auto hrefOpt = extractFirstText(respXml, "href");
            if (!hrefOpt)
                continue;

            const std::string normPath = extractPathFromHref(*hrefOpt);
            if (depth > 0 && normPath == baseNormalizedPath)
                continue;

            // Choose the 200 OK propstat if multiple exist
            std::string_view chosenProp;
            const auto propstats = extractElements(respXml, "propstat");
            for (std::string_view ps : propstats) {
                auto statusText = extractFirstText(ps, "status");
                if (!statusText || statusText->find(" 200 ") != std::string::npos) {
                    auto props = extractElements(ps, "prop");
                    if (!props.empty()) {
                        chosenProp = props.front();
                        break;
                    }
                }
            }
            if (chosenProp.empty()) {
                auto props = extractElements(respXml, "prop");
                if (!props.empty())
                    chosenProp = props.front();
            }

            const Uri entryUri = target.withoutCredentials().withPath(normPath);
            Entry e;
            e.uri = entryUri.toString(false);
            e.name = entryUri.filename();
            if (e.name.empty())
                e.name = "/";
            e.hidden = !e.name.empty() && e.name.front() == '.';

            bool isCollection = false;
            auto resTypes = extractElements(chosenProp, "resourcetype");
            if (!resTypes.empty() && hasElement(resTypes.front(), "collection"))
                isCollection = true;
            if (!isCollection && !hrefOpt->empty() && hrefOpt->back() == '/')
                isCollection = true;

            e.type = isCollection ? EntryType::Directory : EntryType::File;

            if (!isCollection) {
                if (auto lenStr = extractFirstText(chosenProp, "getcontentlength"); lenStr) {
                    std::uint64_t sz = 0;
                    auto [ptr, ec] = std::from_chars(lenStr->data(), lenStr->data() + lenStr->size(), sz);
                    if (ec == std::errc() && ptr == lenStr->data() + lenStr->size())
                        e.size = sz;
                }
            }
            if (auto mtimeStr = extractFirstText(chosenProp, "getlastmodified"); mtimeStr)
                e.modifiedTimeUnix = parseHttpDate(*mtimeStr);
            if (auto mime = extractFirstText(chosenProp, "getcontenttype"); mime)
                e.mimeType = *mime;

            entries.push_back(std::move(e));
        }

        if (depth > 0) {
            std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
                if (a.isDirectory() != b.isDirectory())
                    return a.isDirectory() > b.isDirectory();
                return toLowerCopy(a.name) < toLowerCopy(b.name);
            });
        }

        return entries;
    }

} // namespace kitfs::detail
