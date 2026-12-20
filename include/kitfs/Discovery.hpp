#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "Types.hpp"
#include "Uri.hpp"

namespace kitfs {

    struct DiscoveredServer {
        std::string id;
        std::string name;
        Protocol protocol { Protocol::Unknown };
        std::string host;         // Preferred connect address (resolved IPv4 or hostname)
        std::string hostname;     // Advertised mDNS/NetBIOS/DNS hostname (e.g. "nas.local")
        std::uint16_t port { 0 };
        std::string path { "/" }; // Optional base path from DNS-SD TXT "path=" record or probe
        std::string source;       // e.g. "Bonjour", "mDNS", "LAN Scan"

        std::string rootUri() const;
        std::string displayAddress() const;
    };

    using DiscoveredServerCallback = std::function<void(DiscoveredServer)>;

    // Pluggable discovery backend (Bonjour DNS-SD, mDNS, active LAN subnet probe, or mock).
    class DiscoveryProvider {
    public:
        virtual ~DiscoveryProvider() = default;
        virtual std::string name() const = 0;

        virtual std::vector<DiscoveredServer> discover(
            const std::vector<Protocol>& protocols,
            std::chrono::milliseconds timeout,
            const std::atomic<bool>& cancelFlag
        ) = 0;

        // Progressive discovery hook: providers that discover hosts incrementally invoke
        // onFound(...) as soon as each server is located so UIs update live.
        virtual std::vector<DiscoveredServer> discoverStreaming(
            const std::vector<Protocol>& protocols,
            std::chrono::milliseconds timeout,
            const std::atomic<bool>& cancelFlag,
            const DiscoveredServerCallback& onFound
        ) {
            auto results = discover(protocols, timeout, cancelFlag);
            if (onFound) {
                for (const auto& srv : results) {
                    onFound(srv);
                }
            }
            return results;
        }
    };

    // Pure-C++ RFC 6762/6763 DNS-SD wire-format helpers (used by portable mDNS and unit tests).
    struct MdnsParsedRecords {
        struct PtrRecord {
            std::string serviceType;
            std::string instanceFullName;
        };
        struct SrvRecord {
            std::string instanceFullName;
            std::uint16_t port { 0 };
            std::string targetHost;
        };
        struct TxtRecord {
            std::string instanceFullName;
            std::vector<std::pair<std::string, std::string>> pairs;
        };
        struct AddressRecord {
            std::string hostname;
            std::string ipv4;
        };

        std::vector<PtrRecord> ptrs;
        std::vector<SrvRecord> srvs;
        std::vector<TxtRecord> txts;
        std::vector<AddressRecord> addresses;
    };

    std::string_view dnsSdServiceTypeForProtocol(Protocol protocol) noexcept;
    Protocol protocolForDnsSdServiceType(std::string_view serviceType) noexcept;

    std::vector<std::uint8_t> buildDnsSdPtrQueryPacket(
        const std::vector<std::string>& serviceTypes
    );
    bool parseDnsSdResponsePacket(
        const std::uint8_t* data,
        std::size_t size,
        MdnsParsedRecords& accum
    );
    std::vector<DiscoveredServer> assembleDiscoveredServers(
        const MdnsParsedRecords& records,
        std::string_view sourceLabel = "mDNS"
    );

    // Pure-C++ RFC 1002 NetBIOS NBSTAT (UDP 137) & RFC 4918 WebDAV header verification helpers.
    std::vector<std::uint8_t> buildNetBiosNbstatQueryPacket(std::uint16_t txId = 0x4B46);
    std::optional<std::string> parseNetBiosNbstatResponse(
        const std::uint8_t* data,
        std::size_t size
    );
    bool httpResponseHasWebDavHeader(std::string_view rawHeaders) noexcept;

    std::shared_ptr<DiscoveryProvider> createDefaultDiscoveryProvider();
    std::shared_ptr<DiscoveryProvider> createMdnsDiscoveryProvider();
    std::shared_ptr<DiscoveryProvider> createSubnetScanDiscoveryProvider();

    // Non-blocking LAN server discovery manager owned by kitfs::FileSystem.
    class ServerDiscovery {
    public:
        ServerDiscovery();
        ~ServerDiscovery();

        ServerDiscovery(const ServerDiscovery&) = delete;
        ServerDiscovery& operator=(const ServerDiscovery&) = delete;

        void setProvider(std::shared_ptr<DiscoveryProvider> provider);
        std::shared_ptr<DiscoveryProvider> provider() const;

        void setProtocols(std::vector<Protocol> protocols);
        std::vector<Protocol> protocols() const;

        // Launches an asynchronous background scan (no-op if a scan is already running).
        bool startScanAsync(std::chrono::milliseconds timeout = std::chrono::milliseconds(3500));

        // Performs a blocking scan and updates the cached discovered server list.
        std::vector<DiscoveredServer> scanSync(
            std::chrono::milliseconds timeout = std::chrono::milliseconds(3500)
        );

        // Cancels any active scan and joins the background thread.
        void stop();

        bool isScanning() const noexcept { return scanning_.load(std::memory_order_acquire); }
        bool hasCompletedScan() const noexcept { return completedOnce_.load(std::memory_order_acquire); }
        std::uint64_t revision() const noexcept { return revision_.load(std::memory_order_acquire); }

        std::vector<DiscoveredServer> servers() const;
        void clear();

    private:
        static std::vector<DiscoveredServer> deduplicateAndSort(std::vector<DiscoveredServer> raw);
        void mergeDiscoveredLive(DiscoveredServer server);

        mutable std::mutex mutex_;
        std::shared_ptr<DiscoveryProvider> provider_;
        std::vector<Protocol> protocols_ {
            Protocol::Smb,
            Protocol::WebDavs,
            Protocol::WebDav,
            Protocol::Ftp,
            Protocol::Ftps
        };
        std::vector<DiscoveredServer> servers_;

        std::atomic<bool> scanning_ { false };
        std::atomic<bool> completedOnce_ { false };
        std::atomic<bool> cancelRequested_ { false };
        std::atomic<std::uint64_t> revision_ { 0 };
        std::thread worker_;
    };

} // namespace kitfs
