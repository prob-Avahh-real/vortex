#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vortex::rpc {

// ==========================================================================
// Name Resolver — resolves service names to endpoint addresses
// ==========================================================================
//
// Supported backends:
//   - StaticList: fixed list of "host:port" strings
//   - DnsSrv: DNS SRV record lookup (_service._proto.name)
//   - InMemoryRegistry: process-local watchable registry for tests and
//     single-process deployments
//
// etcd and Consul clients are intentionally not included. They need extra
// network dependencies and are tracked as future work rather than stubs.

struct ResolvedEndpoint {
    std::string address;       // "host:port"
    double weight = 1.0;
    std::string id;            // Unique identifier (for diffing)
};

class NameResolverBackend {
public:
    virtual ~NameResolverBackend() = default;

    [[nodiscard]] virtual auto resolve() -> std::vector<ResolvedEndpoint> = 0;
    [[nodiscard]] virtual auto description() const -> std::string = 0;
};

class StaticListBackend : public NameResolverBackend {
public:
    explicit StaticListBackend(std::vector<ResolvedEndpoint> endpoints);
    [[nodiscard]] auto resolve() -> std::vector<ResolvedEndpoint> override;
    [[nodiscard]] auto description() const -> std::string override;

private:
    std::vector<ResolvedEndpoint> endpoints_;
};

// DNS SRV backend. `service_name` may be a full name (`_rpc._tcp.example.com`)
// or a bare service (`example.com`) combined with `protocol`.
class DnsSrvBackend : public NameResolverBackend {
public:
    explicit DnsSrvBackend(std::string service_name, std::string protocol = "tcp");
    [[nodiscard]] auto resolve() -> std::vector<ResolvedEndpoint> override;
    [[nodiscard]] auto description() const -> std::string override;

    // Parse a DNS response containing SRV records. Exposed for unit tests.
    [[nodiscard]] static auto parse_srv_response(const std::vector<uint8_t>& message)
        -> std::vector<ResolvedEndpoint>;

    [[nodiscard]] auto query_name() const -> std::string;

private:
    std::string service_name_;
    std::string protocol_;
};

// Process-local registry that can be updated and observed.
class InMemoryRegistry {
public:
    void upsert(ResolvedEndpoint endpoint);
    void remove(const std::string& id);
    [[nodiscard]] auto snapshot() const -> std::vector<ResolvedEndpoint>;

private:
    mutable std::mutex mutex_;
    std::vector<ResolvedEndpoint> endpoints_;
};

class InMemoryRegistryBackend : public NameResolverBackend {
public:
    explicit InMemoryRegistryBackend(std::shared_ptr<InMemoryRegistry> registry);
    [[nodiscard]] auto resolve() -> std::vector<ResolvedEndpoint> override;
    [[nodiscard]] auto description() const -> std::string override;

private:
    std::shared_ptr<InMemoryRegistry> registry_;
};

class NameResolver {
public:
    struct Config {
        std::chrono::milliseconds refresh_interval{30000};
        std::chrono::milliseconds resolve_timeout{5000};
        bool enable_background_refresh = true;
    };

    explicit NameResolver(Config config);
    ~NameResolver();

    NameResolver(const NameResolver&) = delete;
    NameResolver& operator=(const NameResolver&) = delete;

    void set_backend(std::unique_ptr<NameResolverBackend> backend);
    [[nodiscard]] auto resolve() -> std::vector<ResolvedEndpoint>;
    auto refresh() -> void;

    using EndpointChangeCallback = std::function<void(std::vector<ResolvedEndpoint>)>;
    void on_change(EndpointChangeCallback cb);
    void stop();

private:
    auto do_resolve() -> void;
    void start_refresh_thread();
    void refresh_loop();

    Config config_;
    std::unique_ptr<NameResolverBackend> backend_;
    std::vector<ResolvedEndpoint> cached_;
    mutable std::mutex mutex_;
    EndpointChangeCallback change_cb_;
    std::atomic<bool> running_{false};
    std::thread refresh_thread_;
};

}  // namespace vortex::rpc
