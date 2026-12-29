#include <vortex/io/uring_engine.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#ifdef VORTEX_USE_IO_URING

namespace vortex::io {

UringEngine::UringEngine(Config config) : config_(config) {
    auto depth = config_.queue_depth > 0 ? static_cast<unsigned>(config_.queue_depth) : 256u;
    (void)setup_ring(depth);
}

UringEngine::~UringEngine() {
    if (sqes_ != nullptr && sqes_ != MAP_FAILED) {
        ::munmap(sqes_, sqe_bytes_);
        sqes_ = nullptr;
    }
    if (cq_ring_ != nullptr && cq_ring_ != MAP_FAILED && cq_ring_ != sq_ring_) {
        ::munmap(cq_ring_, cq_ring_bytes_);
        cq_ring_ = nullptr;
    }
    if (sq_ring_ != nullptr && sq_ring_ != MAP_FAILED) {
        ::munmap(sq_ring_, sq_ring_bytes_);
        sq_ring_ = nullptr;
    }
    if (ring_fd_ >= 0) {
        ::close(ring_fd_);
        ring_fd_ = -1;
    }
}

auto UringEngine::setup_ring(unsigned entries) -> Error {
    io_uring_params params{};
    params.flags = 0;

    if (config_.sqpoll) {
        params.flags |= IORING_SETUP_SQPOLL;
        params.sq_thread_idle = static_cast<unsigned>(std::max(config_.sqpoll_idle_ms, 0));
    }
    if (config_.sqpoll_cpu_affinity) {
        params.flags |= IORING_SETUP_SQ_AFF;
        params.sq_thread_cpu = static_cast<unsigned>(std::max(config_.sqpoll_cpu, 0));
    }

    ring_fd_ = sys_io_uring_setup(entries, &params);
    if (ring_fd_ < 0) {
        return Error{Error::Code::kInternal, "io_uring_setup failed"};
    }

    return mmap_rings(entries, params);
}

auto UringEngine::mmap_rings(unsigned entries, io_uring_params& params) -> Error {
    (void)entries;
    sq_ring_entries_ = params.sq_entries;

    sq_ring_bytes_ = params.sq_off.array + params.sq_entries * sizeof(unsigned);
    cq_ring_bytes_ = params.cq_off.cqes + params.cq_entries * sizeof(io_uring_cqe);
    if ((params.features & IORING_FEAT_SINGLE_MMAP) != 0) {
        sq_ring_bytes_ = std::max(sq_ring_bytes_, cq_ring_bytes_);
        cq_ring_bytes_ = sq_ring_bytes_;
    }

    sq_ring_ = ::mmap(nullptr, sq_ring_bytes_, PROT_READ | PROT_WRITE,
                      MAP_SHARED | MAP_POPULATE, ring_fd_, IORING_OFF_SQ_RING);
    if (sq_ring_ == MAP_FAILED) {
        sq_ring_ = nullptr;
        return Error{Error::Code::kInternal, "mmap SQ ring failed"};
    }

    if ((params.features & IORING_FEAT_SINGLE_MMAP) != 0) {
        cq_ring_ = sq_ring_;
    } else {
        cq_ring_ = ::mmap(nullptr, cq_ring_bytes_, PROT_READ | PROT_WRITE,
                          MAP_SHARED | MAP_POPULATE, ring_fd_, IORING_OFF_CQ_RING);
        if (cq_ring_ == MAP_FAILED) {
            cq_ring_ = nullptr;
            return Error{Error::Code::kInternal, "mmap CQ ring failed"};
        }
    }

    sqe_bytes_ = params.sq_entries * sizeof(io_uring_sqe);
    sqes_ = static_cast<io_uring_sqe*>(
        ::mmap(nullptr, sqe_bytes_, PROT_READ | PROT_WRITE,
               MAP_SHARED | MAP_POPULATE, ring_fd_, IORING_OFF_SQES));
    if (sqes_ == MAP_FAILED) {
        sqes_ = nullptr;
        return Error{Error::Code::kInternal, "mmap SQEs failed"};
    }

    auto* sq = static_cast<char*>(sq_ring_);
    auto* cq = static_cast<char*>(cq_ring_);
    sq_head_ = reinterpret_cast<unsigned*>(sq + params.sq_off.head);
    sq_tail_ = reinterpret_cast<unsigned*>(sq + params.sq_off.tail);
    sq_mask_ = reinterpret_cast<unsigned*>(sq + params.sq_off.ring_mask);
    sq_array_ = reinterpret_cast<unsigned*>(sq + params.sq_off.array);
    cq_head_ = reinterpret_cast<unsigned*>(cq + params.cq_off.head);
    cq_tail_ = reinterpret_cast<unsigned*>(cq + params.cq_off.tail);
    cq_mask_ = reinterpret_cast<unsigned*>(cq + params.cq_off.ring_mask);
    cqes_ = reinterpret_cast<io_uring_cqe*>(cq + params.cq_off.cqes);
    return Error{};
}

auto UringEngine::get_sqe() -> io_uring_sqe* {
    if (ring_fd_ < 0 || sqes_ == nullptr) return nullptr;

    auto tail = *sq_tail_;
    auto head = __atomic_load_n(sq_head_, __ATOMIC_ACQUIRE);
    if (tail - head >= sq_ring_entries_) {
        return nullptr;
    }

    auto index = tail & *sq_mask_;
    auto* sqe = &sqes_[index];
    std::memset(sqe, 0, sizeof(io_uring_sqe));
    sq_array_[index] = index;
    __atomic_store_n(sq_tail_, tail + 1, __ATOMIC_RELEASE);
    return sqe;
}

void UringEngine::submit() {
    if (ring_fd_ < 0) return;
    if (!config_.sqpoll) {
        auto tail = *sq_tail_;
        auto head = __atomic_load_n(sq_head_, __ATOMIC_ACQUIRE);
        auto to_submit = tail - head;
        if (to_submit > 0) {
            sys_io_uring_enter(ring_fd_, to_submit, 0, 0);
        }
    }
}

auto UringEngine::submit_read(int fd, void* buf, size_t len, void* user_data) -> Error {
    auto* sqe = get_sqe();
    if (sqe == nullptr) {
        return Error{Error::Code::kResourceExhausted, "submission queue full"};
    }

    sqe->opcode = IORING_OP_READ;
    sqe->fd = fd;
    sqe->off = 0;
    sqe->addr = reinterpret_cast<uint64_t>(buf);
    sqe->len = static_cast<unsigned>(len);
    sqe->user_data = reinterpret_cast<uint64_t>(user_data);

    pending_.fetch_add(1, std::memory_order_release);
    submit();
    return Error{};
}

auto UringEngine::submit_write(int fd, const void* buf, size_t len, void* user_data) -> Error {
    auto* sqe = get_sqe();
    if (sqe == nullptr) {
        return Error{Error::Code::kResourceExhausted, "submission queue full"};
    }

    sqe->opcode = IORING_OP_WRITE;
    sqe->fd = fd;
    sqe->off = 0;
    sqe->addr = reinterpret_cast<uint64_t>(buf);
    sqe->len = static_cast<unsigned>(len);
    sqe->user_data = reinterpret_cast<uint64_t>(user_data);

    pending_.fetch_add(1, std::memory_order_release);
    submit();
    return Error{};
}

auto UringEngine::peek_cqe() -> io_uring_cqe* {
    if (cqes_ == nullptr) return nullptr;
    auto head = __atomic_load_n(cq_head_, __ATOMIC_ACQUIRE);
    auto tail = __atomic_load_n(cq_tail_, __ATOMIC_ACQUIRE);
    if (head == tail) return nullptr;
    return &cqes_[head & *cq_mask_];
}

void UringEngine::consume_cqes(unsigned count) {
    auto head = __atomic_load_n(cq_head_, __ATOMIC_RELAXED);
    __atomic_store_n(cq_head_, head + count, __ATOMIC_RELEASE);
}

auto UringEngine::wait_completions(std::span<IoCompletion> out,
                                    int min_completions,
                                    int timeout_ms) -> int {
    if (ring_fd_ < 0) return -1;

    int completed = 0;
    int waited = 0;

    while (completed < min_completions || (min_completions == 0 && completed == 0)) {
        auto* cqe = peek_cqe();
        if (cqe != nullptr) {
            while (cqe != nullptr && static_cast<size_t>(completed) < out.size()) {
                auto slot = static_cast<size_t>(completed);
                out[slot].fd = -1;
                out[slot].result = cqe->res;
                out[slot].user_data = reinterpret_cast<void*>(cqe->user_data);
                out[slot].bytes_transferred =
                    cqe->res > 0 ? static_cast<size_t>(cqe->res) : 0;
                completed++;
                consume_cqes(1);
                pending_.fetch_sub(1, std::memory_order_release);
                cqe = peek_cqe();
            }
            return completed;
        }

        if (min_completions == 0) {
            return 0;
        }
        if (timeout_ms == 0) {
            return completed;
        }
        if (timeout_ms > 0) {
            waited += 10;
            if (waited >= timeout_ms) break;
        }

        auto ret = sys_io_uring_enter(ring_fd_, 0, 1, IORING_ENTER_GETEVENTS);
        if (ret < 0 && ret != -EINTR && ret != -ETIME) {
            return -1;
        }
    }

    return completed;
}

auto UringEngine::pending_count() const noexcept -> size_t {
    return pending_.load(std::memory_order_acquire);
}

}  // namespace vortex::io

#else

namespace vortex::io {

UringEngine::UringEngine(Config config) : config_(config) {}
UringEngine::~UringEngine() = default;

auto UringEngine::submit_read(int, void*, size_t, void*) -> Error {
    return Error{Error::Code::kUnavailable, "io_uring not compiled in"};
}
auto UringEngine::submit_write(int, const void*, size_t, void*) -> Error {
    return Error{Error::Code::kUnavailable, "io_uring not compiled in"};
}
auto UringEngine::wait_completions(std::span<IoCompletion>, int, int) -> int { return 0; }
auto UringEngine::pending_count() const noexcept -> size_t { return 0; }

}  // namespace vortex::io

#endif
