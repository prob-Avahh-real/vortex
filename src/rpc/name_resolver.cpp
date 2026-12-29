#include <vortex/rpc/name_resolver.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>

#ifdef __linux__
#include <arpa/nameser.h>
#include <netinet/in.h>
#include <resolv.h>
#endif

namespace vortex::rpc {

namespace {

auto to_lower(std::string value) -> std::string {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

auto read_name(const uint8_t* msg, size_t len, size_t& offset) -> std::string {
    std::string name;
    size_t jumps = 0;
    size_t pos = offset;
    bool jumped = false;

    while (pos < len) {
        uint8_t lab = msg[pos];
        if (lab == 0) {
            if (!jumped) offset = pos + 1;
            return name;
        }
        if ((lab & 0xC0) == 0xC0) {
            if (pos + 1 >= len) return {};
            size_t ptr = (static_cast<size_t>(lab & 0x3F) << 8) | msg[pos + 1];
            if (!jumped) offset = pos + 2;
            pos = ptr;
            jumped = true;
            if (++jumps > 16) return {};
            continue;
        }
        if (pos + 1 + lab > len) return {};
        if (!name.empty()) name.push_back('.');
        name.append(reinterpret_cast<const char*>(msg + pos + 1), lab);
        pos += 1 + lab;
        if (!jumped) offset = pos;
    }
    return {};
}

}  // namespace

StaticListBackend::StaticListBackend(std::vector<ResolvedEndpoint> endpoints)
    : endpoints_(std::move(endpoints)) {}

auto StaticListBackend::resolve() -> std::vector<ResolvedEndpoint> {
    return endpoints_;
}

auto StaticListBackend::description() const -> std::string {
    return "static(" + std::to_string(endpoints_.size()) + " endpoints)";
}

DnsSrvBackend::DnsSrvBackend(std::string service_name, std::string protocol)
    : service_name_(std::move(service_name))
    , protocol_(std::move(protocol)) {}

auto DnsSrvBackend::query_name() const -> std::string {
    if (!service_name_.empty() && service_name_.front() == '_') {
        return service_name_;
    }
    return "_" + service_name_ + "._" + to_lower(protocol_);
}

auto DnsSrvBackend::parse_srv_response(const std::vector<uint8_t>& message)
    -> std::vector<ResolvedEndpoint> {
    std::vector<ResolvedEndpoint> endpoints;
    if (message.size() < 12) return endpoints;

    const uint8_t* msg = message.data();
    size_t len = message.size();
    uint16_t qdcount = static_cast<uint16_t>((msg[4] << 8) | msg[5]);
    uint16_t ancount = static_cast<uint16_t>((msg[6] << 8) | msg[7]);

    size_t offset = 12;
    for (uint16_t i = 0; i < qdcount; ++i) {
        if (read_name(msg, len, offset).empty() && offset >= len) return endpoints;
        if (offset + 4 > len) return endpoints;
        offset += 4;
    }

    struct Srv {
        uint16_t priority;
        uint16_t weight;
        uint16_t port;
        std::string target;
    };
    std::vector<Srv> records;

    for (uint16_t i = 0; i < ancount; ++i) {
        auto owner = read_name(msg, len, offset);
        (void)owner;
        if (offset + 10 > len) break;
        uint16_t type = static_cast<uint16_t>((msg[offset] << 8) | msg[offset + 1]);
        uint16_t rdlength = static_cast<uint16_t>((msg[offset + 8] << 8) | msg[offset + 9]);
        offset += 10;
        if (offset + rdlength > len) break;
        if (type == 33 && rdlength >= 6) {  // SRV
            Srv rec;
            rec.priority = static_cast<uint16_t>((msg[offset] << 8) | msg[offset + 1]);
            rec.weight = static_cast<uint16_t>((msg[offset + 2] << 8) | msg[offset + 3]);
            rec.port = static_cast<uint16_t>((msg[offset + 4] << 8) | msg[offset + 5]);
            size_t name_off = offset + 6;
            rec.target = read_name(msg, len, name_off);
            if (!rec.target.empty() && rec.target.back() == '.') {
                rec.target.pop_back();
            }
            records.push_back(std::move(rec));
        }
        offset += rdlength;
    }

    std::sort(records.begin(), records.end(), [](const Srv& a, const Srv& b) {
        if (a.priority != b.priority) return a.priority < b.priority;
        return a.weight > b.weight;
    });

    for (auto& rec : records) {
        ResolvedEndpoint ep;
        ep.address = rec.target + ":" + std::to_string(rec.port);
        ep.weight = rec.weight == 0 ? 1.0 : static_cast<double>(rec.weight);
        ep.id = ep.address;
        endpoints.push_back(std::move(ep));
    }
    return endpoints;
}

auto DnsSrvBackend::resolve() -> std::vector<ResolvedEndpoint> {
#ifdef __linux__
    auto qname = query_name();
    std::vector<uint8_t> answer(4096);
    int len = ::res_query(qname.c_str(), ns_c_in, ns_t_srv,
                          answer.data(), static_cast<int>(answer.size()));
    if (len <= 0) {
        return {};
    }
    answer.resize(static_cast<size_t>(len));
    return parse_srv_response(answer);
#else
    return {};
#endif
}

auto DnsSrvBackend::description() const -> std::string {
    return "dns-srv(" + query_name() + ")";
}

void InMemoryRegistry::upsert(ResolvedEndpoint endpoint) {
    std::lock_guard lock(mutex_);
    for (auto& existing : endpoints_) {
        if (existing.id == endpoint.id) {
            existing = std::move(endpoint);
            return;
        }
    }
    endpoints_.push_back(std::move(endpoint));
}

void InMemoryRegistry::remove(const std::string& id) {
    std::lock_guard lock(mutex_);
    endpoints_.erase(std::remove_if(endpoints_.begin(), endpoints_.end(),
                                    [&](const ResolvedEndpoint& ep) { return ep.id == id; }),
                     endpoints_.end());
}

auto InMemoryRegistry::snapshot() const -> std::vector<ResolvedEndpoint> {
    std::lock_guard lock(mutex_);
    return endpoints_;
}

InMemoryRegistryBackend::InMemoryRegistryBackend(std::shared_ptr<InMemoryRegistry> registry)
    : registry_(std::move(registry)) {}

auto InMemoryRegistryBackend::resolve() -> std::vector<ResolvedEndpoint> {
    if (!registry_) return {};
    return registry_->snapshot();
}

auto InMemoryRegistryBackend::description() const -> std::string {
    auto count = registry_ ? registry_->snapshot().size() : 0;
    return "in-memory(" + std::to_string(count) + " endpoints)";
}

NameResolver::NameResolver(Config config) : config_(std::move(config)) {}

NameResolver::~NameResolver() {
    stop();
}

void NameResolver::set_backend(std::unique_ptr<NameResolverBackend> backend) {
    std::lock_guard lock(mutex_);
    backend_ = std::move(backend);
    cached_.clear();
}

auto NameResolver::resolve() -> std::vector<ResolvedEndpoint> {
    {
        std::lock_guard lock(mutex_);
        if (!cached_.empty()) {
            return cached_;
        }
    }
    do_resolve();
    start_refresh_thread();
    std::lock_guard lock(mutex_);
    return cached_;
}

auto NameResolver::refresh() -> void {
    do_resolve();
}

auto NameResolver::do_resolve() -> void {
    std::vector<ResolvedEndpoint> new_endpoints;
    {
        std::lock_guard lock(mutex_);
        if (backend_) {
            new_endpoints = backend_->resolve();
        }
    }

    bool changed = false;
    EndpointChangeCallback cb;
    std::vector<ResolvedEndpoint> snapshot;
    {
        std::lock_guard lock(mutex_);
        if (new_endpoints.size() != cached_.size()) {
            changed = true;
        } else {
            for (size_t i = 0; i < new_endpoints.size(); ++i) {
                if (new_endpoints[i].address != cached_[i].address ||
                    new_endpoints[i].weight != cached_[i].weight) {
                    changed = true;
                    break;
                }
            }
        }
        cached_ = std::move(new_endpoints);
        snapshot = cached_;
        cb = change_cb_;
    }

    if (changed && cb) {
        cb(snapshot);
    }
}

void NameResolver::on_change(EndpointChangeCallback cb) {
    std::lock_guard lock(mutex_);
    change_cb_ = std::move(cb);
}

void NameResolver::start_refresh_thread() {
    if (!config_.enable_background_refresh) return;
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) return;
    refresh_thread_ = std::thread([this]() { refresh_loop(); });
}

void NameResolver::refresh_loop() {
    while (running_.load(std::memory_order_acquire)) {
        auto slept = std::chrono::milliseconds(0);
        while (running_.load(std::memory_order_acquire) &&
               slept < config_.refresh_interval) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            slept += std::chrono::milliseconds(20);
        }
        if (!running_.load(std::memory_order_acquire)) break;
        do_resolve();
    }
}

void NameResolver::stop() {
    running_.store(false, std::memory_order_release);
    if (refresh_thread_.joinable()) {
        refresh_thread_.join();
    }
}

}  // namespace vortex::rpc
