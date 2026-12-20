#include "kitfs/Favourites.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <sstream>

namespace kitfs {

    namespace {

        std::string escapeLineField(std::string_view s) {
            std::string out;
            out.reserve(s.size());
            for (char ch : s) {
                if (ch == '\\') out += "\\\\";
                else if (ch == '\t') out += "\\t";
                else if (ch == '\n') out += "\\n";
                else if (ch == '\r') out += "\\r";
                else out.push_back(ch);
            }
            return out;
        }

        std::string unescapeLineField(std::string_view s) {
            std::string out;
            out.reserve(s.size());
            for (std::size_t i = 0; i < s.size(); ++i) {
                if (s[i] == '\\' && i + 1 < s.size()) {
                    const char next = s[++i];
                    if (next == 't') out.push_back('\t');
                    else if (next == 'n') out.push_back('\n');
                    else if (next == 'r') out.push_back('\r');
                    else out.push_back(next);
                } else {
                    out.push_back(s[i]);
                }
            }
            return out;
        }

    } // namespace

    std::string FavouriteStore::deriveLabel(const Uri& uri) {
        const std::string base = uri.filename();
        if (!base.empty()) {
            return base;
        }
        if (uri.isRemote() && !uri.host().empty()) {
            return uri.host();
        }
        if (uri.isLocal()) {
            return "Root (/)";
        }
        return uri.displayString();
    }

    std::string FavouriteStore::makeId(std::string_view canonicalUri) {
        std::uint64_t h = 14695981039346656037ULL;
        for (unsigned char c : canonicalUri) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out = "fav_";
        out.reserve(20);
        for (int i = 15; i >= 0; --i) {
            out.push_back(kHex[(h >> (i * 4)) & 0xFu]);
        }
        return out;
    }

    Result<void> FavouriteStore::enablePersistence(std::filesystem::path storageFile) {
        if (storageFile.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "Favourites storage path cannot be empty");
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            persistPath = std::move(storageFile);
        }
        return load();
    }

    void FavouriteStore::disablePersistence() {
        std::lock_guard<std::mutex> lock(mutex);
        persistPath.reset();
    }

    bool FavouriteStore::isPersistenceEnabled() const {
        std::lock_guard<std::mutex> lock(mutex);
        return persistPath.has_value();
    }

    std::optional<std::filesystem::path> FavouriteStore::storagePath() const {
        std::lock_guard<std::mutex> lock(mutex);
        return persistPath;
    }

    Result<void> FavouriteStore::load() {
        std::filesystem::path path;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!persistPath.has_value()) {
                return Result<void>::success();
            }
            path = *persistPath;
        }

        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) {
            return Result<void>::success();
        }

        std::ifstream ifs(path);
        if (!ifs) {
            return Error::make(ErrorCode::IoError, "Unable to read favourites file: " + path.string());
        }

        std::vector<FavouriteFolder> loaded;
        std::string line;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line.front() == '#') continue;

            const auto tab1 = line.find('\t');
            if (tab1 == std::string::npos) continue;
            const auto tab2 = line.find('\t', tab1 + 1);

            std::string label;
            std::string uriStr;
            if (tab2 != std::string::npos) {
                label = unescapeLineField(std::string_view(line).substr(tab1 + 1, tab2 - tab1 - 1));
                uriStr = unescapeLineField(std::string_view(line).substr(tab2 + 1));
            } else {
                label = unescapeLineField(std::string_view(line).substr(0, tab1));
                uriStr = unescapeLineField(std::string_view(line).substr(tab1 + 1));
            }

            auto parsed = Uri::parse(uriStr);
            if (!parsed) continue;
            const std::string canonical = parsed->withoutCredentials().toString(false);

            bool dup = false;
            for (const auto& e : loaded) {
                if (e.uri == canonical) {
                    dup = true;
                    break;
                }
            }
            if (dup) continue;

            FavouriteFolder fav;
            fav.id = makeId(canonical);
            fav.label = label.empty() ? deriveLabel(*parsed) : std::move(label);
            fav.uri = canonical;
            fav.protocol = parsed->protocol();
            loaded.push_back(std::move(fav));
        }

        std::lock_guard<std::mutex> lock(mutex);
        items = std::move(loaded);
        return Result<void>::success();
    }

    Result<void> FavouriteStore::save() const {
        std::lock_guard<std::mutex> lock(mutex);
        return saveLocked();
    }

    Result<void> FavouriteStore::saveLocked() const {
        if (!persistPath.has_value()) {
            return Result<void>::success();
        }
        const auto& path = *persistPath;

        std::error_code ec;
        if (path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec) {
                return Error::make(ErrorCode::IoError, "Failed to create favourites dir: " + ec.message());
            }
        }

        auto tmpPath = path;
        tmpPath += ".tmp";
        {
            std::ofstream ofs(tmpPath, std::ios::trunc);
            if (!ofs) {
                return Error::make(ErrorCode::IoError, "Failed to write favourites temp file");
            }
            ofs << "# KitFS Favourites v1 (id<TAB>label<TAB>uri)\n";
            for (const auto& fav : items) {
                ofs << escapeLineField(fav.id) << '\t'
                    << escapeLineField(fav.label) << '\t'
                    << escapeLineField(fav.uri) << '\n';
            }
            ofs.flush();
            if (!ofs) {
                std::filesystem::remove(tmpPath, ec);
                return Error::make(ErrorCode::IoError, "I/O error writing favourites file");
            }
        }

        std::filesystem::rename(tmpPath, path, ec);
        if (ec) {
            std::filesystem::remove(tmpPath, ec);
            return Error::make(ErrorCode::IoError, "Failed to finalize favourites file: " + ec.message());
        }
        return Result<void>::success();
    }

    Result<bool> FavouriteStore::add(const Uri& folderUri, std::string label) {
        if (!folderUri.isValid()) {
            return Error::make(ErrorCode::InvalidUri, "Cannot favourite an invalid URI");
        }
        const Uri clean = folderUri.withoutCredentials();
        const std::string canonical = clean.toString(false);

        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& existing : items) {
            if (existing.uri == canonical) {
                return false;
            }
        }

        FavouriteFolder fav;
        fav.id = makeId(canonical);
        fav.label = label.empty() ? deriveLabel(clean) : std::move(label);
        fav.uri = canonical;
        fav.protocol = clean.protocol();
        items.push_back(std::move(fav));

        if (persistPath.has_value()) {
            auto saveRes = saveLocked();
            if (!saveRes) return saveRes.error();
        }
        return true;
    }

    bool FavouriteStore::removeByUri(const Uri& folderUri) {
        if (!folderUri.isValid()) return false;
        const std::string canonical = folderUri.withoutCredentials().toString(false);

        std::lock_guard<std::mutex> lock(mutex);
        const auto before = items.size();
        items.erase(
            std::remove_if(items.begin(), items.end(), [&](const FavouriteFolder& f) {
                return f.uri == canonical;
            }),
            items.end()
        );
        const bool removed = items.size() != before;
        if (removed && persistPath.has_value()) {
            (void)saveLocked();
        }
        return removed;
    }

    bool FavouriteStore::removeById(std::string_view id) {
        std::lock_guard<std::mutex> lock(mutex);
        const auto before = items.size();
        items.erase(
            std::remove_if(items.begin(), items.end(), [&](const FavouriteFolder& f) {
                return f.id == id;
            }),
            items.end()
        );
        const bool removed = items.size() != before;
        if (removed && persistPath.has_value()) {
            (void)saveLocked();
        }
        return removed;
    }

    bool FavouriteStore::isFavourite(const Uri& folderUri) const {
        if (!folderUri.isValid()) return false;
        const std::string canonical = folderUri.withoutCredentials().toString(false);

        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& f : items) {
            if (f.uri == canonical) return true;
        }
        return false;
    }

    Result<bool> FavouriteStore::toggle(const Uri& folderUri, std::string label) {
        if (!folderUri.isValid()) {
            return Error::make(ErrorCode::InvalidUri, "Cannot toggle favourite for invalid URI");
        }
        const Uri clean = folderUri.withoutCredentials();
        const std::string canonical = clean.toString(false);

        std::lock_guard<std::mutex> lock(mutex);
        for (auto it = items.begin(); it != items.end(); ++it) {
            if (it->uri == canonical) {
                items.erase(it);
                if (persistPath.has_value()) {
                    auto saveRes = saveLocked();
                    if (!saveRes) return saveRes.error();
                }
                return false;
            }
        }

        FavouriteFolder fav;
        fav.id = makeId(canonical);
        fav.label = label.empty() ? deriveLabel(clean) : std::move(label);
        fav.uri = canonical;
        fav.protocol = clean.protocol();
        items.push_back(std::move(fav));

        if (persistPath.has_value()) {
            auto saveRes = saveLocked();
            if (!saveRes) return saveRes.error();
        }
        return true;
    }

    std::vector<FavouriteFolder> FavouriteStore::list() const {
        std::lock_guard<std::mutex> lock(mutex);
        return items;
    }

    void FavouriteStore::clear() {
        std::lock_guard<std::mutex> lock(mutex);
        items.clear();
        if (persistPath.has_value()) {
            (void)saveLocked();
        }
    }

} // namespace kitfs
