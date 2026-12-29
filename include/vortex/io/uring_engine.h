#pragma once

#include <vortex/io/engine.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <vector>

#ifdef VORTEX_USE_IO_URING
extern "C" {
#include <linux/io_uring.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
}
#endif

namespace vortex::io {

class UringEngine final : public IEngine {
public:
    struct Config {
        int queue_depth = 256;
        bool sqpoll = false;
        int sqpoll_idle_ms = 1000;
        bool sqpoll_cpu_affinity = false;
        int sqpoll_cpu = 0;
    };

    explicit UringEngine(Config config);
    ~UringEngine() override;

    UringEngine(const UringEngine&) = delete;
    UringEngine& operator=(const UringEngine&) = delete;

    [[nodiscard]] auto submit_read(int fd, void* buf, size_t len,
                                    void* user_data = nullptr) -> Error override;
    [[nodiscard]] auto submit_write(int fd, const void* buf, size_t len,
                                     void* user_data = nullptr) -> Error override;
    [[nodiscard]] auto wait_completions(std::span<IoCompletion> out,
                                         int min_completions = 1,
                                         int timeout_ms = -1) -> int override;
    [[nodiscard]] auto pending_count() const noexcept -> size_t override;
    [[nodiscard]] auto ring_fd() const noexcept -> int { return ring_fd_; }

private:
#ifdef VORTEX_USE_IO_URING
    static auto sys_io_uring_setup(unsigned entries, io_uring_params* p) -> int {
        return static_cast<int>(syscall(__NR_io_uring_setup, entries, p));
    }

    static auto sys_io_uring_enter(int fd, unsigned to_submit,
                                    unsigned min_complete, unsigned flags) -> int {
        return static_cast<int>(
            syscall(__NR_io_uring_enter, fd, to_submit, min_complete, flags, nullptr, 0));
    }

    [[nodiscard]] auto setup_ring(unsigned entries) -> Error;
    auto mmap_rings(unsigned entries, io_uring_params& params) -> Error;
    auto get_sqe() -> io_uring_sqe*;
    void submit();
    auto peek_cqe() -> io_uring_cqe*;
    void consume_cqes(unsigned count);

    io_uring_sqe* sqes_ = nullptr;
    io_uring_cqe* cqes_ = nullptr;
    unsigned* sq_head_ = nullptr;
    unsigned* sq_tail_ = nullptr;
    unsigned* sq_mask_ = nullptr;
    unsigned* sq_array_ = nullptr;
    unsigned* cq_head_ = nullptr;
    unsigned* cq_tail_ = nullptr;
    unsigned* cq_mask_ = nullptr;

    void* sq_ring_ = nullptr;
    void* cq_ring_ = nullptr;
    size_t sq_ring_bytes_ = 0;
    size_t cq_ring_bytes_ = 0;
    size_t sqe_bytes_ = 0;
    unsigned sq_ring_entries_ = 0;
#endif

    Config config_;
    int ring_fd_ = -1;
    std::atomic<size_t> pending_{0};
};

}  // namespace vortex::io
