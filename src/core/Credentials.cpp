#include "kitfs/Credentials.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <random>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace kitfs {

    namespace {

        constexpr std::array<std::uint8_t, 8> kVaultMagic {
            'K', 'F', 'C', 'V', '1', '\0', '\0', '\0'
        };
        constexpr std::size_t kSaltLen = 16;
        constexpr std::size_t kMacLen = 32;

        // Compact self-contained SHA-256 (FIPS 180-4) for vault stream key derivation & integrity MAC.
        class Sha256 {
        public:
            Sha256() { reset(); }

            void reset() {
                state_ = {
                    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
                };
                bitLen_ = 0;
                bufLen_ = 0;
            }

            void update(const std::uint8_t* data, std::size_t len) {
                for (std::size_t i = 0; i < len; ++i) {
                    buf_[bufLen_++] = data[i];
                    if (bufLen_ == 64) {
                        transform(buf_.data());
                        bitLen_ += 512;
                        bufLen_ = 0;
                    }
                }
            }

            void update(std::string_view text) {
                update(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
            }

            std::array<std::uint8_t, 32> finish() {
                const std::uint64_t totalBits = bitLen_ + static_cast<std::uint64_t>(bufLen_) * 8u;
                buf_[bufLen_++] = 0x80u;
                if (bufLen_ > 56) {
                    while (bufLen_ < 64) buf_[bufLen_++] = 0;
                    transform(buf_.data());
                    bufLen_ = 0;
                }
                while (bufLen_ < 56) buf_[bufLen_++] = 0;
                for (int i = 7; i >= 0; --i) {
                    buf_[bufLen_++] = static_cast<std::uint8_t>((totalBits >> (i * 8)) & 0xFFu);
                }
                transform(buf_.data());

                std::array<std::uint8_t, 32> out {};
                for (std::size_t i = 0; i < 8; ++i) {
                    out[i * 4 + 0] = static_cast<std::uint8_t>((state_[i] >> 24) & 0xFFu);
                    out[i * 4 + 1] = static_cast<std::uint8_t>((state_[i] >> 16) & 0xFFu);
                    out[i * 4 + 2] = static_cast<std::uint8_t>((state_[i] >> 8) & 0xFFu);
                    out[i * 4 + 3] = static_cast<std::uint8_t>(state_[i] & 0xFFu);
                }
                return out;
            }

        private:
            static constexpr std::uint32_t rotr(std::uint32_t x, unsigned n) noexcept {
                return (x >> n) | (x << (32u - n));
            }

            void transform(const std::uint8_t block[64]) {
                static constexpr std::array<std::uint32_t, 64> k {
                    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
                    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
                    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
                    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
                    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
                    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
                    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
                    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
                };

                std::array<std::uint32_t, 64> w {};
                for (std::size_t i = 0; i < 16; ++i) {
                    w[i] = (static_cast<std::uint32_t>(block[i * 4 + 0]) << 24) |
                           (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                           (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                           static_cast<std::uint32_t>(block[i * 4 + 3]);
                }
                for (std::size_t i = 16; i < 64; ++i) {
                    const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
                    const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
                    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
                }

                std::uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
                std::uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];

                for (std::size_t i = 0; i < 64; ++i) {
                    const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                    const std::uint32_t ch = (e & f) ^ ((~e) & g);
                    const std::uint32_t temp1 = h + S1 + ch + k[i] + w[i];
                    const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                    const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
                    const std::uint32_t temp2 = S0 + maj;

                    h = g; g = f; f = e; e = d + temp1;
                    d = c; c = b; b = a; a = temp1 + temp2;
                }

                state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
                state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
            }

            std::array<std::uint32_t, 8> state_ {};
            std::array<std::uint8_t, 64> buf_ {};
            std::uint64_t bitLen_ { 0 };
            std::size_t bufLen_ { 0 };
        };

        std::array<std::uint8_t, 32> deriveVaultMasterKey() {
            // Mix fixed domain separator + current user identity so vault is scoped cleanly.
            Sha256 sha;
            sha.update("kitfs-credential-vault-v1::local-seal::9f4e2a17c6b8");
            if (const char* user = std::getenv("USER"); user && user[0] != '\0') {
                sha.update("::u:");
                sha.update(user);
            } else if (const char* username = std::getenv("USERNAME"); username && username[0] != '\0') {
                sha.update("::u:");
                sha.update(username);
            }
            return sha.finish();
        }

        void applyKeystream(
            std::vector<std::uint8_t>& buffer,
            const std::array<std::uint8_t, 32>& masterKey,
            const std::array<std::uint8_t, kSaltLen>& salt
        ) {
            std::uint32_t counter = 0;
            std::size_t offset = 0;
            while (offset < buffer.size()) {
                Sha256 sha;
                sha.update("CTR");
                sha.update(masterKey.data(), masterKey.size());
                sha.update(salt.data(), salt.size());
                const std::array<std::uint8_t, 4> ctrBytes {
                    static_cast<std::uint8_t>((counter >> 24) & 0xFFu),
                    static_cast<std::uint8_t>((counter >> 16) & 0xFFu),
                    static_cast<std::uint8_t>((counter >> 8) & 0xFFu),
                    static_cast<std::uint8_t>(counter & 0xFFu)
                };
                sha.update(ctrBytes.data(), ctrBytes.size());
                const auto block = sha.finish();
                const std::size_t n = std::min<std::size_t>(block.size(), buffer.size() - offset);
                for (std::size_t i = 0; i < n; ++i) {
                    buffer[offset + i] ^= block[i];
                }
                offset += n;
                ++counter;
            }
        }

        std::array<std::uint8_t, kMacLen> computeVaultMac(
            const std::array<std::uint8_t, 32>& masterKey,
            const std::array<std::uint8_t, kSaltLen>& salt,
            const std::vector<std::uint8_t>& ciphertext
        ) {
            Sha256 sha;
            sha.update("MAC");
            sha.update(masterKey.data(), masterKey.size());
            sha.update(kVaultMagic.data(), kVaultMagic.size());
            sha.update(salt.data(), salt.size());
            if (!ciphertext.empty()) {
                sha.update(ciphertext.data(), ciphertext.size());
            }
            return sha.finish();
        }

        void appendU32(std::vector<std::uint8_t>& out, std::uint32_t v) {
            out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
            out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
            out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
            out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
        }

        void appendStr(std::vector<std::uint8_t>& out, const std::string& s) {
            appendU32(out, static_cast<std::uint32_t>(s.size()));
            out.insert(out.end(), s.begin(), s.end());
        }

        bool readU32(const std::vector<std::uint8_t>& in, std::size_t& pos, std::uint32_t& out) {
            if (pos + 4 > in.size()) return false;
            out = (static_cast<std::uint32_t>(in[pos + 0]) << 24) |
                  (static_cast<std::uint32_t>(in[pos + 1]) << 16) |
                  (static_cast<std::uint32_t>(in[pos + 2]) << 8) |
                  static_cast<std::uint32_t>(in[pos + 3]);
            pos += 4;
            return true;
        }

        bool readStr(const std::vector<std::uint8_t>& in, std::size_t& pos, std::string& out) {
            std::uint32_t len = 0;
            if (!readU32(in, pos, len)) return false;
            if (len > 16384u || pos + len > in.size()) return false;
            out.assign(reinterpret_cast<const char*>(in.data() + pos), len);
            pos += len;
            return true;
        }

    } // namespace

    Result<void> CredentialStore::enablePersistence(std::filesystem::path storageFile) {
        if (storageFile.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "Credential storage path cannot be empty");
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            persistPath = std::move(storageFile);
        }
        return load();
    }

    void CredentialStore::disablePersistence() {
        std::lock_guard<std::mutex> lock(mutex);
        persistPath.reset();
    }

    bool CredentialStore::isPersistenceEnabled() const {
        std::lock_guard<std::mutex> lock(mutex);
        return persistPath.has_value();
    }

    std::optional<std::filesystem::path> CredentialStore::storagePath() const {
        std::lock_guard<std::mutex> lock(mutex);
        return persistPath;
    }

    Result<void> CredentialStore::load() {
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

        std::ifstream ifs(path, std::ios::binary);
        if (!ifs) {
            return Error::make(ErrorCode::IoError, "Unable to open credential vault: " + path.string());
        }
        std::vector<std::uint8_t> raw(
            (std::istreambuf_iterator<char>(ifs)),
            std::istreambuf_iterator<char>()
        );
        const std::size_t headerSize = kVaultMagic.size() + kSaltLen + kMacLen;
        if (raw.size() < headerSize ||
            std::memcmp(raw.data(), kVaultMagic.data(), kVaultMagic.size()) != 0) {
            return Error::make(ErrorCode::IoError, "Invalid credential vault header");
        }

        std::array<std::uint8_t, kSaltLen> salt {};
        std::memcpy(salt.data(), raw.data() + kVaultMagic.size(), kSaltLen);

        std::array<std::uint8_t, kMacLen> storedMac {};
        std::memcpy(storedMac.data(), raw.data() + kVaultMagic.size() + kSaltLen, kMacLen);

        std::vector<std::uint8_t> payload(raw.begin() + static_cast<std::ptrdiff_t>(headerSize), raw.end());
        const auto masterKey = deriveVaultMasterKey();
        const auto expectedMac = computeVaultMac(masterKey, salt, payload);

        std::uint8_t macDiff = 0;
        for (std::size_t i = 0; i < kMacLen; ++i) {
            macDiff |= static_cast<std::uint8_t>(storedMac[i] ^ expectedMac[i]);
        }
        if (macDiff != 0) {
            return Error::make(ErrorCode::IoError, "Credential vault integrity check failed");
        }

        applyKeystream(payload, masterKey, salt);

        std::size_t pos = 0;
        std::uint32_t count = 0;
        if (!readU32(payload, pos, count) || count > 4096u) {
            return Error::make(ErrorCode::IoError, "Corrupted credential vault payload");
        }

        std::unordered_map<std::string, StoredEntry> loaded;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::string key;
            Credentials creds;
            if (!readStr(payload, pos, key) ||
                !readStr(payload, pos, creds.username) ||
                !readStr(payload, pos, creds.password) ||
                !readStr(payload, pos, creds.domain) ||
                pos >= payload.size()) {
                return Error::make(ErrorCode::IoError, "Truncated credential vault record");
            }
            creds.anonymous = (payload[pos++] != 0);
            if (!key.empty()) {
                loaded[std::move(key)] = StoredEntry { std::move(creds), true };
            }
        }

        std::lock_guard<std::mutex> lock(mutex);
        for (auto& [k, v] : loaded) {
            entries[k] = std::move(v);
        }
        return Result<void>::success();
    }

    Result<void> CredentialStore::save() const {
        std::lock_guard<std::mutex> lock(mutex);
        return saveLocked();
    }

    Result<void> CredentialStore::saveLocked() const {
        if (!persistPath.has_value()) {
            return Result<void>::success();
        }
        const auto& path = *persistPath;

        std::error_code ec;
        if (path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec) {
                return Error::make(ErrorCode::IoError, "Failed to create credential vault dir: " + ec.message());
            }
        }

        std::vector<std::pair<std::string, Credentials>> toSave;
        for (const auto& [k, v] : entries) {
            if (v.persistent && !k.empty()) {
                toSave.emplace_back(k, v.credentials);
            }
        }
        std::sort(
            toSave.begin(),
            toSave.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; }
        );

        std::vector<std::uint8_t> plain;
        appendU32(plain, static_cast<std::uint32_t>(toSave.size()));
        for (const auto& [key, creds] : toSave) {
            appendStr(plain, key);
            appendStr(plain, creds.username);
            appendStr(plain, creds.password);
            appendStr(plain, creds.domain);
            plain.push_back(creds.anonymous ? 1u : 0u);
        }

        std::array<std::uint8_t, kSaltLen> salt {};
        std::random_device rd;
        const auto nowTicks = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()
        );
        for (std::size_t i = 0; i < kSaltLen; ++i) {
            salt[i] = static_cast<std::uint8_t>(
                (rd() ^ static_cast<unsigned>((nowTicks >> ((i % 8) * 8)) & 0xFFu)) & 0xFFu
            );
        }

        const auto masterKey = deriveVaultMasterKey();
        applyKeystream(plain, masterKey, salt);
        const auto mac = computeVaultMac(masterKey, salt, plain);

        auto tmpPath = path;
        tmpPath += ".tmp";

        {
            std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
            if (!ofs) {
                return Error::make(ErrorCode::IoError, "Unable to write credential vault temp file");
            }
            ofs.write(reinterpret_cast<const char*>(kVaultMagic.data()), static_cast<std::streamsize>(kVaultMagic.size()));
            ofs.write(reinterpret_cast<const char*>(salt.data()), static_cast<std::streamsize>(salt.size()));
            ofs.write(reinterpret_cast<const char*>(mac.data()), static_cast<std::streamsize>(mac.size()));
            if (!plain.empty()) {
                ofs.write(reinterpret_cast<const char*>(plain.data()), static_cast<std::streamsize>(plain.size()));
            }
            ofs.flush();
            if (!ofs) {
                std::filesystem::remove(tmpPath, ec);
                return Error::make(ErrorCode::IoError, "Failed while writing credential vault");
            }
        }

#if !defined(_WIN32)
        ::chmod(tmpPath.c_str(), S_IRUSR | S_IWUSR); // 0600 owner read/write only
#endif
        std::filesystem::rename(tmpPath, path, ec);
        if (ec) {
            std::filesystem::remove(tmpPath, ec);
            return Error::make(ErrorCode::IoError, "Failed to finalize credential vault: " + ec.message());
        }
        return Result<void>::success();
    }

    void CredentialStore::set(const std::string& endpointKey, Credentials creds, bool persist) {
        std::lock_guard<std::mutex> lock(mutex);
        const bool hadPersisted = entries.count(endpointKey) > 0 && entries[endpointKey].persistent;
        entries[endpointKey] = StoredEntry { std::move(creds), persist };
        if (persistPath.has_value() && (persist || hadPersisted)) {
            (void)saveLocked();
        }
    }

    void CredentialStore::setForUri(const Uri& uri, Credentials creds, bool persist) {
        std::lock_guard<std::mutex> lock(mutex);
        const std::string ep = uri.endpointKey();
        const std::string hostEp = uri.hostEndpointKey();

        bool needsSave = persist;
        if (const auto it = entries.find(ep); it != entries.end() && it->second.persistent) {
            needsSave = true;
        }
        entries[ep] = StoredEntry { creds, persist };

        if (ep != hostEp) {
            const auto hostIt = entries.find(hostEp);
            if (hostIt == entries.end()) {
                entries.emplace(hostEp, StoredEntry { std::move(creds), persist });
            } else if (persist) {
                hostIt->second = StoredEntry { std::move(creds), true };
            }
        }

        if (persistPath.has_value() && needsSave) {
            (void)saveLocked();
        }
    }

    std::optional<Credentials> CredentialStore::get(const std::string& endpointKey) const {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = entries.find(endpointKey);
        if (it != entries.end())
            return it->second.credentials;
        return std::nullopt;
    }

    std::optional<Credentials> CredentialStore::findForUri(const Uri& uri) const {
        std::lock_guard<std::mutex> lock(mutex);
        if (const auto it = entries.find(uri.endpointKey()); it != entries.end())
            return it->second.credentials;
        if (const auto it = entries.find(uri.hostEndpointKey()); it != entries.end())
            return it->second.credentials;
        return std::nullopt;
    }

    bool CredentialStore::isPersisted(const std::string& endpointKey) const {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = entries.find(endpointKey);
        return it != entries.end() && it->second.persistent;
    }

    bool CredentialStore::hasSavedCredentialsForUri(const Uri& uri) const {
        std::lock_guard<std::mutex> lock(mutex);
        if (const auto it = entries.find(uri.endpointKey()); it != entries.end())
            return it->second.persistent;
        if (const auto it = entries.find(uri.hostEndpointKey()); it != entries.end() && it->second.persistent)
            return true;
        return false;
    }

    std::vector<std::string> CredentialStore::persistedEndpointKeys() const {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<std::string> out;
        for (const auto& [k, v] : entries) {
            if (v.persistent) out.push_back(k);
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    void CredentialStore::remove(const std::string& endpointKey) {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = entries.find(endpointKey);
        if (it == entries.end()) return;
        const bool wasPersisted = it->second.persistent;
        entries.erase(it);
        if (persistPath.has_value() && wasPersisted) {
            (void)saveLocked();
        }
    }

    void CredentialStore::removeForUri(const Uri& uri) {
        std::lock_guard<std::mutex> lock(mutex);
        bool changedPersisted = false;
        if (const auto it = entries.find(uri.endpointKey()); it != entries.end()) {
            changedPersisted |= it->second.persistent;
            entries.erase(it);
        }
        if (uri.endpointKey() != uri.hostEndpointKey()) {
            if (const auto it = entries.find(uri.hostEndpointKey()); it != entries.end()) {
                changedPersisted |= it->second.persistent;
                entries.erase(it);
            }
        }
        if (persistPath.has_value() && changedPersisted) {
            (void)saveLocked();
        }
    }

    void CredentialStore::clear(bool clearPersisted) {
        std::lock_guard<std::mutex> lock(mutex);
        if (clearPersisted) {
            entries.clear();
            if (persistPath.has_value()) {
                (void)saveLocked();
            }
        } else {
            for (auto it = entries.begin(); it != entries.end();) {
                if (!it->second.persistent) {
                    it = entries.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

} // namespace kitfs
