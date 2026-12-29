#include <vortex/rpc/client_server.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

namespace vortex::rpc {

// ==========================================================================
// RpcClient
// ==========================================================================

RpcClient::RpcClient(Config config)
    : config_(std::move(config)) {
    resolver_ = std::make_unique<NameResolver>(NameResolver::Config{});
    load_balancer_ = std::make_unique<LoadBalancer>();

    if (config_.enable_adaptive_limiter) {
        AdaptiveLimiter::Config lc;
        limiter_ = std::make_unique<AdaptiveLimiter>(lc);
    }

    // Register metrics
    auto& reg = metrics::MetricsRegistry::instance();
    metric_requests_ = std::make_shared<metrics::Counter>(
        "vortex_client_requests_total",
        "Total RPC requests",
        std::vector<metrics::Label>{{"service", config_.service_name}});
    metric_failures_ = std::make_shared<metrics::Counter>(
        "vortex_client_failures_total",
        "Total RPC failures",
        std::vector<metrics::Label>{{"service", config_.service_name}});
    metric_latency_ = std::make_shared<metrics::Histogram>(
        "vortex_client_latency_seconds",
        "RPC latency distribution",
        std::vector<metrics::Label>{{"service", config_.service_name}});

    reg.register_counter(metric_requests_);
    reg.register_counter(metric_failures_);
    reg.register_histogram(metric_latency_);
}

RpcClient::~RpcClient() {
    shutdown();
}

auto RpcClient::add_static_endpoint(const std::string& address) -> void {
    static_endpoints_.push_back(address);
}

auto RpcClient::set_resolver_backend(std::unique_ptr<NameResolverBackend> backend) -> void {
    resolver_->set_backend(std::move(backend));
}

auto RpcClient::start() -> Error {
    if (resolver_) {
        if (!static_endpoints_.empty()) {
            std::vector<ResolvedEndpoint> eps;
            for (auto& addr : static_endpoints_) {
                eps.push_back({addr, 1.0, addr});
            }
            resolver_->set_backend(std::make_unique<StaticListBackend>(eps));
        }
    }

    // Resolve endpoints
    auto resolved = resolver_->resolve();
    if (resolved.empty()) {
        return Error{Error::Code::kInvalidArgument, "no endpoints configured"};
    }

    // Set up load balancer
    std::vector<Endpoint> lb_endpoints;
    for (auto& re : resolved) {
        Endpoint ep;
        ep.address = re.address;
        ep.weight = re.weight;
        lb_endpoints.push_back(ep);
    }
    load_balancer_->set_endpoints(lb_endpoints);

    // Connect channels
    for (auto& re : resolved) {
        ChannelConfig cc;
        cc.target = re.address;
        cc.port = 0;  // Parsed from "host:port" when present
        cc.max_retries = config_.max_retries;
        cc.request_timeout = config_.request_timeout;

        auto ch = std::make_unique<Channel>(std::move(cc));
        auto err = ch->connect();
        if (err) {
            std::cerr << "vortex: failed to connect channel to " << re.address << ": "
                      << err.message << "\n";
            continue;
        }
        channels_.push_back(std::move(ch));
    }

    if (channels_.empty()) {
        return Error{Error::Code::kUnavailable, "no channels connected"};
    }

    running_.store(true, std::memory_order_release);
    return Error{};
}

auto RpcClient::shutdown() -> void {
    running_.store(false, std::memory_order_release);
    for (auto& ch : channels_) {
        ch->close();
    }
    channels_.clear();
}

auto RpcClient::hash_method(std::string_view method) const -> uint16_t {
    // Simple FNV-1a 16-bit hash
    uint16_t hash = 0x811C;
    for (char c : method) {
        hash ^= static_cast<uint16_t>(c);
        hash *= 0x0101;
    }
    return hash;
}

auto RpcClient::call(std::string_view method,
                      std::span<const std::byte> request,
                      std::chrono::milliseconds timeout)
    -> std::expected<std::vector<std::byte>, Error> {
    if (!running_.load(std::memory_order_acquire)) {
        return std::unexpected(Error{Error::Code::kUnavailable, "client not running"});
    }

    if (limiter_ && limiter_->should_reject()) {
        metric_failures_->inc();
        return std::unexpected(Error{Error::Code::kResourceExhausted, "rate limited"});
    }

    if (timeout.count() == 0) timeout = config_.request_timeout;

    auto start = std::chrono::steady_clock::now();
    metric_requests_->inc();

    // Pick the best channel via load balancer
    auto* ep = load_balancer_->pick();
    if (!ep) {
        metric_failures_->inc();
        return std::unexpected(Error{Error::Code::kUnavailable, "no endpoint available"});
    }

    Channel* channel = nullptr;
    {
        std::lock_guard lock(mutex_);
        for (auto& ch : channels_) {
            if (ch->is_ready()) {
                channel = ch.get();
                break;
            }
        }
    }

    if (!channel) {
        metric_failures_->inc();
        return std::unexpected(Error{Error::Code::kUnavailable, "no ready channel"});
    }

    load_balancer_->increment_pending(ep->address);

    auto method_id = hash_method(method);
    auto result = channel->call(method_id, request, timeout);

    load_balancer_->decrement_pending(ep->address);

    auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start);

    if (!result.has_value()) {
        metric_failures_->inc();
        load_balancer_->report_latency(ep->address, elapsed);
        return result;
    }

    metric_latency_->observe(
        static_cast<double>(elapsed.count()) / 1'000'000.0);

    if (limiter_) {
        limiter_->record_completion(elapsed);
    }

    load_balancer_->report_latency(ep->address, elapsed);
    return result;
}

auto RpcClient::call_server_stream(std::string_view method,
                                    std::span<const std::byte> request)
    -> std::expected<std::vector<std::byte>, Error> {
    // Phase 4: streaming stub — delegates to call for now
    return call(method, request);
}

auto RpcClient::metrics_text() const -> std::string {
    return metrics::MetricsRegistry::instance().to_prometheus();
}

// ==========================================================================
// RpcServer
// ==========================================================================

RpcServer::RpcServer(Config config) : config_(std::move(config)) {
    auto& reg = metrics::MetricsRegistry::instance();
    metric_connections_ = std::make_shared<metrics::Counter>(
        "vortex_server_connections_total", "Total connections accepted");
    metric_requests_ = std::make_shared<metrics::Counter>(
        "vortex_server_requests_total", "Total RPC requests handled");
    metric_failures_ = std::make_shared<metrics::Counter>(
        "vortex_server_failures_total", "Total RPC failures");
    metric_latency_ = std::make_shared<metrics::Histogram>(
        "vortex_server_latency_seconds", "Server-side RPC latency");

    reg.register_counter(metric_connections_);
    reg.register_counter(metric_requests_);
    reg.register_counter(metric_failures_);
    reg.register_histogram(metric_latency_);
}

RpcServer::~RpcServer() {
    shutdown();
}

auto RpcServer::start() -> Error {
    // Create listen socket
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return Error{Error::Code::kInternal, "socket creation failed"};
    }
    listen_fd_.store(fd, std::memory_order_release);

    int optval = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval));
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &optval, sizeof(optval));
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &optval, sizeof(optval));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(config_.port);

    if (config_.bind_address == "0.0.0.0") {
        addr.sin_addr.s_addr = INADDR_ANY;
    } else {
        ::inet_pton(AF_INET, config_.bind_address.c_str(), &addr.sin_addr);
    }

    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        return Error{Error::Code::kInternal, "bind failed"};
    }

    sockaddr_in bound{};
    socklen_t bound_len = sizeof(bound);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
        bound_port_ = ntohs(bound.sin_port);
    } else {
        bound_port_ = config_.port;
    }

    if (::listen(fd, SOMAXCONN) < 0) {
        return Error{Error::Code::kInternal, "listen failed"};
    }

    running_.store(true, std::memory_order_release);

    // Start I/O threads
    int n_threads = config_.io_threads > 0 ? config_.io_threads
                                            : static_cast<int>(std::thread::hardware_concurrency());
    if (n_threads <= 0) n_threads = 4;

    for (int i = 0; i < n_threads; ++i) {
        io_threads_.emplace_back([this]() {
            accept_loop();
        });
    }

    std::cout << "vortex: RPC server listening on " << config_.bind_address
              << ":" << bound_port_ << " (" << n_threads << " I/O threads)\n";

    return Error{};
}

auto RpcServer::shutdown() -> void {
    running_.store(false, std::memory_order_release);

    int fd = listen_fd_.exchange(-1, std::memory_order_acq_rel);
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }

    for (auto& t : io_threads_) {
        if (t.joinable()) t.join();
    }
    io_threads_.clear();
}

auto RpcServer::register_handler(ServiceHandler handler) -> void {
    handler_ = std::move(handler);
}

// ==========================================================================
// Accept loop
// ==========================================================================

auto RpcServer::accept_loop() -> void {
    while (running_.load(std::memory_order_acquire)) {
        sockaddr_in client_addr{};
        socklen_t addr_len = sizeof(client_addr);

        int listen_fd = listen_fd_.load(std::memory_order_acquire);
        if (listen_fd < 0) {
            break;
        }
        auto client_fd = ::accept4(listen_fd,
                                    reinterpret_cast<sockaddr*>(&client_addr),
                                    &addr_len, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (client_fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // No pending connections — yield briefly
                std::this_thread::sleep_for(std::chrono::microseconds(100));
                continue;
            }
            if (errno == EINTR) continue;
            break;  // Fatal error
        }

        metric_connections_->inc();

        // Handle the connection
        handle_connection(client_fd);
        ::close(client_fd);
    }
}

// ==========================================================================
// Connection handler — frame parse + dispatch
// ==========================================================================

auto RpcServer::handle_connection(int client_fd) -> void {
    if (!handler_) return;  // No handler registered

    // Set TCP options
    int optval = 1;
    ::setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &optval, sizeof(optval));
    ::setsockopt(client_fd, IPPROTO_TCP, TCP_QUICKACK, &optval, sizeof(optval));

    auto read_exact = [&](std::byte* dst, size_t len) -> bool {
        size_t got = 0;
        while (got < len) {
            auto n = ::read(client_fd, dst + got, len - got);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    std::this_thread::sleep_for(std::chrono::microseconds(50));
                    if (!running_.load(std::memory_order_acquire)) return false;
                    continue;
                }
                return false;
            }
            if (n == 0) return false;
            got += static_cast<size_t>(n);
        }
        return true;
    };

    auto write_exact = [&](const std::byte* src, size_t len) -> bool {
        size_t written = 0;
        while (written < len) {
            auto n = ::write(client_fd, src + written, len - written);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    std::this_thread::yield();
                    continue;
                }
                return false;
            }
            if (n == 0) return false;
            written += static_cast<size_t>(n);
        }
        return true;
    };

    while (running_.load(std::memory_order_acquire)) {
        std::array<std::byte, 6> header{};
        if (!read_exact(header.data(), header.size())) {
            return;
        }

        uint16_t method_id = static_cast<uint16_t>(
            (static_cast<unsigned>(header[0]) << 8) |
            static_cast<unsigned>(header[1]));
        uint32_t payload_len =
            (static_cast<uint32_t>(header[2]) << 24) |
            (static_cast<uint32_t>(header[3]) << 16) |
            (static_cast<uint32_t>(header[4]) << 8) |
            static_cast<uint32_t>(header[5]);
        if (payload_len > 16 * 1024 * 1024) {
            metric_failures_->inc();
            return;
        }

        std::vector<std::byte> request(payload_len);
        if (payload_len > 0 && !read_exact(request.data(), request.size())) {
            metric_failures_->inc();
            return;
        }

        auto start = std::chrono::steady_clock::now();
        metric_requests_->inc();

        auto response = handler_(method_id, request);

        std::array<std::byte, 6> response_header{};
        response_header[0] = static_cast<std::byte>((method_id >> 8) & 0xFF);
        response_header[1] = static_cast<std::byte>(method_id & 0xFF);
        auto resp_len = static_cast<uint32_t>(response.size());
        response_header[2] = static_cast<std::byte>((resp_len >> 24) & 0xFF);
        response_header[3] = static_cast<std::byte>((resp_len >> 16) & 0xFF);
        response_header[4] = static_cast<std::byte>((resp_len >> 8) & 0xFF);
        response_header[5] = static_cast<std::byte>(resp_len & 0xFF);

        if (!write_exact(response_header.data(), response_header.size()) ||
            (!response.empty() && !write_exact(response.data(), response.size()))) {
            metric_failures_->inc();
            return;
        }

        auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start);
        metric_latency_->observe(
            static_cast<double>(elapsed.count()) / 1'000'000.0);
    }
}

auto RpcServer::metrics_text() const -> std::string {
    return metrics::MetricsRegistry::instance().to_prometheus();
}

}  // namespace vortex::rpc
