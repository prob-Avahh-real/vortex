#include <vortex/rpc/channel.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace vortex::rpc {

namespace {

struct ParsedTarget {
    std::string host;
    uint16_t port = 0;
};

auto parse_target(const ChannelConfig& config) -> ParsedTarget {
    ParsedTarget parsed;
    parsed.host = config.target;
    parsed.port = config.port;

    auto colon = config.target.rfind(':');
    if (colon != std::string::npos && colon + 1 < config.target.size()) {
        auto port_text = config.target.substr(colon + 1);
        bool digits = !port_text.empty() &&
                      std::all_of(port_text.begin(), port_text.end(),
                                  [](unsigned char c) { return std::isdigit(c) != 0; });
        if (digits) {
            parsed.host = config.target.substr(0, colon);
            parsed.port = static_cast<uint16_t>(std::stoi(port_text));
        }
    }
    return parsed;
}

auto wait_fd(int fd, short events, std::chrono::milliseconds timeout) -> bool {
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = events;
    auto ms = timeout.count() < 0 ? -1 : static_cast<int>(timeout.count());
    int rc = 0;
    do {
        rc = ::poll(&pfd, 1, ms);
    } while (rc < 0 && errno == EINTR);
    return rc > 0 && (pfd.revents & events) != 0;
}

auto write_all(int fd, const std::byte* data, size_t len,
               std::chrono::steady_clock::time_point deadline) -> bool {
    size_t written = 0;
    while (written < len) {
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        if (!wait_fd(fd, POLLOUT, remaining)) return false;
        auto n = ::send(fd, data + written, len - written, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return false;
        }
        if (n == 0) return false;
        written += static_cast<size_t>(n);
    }
    return true;
}

auto read_all(int fd, std::byte* data, size_t len,
              std::chrono::steady_clock::time_point deadline) -> bool {
    size_t got = 0;
    while (got < len) {
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        if (!wait_fd(fd, POLLIN, remaining)) return false;
        auto n = ::recv(fd, data + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return false;
        }
        if (n == 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

void write_u16(std::byte* out, uint16_t value) {
    out[0] = static_cast<std::byte>((value >> 8) & 0xFF);
    out[1] = static_cast<std::byte>(value & 0xFF);
}

void write_u32(std::byte* out, uint32_t value) {
    out[0] = static_cast<std::byte>((value >> 24) & 0xFF);
    out[1] = static_cast<std::byte>((value >> 16) & 0xFF);
    out[2] = static_cast<std::byte>((value >> 8) & 0xFF);
    out[3] = static_cast<std::byte>(value & 0xFF);
}

auto read_u16(const std::byte* data) -> uint16_t {
    return static_cast<uint16_t>((static_cast<unsigned>(data[0]) << 8) |
                                 static_cast<unsigned>(data[1]));
}

auto read_u32(const std::byte* data) -> uint32_t {
    return (static_cast<uint32_t>(data[0]) << 24) |
           (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) |
           static_cast<uint32_t>(data[3]);
}

}  // namespace

struct Channel::PooledConnection {
    int index = 0;
    std::string address;
    int fd = -1;
    std::atomic<int> pending{0};
    std::atomic<double> ewma_latency_us{0.0};
    std::atomic<bool> healthy{true};
};

struct Channel::PendingRequest {
    std::vector<std::byte> payload;
    std::chrono::steady_clock::time_point deadline;
};

Channel::Channel(ChannelConfig config)
    : config_(std::move(config))
    , rng_(std::random_device{}()) {
    if (config_.enable_circuit_breaker) {
        cb_config_.error_threshold = 0.5;
        cb_config_.window = std::chrono::seconds(10);
        cb_config_.sleep_window = std::chrono::seconds(30);
        cb_config_.max_probes = 5;
        circuit_breaker_ = std::make_unique<CircuitBreaker>(cb_config_);
    }
}

Channel::~Channel() {
    close();
}

auto Channel::connect() -> Error {
    std::lock_guard lock(mutex_);
    close_locked();

    auto parsed = parse_target(config_);
    if (parsed.host.empty() || parsed.port == 0) {
        return Error{Error::Code::kInvalidArgument, "invalid channel target"};
    }

    int connected = 0;
    for (int i = 0; i < config_.max_connections; ++i) {
        auto pc = std::make_unique<PooledConnection>();
        pc->index = i;
        pc->address = parsed.host + ":" + std::to_string(parsed.port);

        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* result = nullptr;
        auto port_text = std::to_string(parsed.port);
        if (::getaddrinfo(parsed.host.c_str(), port_text.c_str(), &hints, &result) != 0) {
            continue;
        }

        int fd = -1;
        for (auto* rp = result; rp != nullptr; rp = rp->ai_next) {
            fd = ::socket(rp->ai_family, rp->ai_socktype | SOCK_CLOEXEC, rp->ai_protocol);
            if (fd < 0) continue;

            int flags = ::fcntl(fd, F_GETFL, 0);
            ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            int opt = 1;
            ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));

            int rc = ::connect(fd, rp->ai_addr, rp->ai_addrlen);
            if (rc == 0 || (rc < 0 && errno == EINPROGRESS &&
                            wait_fd(fd, POLLOUT, config_.connect_timeout))) {
                int err = 0;
                socklen_t len = sizeof(err);
                ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
                if (err == 0) {
                    break;
                }
            }
            ::close(fd);
            fd = -1;
        }
        ::freeaddrinfo(result);

        if (fd < 0) {
            continue;
        }
        pc->fd = fd;
        connections_.push_back(std::move(pc));
        connected++;
        if (connected >= config_.min_connections) {
            // Keep going up to max_connections, but min is enough to succeed.
        }
    }

    if (connections_.empty()) {
        return Error{Error::Code::kUnavailable, "failed to connect to target"};
    }
    return Error{};
}

void Channel::close_locked() {
    for (auto& pc : connections_) {
        if (pc->fd >= 0) {
            ::close(pc->fd);
            pc->fd = -1;
        }
    }
    connections_.clear();
}

void Channel::close() {
    std::lock_guard lock(mutex_);
    close_locked();
}

auto Channel::is_ready() const noexcept -> bool {
    if (circuit_breaker_ && circuit_breaker_->state() == CircuitBreaker::State::kOpen) {
        return false;
    }
    std::lock_guard lock(mutex_);
    for (auto& pc : connections_) {
        if (pc->healthy.load(std::memory_order_acquire) && pc->fd >= 0) return true;
    }
    return false;
}

auto Channel::get_connection() -> PooledConnection* {
    PooledConnection* best = nullptr;
    int min_pending = std::numeric_limits<int>::max();
    for (auto& pc : connections_) {
        if (!pc->healthy.load(std::memory_order_acquire) || pc->fd < 0) continue;
        auto pending = pc->pending.load(std::memory_order_acquire);
        if (pending < min_pending) {
            min_pending = pending;
            best = pc.get();
        }
    }
    return best;
}

auto Channel::send_request(uint16_t, std::span<const std::byte>,
                            std::chrono::milliseconds)
    -> std::expected<uint16_t, Error> {
    return std::unexpected(Error{Error::Code::kInternal, "use call() for unary RPC"});
}

auto Channel::recv_response(uint16_t, std::chrono::milliseconds)
    -> std::expected<std::vector<std::byte>, Error> {
    return std::unexpected(Error{Error::Code::kInternal, "use call() for unary RPC"});
}

auto Channel::call(uint16_t service_method_id,
                    std::span<const std::byte> request,
                    std::chrono::milliseconds timeout)
    -> std::expected<std::vector<std::byte>, Error> {
    if (timeout.count() == 0) timeout = config_.request_timeout;
    auto deadline = std::chrono::steady_clock::now() + timeout;
    auto attempt_timeout = timeout / (config_.max_retries + 1);
    if (attempt_timeout.count() == 0) attempt_timeout = timeout;

    for (int attempt = 0; attempt <= config_.max_retries; ++attempt) {
        if (std::chrono::steady_clock::now() >= deadline) {
            if (circuit_breaker_) circuit_breaker_->report_result(false);
            total_failures_.fetch_add(1, std::memory_order_relaxed);
            return std::unexpected(Error{Error::Code::kDeadlineExceeded, "call deadline exceeded"});
        }

        if (circuit_breaker_ && !circuit_breaker_->allow_request()) {
            total_failures_.fetch_add(1, std::memory_order_relaxed);
            return std::unexpected(Error{Error::Code::kUnavailable, "circuit breaker open"});
        }

        total_requests_.fetch_add(1, std::memory_order_relaxed);

        int fd = -1;
        PooledConnection* pc = nullptr;
        {
            std::lock_guard lock(mutex_);
            pc = get_connection();
            if (pc != nullptr) {
                fd = pc->fd;
                pc->pending.fetch_add(1, std::memory_order_release);
            }
        }

        if (fd < 0) {
            auto err = connect();
            if (err) {
                if (!config_.enable_retry || attempt == config_.max_retries) {
                    if (circuit_breaker_) circuit_breaker_->report_result(false);
                    total_failures_.fetch_add(1, std::memory_order_relaxed);
                    return std::unexpected(err);
                }
                std::this_thread::sleep_for(compute_backoff(attempt));
                continue;
            }
            continue;
        }

        auto attempt_deadline = std::min(deadline, std::chrono::steady_clock::now() + attempt_timeout);
        std::array<std::byte, 6> request_header{};
        write_u16(request_header.data(), service_method_id);
        write_u32(request_header.data() + 2, static_cast<uint32_t>(request.size()));

        bool ok = write_all(fd, request_header.data(), request_header.size(), attempt_deadline);
        if (ok && !request.empty()) {
            ok = write_all(fd, request.data(), request.size(), attempt_deadline);
        }
        std::array<std::byte, 6> header{};
        std::vector<std::byte> response;
        if (ok) {
            ok = read_all(fd, header.data(), header.size(), attempt_deadline);
        }
        if (ok) {
            auto payload_len = read_u32(header.data() + 2);
            if (payload_len > 16 * 1024 * 1024) {
                ok = false;
            } else {
                response.resize(payload_len);
                if (payload_len > 0) {
                    ok = read_all(fd, response.data(), response.size(), attempt_deadline);
                }
            }
        }

        {
            std::lock_guard lock(mutex_);
            if (pc != nullptr) {
                pc->pending.fetch_sub(1, std::memory_order_release);
                if (!ok) {
                    pc->healthy.store(false, std::memory_order_release);
                    if (pc->fd >= 0) {
                        ::close(pc->fd);
                        pc->fd = -1;
                    }
                }
            }
        }

        if (!ok) {
            if (circuit_breaker_) circuit_breaker_->report_result(false);
            total_failures_.fetch_add(1, std::memory_order_relaxed);
            if (!config_.enable_retry || attempt == config_.max_retries) {
                return std::unexpected(Error{Error::Code::kUnavailable, "rpc transport failed"});
            }
            std::this_thread::sleep_for(compute_backoff(attempt));
            continue;
        }

        if (circuit_breaker_) circuit_breaker_->report_result(true);
        auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            timeout - std::chrono::duration_cast<std::chrono::milliseconds>(
                          deadline - std::chrono::steady_clock::now()));
        record_latency(std::chrono::microseconds(std::max<int64_t>(elapsed.count(), 0)));
        (void)read_u16(header.data());
        return response;
    }

    total_failures_.fetch_add(1, std::memory_order_relaxed);
    return std::unexpected(Error{Error::Code::kUnavailable, "all retries exhausted"});
}

auto Channel::compute_backoff(int attempt) const -> std::chrono::milliseconds {
    auto base_ms = 10.0 * std::pow(2.0, attempt);
    std::uniform_real_distribution<double> jitter(0.75, 1.25);
    auto ms = static_cast<int>(base_ms * jitter(rng_));
    return std::chrono::milliseconds(ms);
}

auto Channel::record_latency(std::chrono::microseconds latency) -> void {
    constexpr double kAlpha = 0.2;
    auto prev = ewma_latency_us_.load(std::memory_order_acquire);
    double current = static_cast<double>(latency.count());
    ewma_latency_us_.store(kAlpha * current + (1.0 - kAlpha) * prev,
                           std::memory_order_release);
}

auto Channel::active_stream_count() const -> size_t {
    size_t count = 0;
    std::lock_guard lock(mutex_);
    for (auto& pc : connections_) {
        auto pending = pc->pending.load(std::memory_order_acquire);
        if (pending > 0) count += static_cast<size_t>(pending);
    }
    return count;
}

auto Channel::total_requests() const noexcept -> uint64_t {
    return total_requests_.load(std::memory_order_relaxed);
}

auto Channel::total_failures() const noexcept -> uint64_t {
    return total_failures_.load(std::memory_order_relaxed);
}

auto Channel::avg_latency_ms() const noexcept -> double {
    return ewma_latency_us_.load(std::memory_order_acquire) / 1000.0;
}

}  // namespace vortex::rpc
