#pragma once

#include <atomic>
#include <coroutine>
#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <thread>
#include <vector>

#include <vortex/io/engine.h>
#include <vortex/io/mpmc_queue.h>

namespace vortex::io {

// A unit of work that the scheduler can execute.
using TaskFunc = std::function<void()>;

class Scheduler {
public:
    struct Config {
        int num_workers = 0;  // 0 = num CPU cores
        int cpu_affinity_base = 0;  // Starting CPU to pin workers
        EngineType engine_type = EngineType::kEpoll;
    };

    explicit Scheduler(Config config);
    ~Scheduler();

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    auto start() -> Error;
    auto shutdown() -> Error;

    void schedule_local(TaskFunc task);
    void schedule_remote(TaskFunc task);

    [[nodiscard]] auto engine() -> IEngine&;

private:
    struct ScheduledTask {
        void (*func)(void*);
        void* arg;
    };

    using LocalQueue = detail::WorkStealingQueue<ScheduledTask, 256>;
    using GlobalQueue = detail::MPMCQueue<ScheduledTask, 1024>;

    struct Worker {
        int id = 0;
        std::thread thread;
        std::unique_ptr<IEngine> engine;
        std::unique_ptr<LocalQueue> local_queue;
        std::atomic<bool> running{false};
    };

    void worker_loop(Worker& w);
    void set_cpu_affinity(int worker_id);
    static void run_task(void* arg);

    Config config_;
    std::vector<std::unique_ptr<Worker>> workers_;
    std::unique_ptr<GlobalQueue> global_queue_;
    std::atomic<bool> running_{false};
};

}  // namespace vortex::io
