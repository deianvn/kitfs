#include "kitfs/Discovery.hpp"

#include "discovery/Names.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace kitfs {
    using namespace discovery;

    namespace {

        bool isGenericServerName(std::string_view name, std::string_view host) {
            if (name.empty() || name == host) return true;
            const std::string lower = toLowerAscii(name);
            return lower.rfind("smb server", 0) == 0 ||
                lower.rfind("ftp server", 0) == 0 ||
                lower.rfind("ftps server", 0) == 0 ||
                lower.rfind("webdav server", 0) == 0 ||
                lower.rfind("webdavs server", 0) == 0;
        }

        // Runs multiple discovery strategies concurrently (e.g. Bonjour/mDNS + Active LAN Subnet Scan)
        // and streams discovered servers live as soon as any strategy finds them.
        class CompositeDiscoveryProvider final : public DiscoveryProvider {
        public:
            explicit CompositeDiscoveryProvider(std::vector<std::shared_ptr<DiscoveryProvider>> children)
                : providers_(std::move(children)) {}

            std::string name() const override { return "AutoLAN"; }

            std::vector<DiscoveredServer> discover(
                const std::vector<Protocol>& protocols,
                std::chrono::milliseconds timeout,
                const std::atomic<bool>& cancelFlag
            ) override {
                return discoverStreaming(protocols, timeout, cancelFlag, {});
            }

            std::vector<DiscoveredServer> discoverStreaming(
                const std::vector<Protocol>& protocols,
                std::chrono::milliseconds timeout,
                const std::atomic<bool>& cancelFlag,
                const DiscoveredServerCallback& onFound
            ) override {
                std::mutex outMutex;
                std::vector<DiscoveredServer> combined;
                std::vector<std::thread> workers;
                workers.reserve(providers_.size());

                for (const auto& prov : providers_) {
                    if (!prov) continue;
                    workers.emplace_back([&, prov]() {
                        auto found = prov->discoverStreaming(
                            protocols,
                            timeout,
                            cancelFlag,
                            [&](DiscoveredServer srv) {
                                if (onFound) onFound(srv);
                            }
                        );
                        std::lock_guard<std::mutex> lock(outMutex);
                        for (auto& s : found) {
                            combined.push_back(std::move(s));
                        }
                    });
                }

                for (auto& t : workers) {
                    if (t.joinable()) t.join();
                }
                return combined;
            }

        private:
            std::vector<std::shared_ptr<DiscoveryProvider>> providers_;
        };

    } // namespace

    std::shared_ptr<DiscoveryProvider> discovery::combineProviders(std::vector<std::shared_ptr<DiscoveryProvider>> providers) {
        return std::make_shared<CompositeDiscoveryProvider>(std::move(providers));
    }

    std::string DiscoveredServer::rootUri() const {
        const std::string connectHost = !host.empty() ? host : hostname;
        if (connectHost.empty()) return {};

        std::string out = schemeForProtocol(protocol) + "://" + connectHost;
        const std::uint16_t defPort = defaultPortForProtocol(protocol);
        if (port > 0 && port != defPort) {
            out += ":" + std::to_string(port);
        }
        out += normalizeServerPath(path);
        return out;
    }

    std::string DiscoveredServer::displayAddress() const {
        const std::string target = !host.empty() ? host : hostname;
        if (target.empty()) return {};
        std::string out = target;
        const std::uint16_t defPort = defaultPortForProtocol(protocol);
        if (port > 0 && port != defPort) {
            out += ":" + std::to_string(port);
        }
        if (!path.empty() && path != "/") {
            out += normalizeServerPath(path);
        }
        return out;
    }

    ServerDiscovery::ServerDiscovery()
        : provider_(createDefaultDiscoveryProvider()) {}

    ServerDiscovery::~ServerDiscovery() {
        stop();
    }

    void ServerDiscovery::setProvider(std::shared_ptr<DiscoveryProvider> provider) {
        std::lock_guard<std::mutex> lock(mutex_);
        provider_ = provider ? std::move(provider) : createDefaultDiscoveryProvider();
    }

    std::shared_ptr<DiscoveryProvider> ServerDiscovery::provider() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return provider_;
    }

    void ServerDiscovery::setProtocols(std::vector<Protocol> protocols) {
        std::lock_guard<std::mutex> lock(mutex_);
        protocols_ = std::move(protocols);
    }

    std::vector<Protocol> ServerDiscovery::protocols() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return protocols_;
    }

    std::vector<DiscoveredServer> ServerDiscovery::deduplicateAndSort(std::vector<DiscoveredServer> raw) {
        std::unordered_map<std::string, DiscoveredServer> byKey;
        for (auto& s : raw) {
            if (s.host.empty() && s.hostname.empty()) continue;
            const std::string uriKey = toLowerAscii(s.rootUri());
            if (uriKey.empty()) continue;
            auto it = byKey.find(uriKey);
            if (it == byKey.end()) {
                byKey.emplace(uriKey, std::move(s));
            } else {
                // Prefer friendly Bonjour/mDNS/NetBIOS names over generic "SMB Server (ip)" labels
                const bool curGeneric = isGenericServerName(it->second.name, it->second.host);
                const bool newGeneric = isGenericServerName(s.name, s.host);
                if (curGeneric && !newGeneric) {
                    it->second.name = s.name;
                    it->second.source = s.source;
                }
                if (it->second.hostname.empty() && !s.hostname.empty()) {
                    it->second.hostname = s.hostname;
                }
            }
        }

        std::vector<DiscoveredServer> out;
        out.reserve(byKey.size());
        for (auto& [_, s] : byKey) {
            if (s.name.empty()) {
                s.name = !s.hostname.empty() ? s.hostname : s.host;
            }
            out.push_back(std::move(s));
        }

        auto protoRank = [](Protocol p) -> int {
            switch (p) {
                case Protocol::Smb: return 0;
                case Protocol::Smbs: return 1;
                case Protocol::WebDavs: return 2;
                case Protocol::WebDav: return 3;
                case Protocol::Ftp: return 4;
                case Protocol::Ftps: return 5;
                default: return 6;
            }
        };

        std::sort(out.begin(), out.end(), [&](const DiscoveredServer& a, const DiscoveredServer& b) {
            const int ra = protoRank(a.protocol);
            const int rb = protoRank(b.protocol);
            if (ra != rb) return ra < rb;
            const std::string la = toLowerAscii(a.name);
            const std::string lb = toLowerAscii(b.name);
            if (la != lb) return la < lb;
            return a.rootUri() < b.rootUri();
        });
        return out;
    }

    void ServerDiscovery::mergeDiscoveredLive(DiscoveredServer server) {
        if (cancelRequested_.load(std::memory_order_acquire)) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            servers_.push_back(std::move(server));
            servers_ = deduplicateAndSort(std::move(servers_));
        }
        revision_.fetch_add(1, std::memory_order_acq_rel);
    }

    bool ServerDiscovery::startScanAsync(std::chrono::milliseconds timeout) {
        if (scanning_.exchange(true, std::memory_order_acq_rel)) {
            return false;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        cancelRequested_.store(false, std::memory_order_release);
        revision_.fetch_add(1, std::memory_order_acq_rel);

        std::shared_ptr<DiscoveryProvider> prov;
        std::vector<Protocol> protos;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            prov = provider_;
            protos = protocols_;
        }

        worker_ = std::thread([this, prov = std::move(prov), protos = std::move(protos), timeout]() {
            std::vector<DiscoveredServer> found;
            if (prov && !cancelRequested_.load(std::memory_order_acquire)) {
                found = prov->discoverStreaming(
                    protos,
                    timeout,
                    cancelRequested_,
                    [this](DiscoveredServer srv) {
                        mergeDiscoveredLive(std::move(srv));
                    }
                );
            }
            if (!cancelRequested_.load(std::memory_order_acquire)) {
                auto clean = deduplicateAndSort(std::move(found));
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    servers_ = std::move(clean);
                }
                completedOnce_.store(true, std::memory_order_release);
            }
            scanning_.store(false, std::memory_order_release);
            revision_.fetch_add(1, std::memory_order_acq_rel);
        });
        return true;
    }

    std::vector<DiscoveredServer> ServerDiscovery::scanSync(std::chrono::milliseconds timeout) {
        stop();
        cancelRequested_.store(false, std::memory_order_release);
        scanning_.store(true, std::memory_order_release);

        std::shared_ptr<DiscoveryProvider> prov;
        std::vector<Protocol> protos;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            prov = provider_;
            protos = protocols_;
        }

        std::vector<DiscoveredServer> found;
        if (prov) {
            found = prov->discoverStreaming(
                protos,
                timeout,
                cancelRequested_,
                [this](DiscoveredServer srv) {
                    mergeDiscoveredLive(std::move(srv));
                }
            );
        }
        auto clean = deduplicateAndSort(std::move(found));
        {
            std::lock_guard<std::mutex> lock(mutex_);
            servers_ = clean;
        }
        completedOnce_.store(true, std::memory_order_release);
        scanning_.store(false, std::memory_order_release);
        revision_.fetch_add(1, std::memory_order_acq_rel);
        return clean;
    }

    void ServerDiscovery::stop() {
        cancelRequested_.store(true, std::memory_order_release);
        if (worker_.joinable()) {
            worker_.join();
        }
        scanning_.store(false, std::memory_order_release);
    }

    std::vector<DiscoveredServer> ServerDiscovery::servers() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return servers_;
    }

    void ServerDiscovery::clear() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            servers_.clear();
        }
        completedOnce_.store(false, std::memory_order_release);
        revision_.fetch_add(1, std::memory_order_acq_rel);
    }

} // namespace kitfs
