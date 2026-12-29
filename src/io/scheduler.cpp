#include <vortex/io/scheduler.h>

#include <algorithm>
#include <iostream>
#include <thread>

#ifdef __linux__
#include <pthread.h>
#endif

namespace vortex::io {

void Scheduler::run_task(void* arg) {
    auto* task = static_cast<TaskFunc*>(arg);
    (*task)();
    delete task;
}

Scheduler::Scheduler(Config config) : config_(config) {
    if (config_.num_workers <= 0) {
        config_.num_workers = static_cast<int>(std::thread::hardware_concurrency());
        if (config_.num_workers <= 0) {
            config_.num_workers = 4;
        }
    }

    workers_.reserve(static_cast<size_t>(config_.num_workers));
    global_queue_ = std::make_unique<GlobalQueue>();
}

Scheduler::~Scheduler() {
    if (running_.load(std::memory_order_acquire)) {
        (void)shutdown();
    }
}

auto Scheduler::start() -> Error {
    if (running_.load(std::memory_order_acquire)) {
        return Error{Error::Code::kInvalidArgument, "scheduler already running"};
    }

    running_.store(true, std::memory_order_release);

    // Publish every worker before any thread starts so worker_loop can
    // iterate workers_ without racing start()'s push_back.
    for (int i = 0; i < config_.num_workers; ++i) {
        auto worker = std::make_unique<Worker>();
        worker->id = i;
        worker->engine = create_engine(config_.engine_type);
        worker->local_queue = std::make_unique<LocalQueue>();
        worker->running.store(true, std::memory_order_release);
        workers_.push_back(std::move(worker));
    }

    for (auto& worker : workers_) {
        Worker* raw = worker.get();
        worker->thread = std::thread([this, raw]() {
            set_cpu_affinity(raw->id);
            worker_loop(*raw);
        });
    }

    return Error{};
}

auto Scheduler::shutdown() -> Error {
    running_.store(false, std::memory_order_release);

    for (auto& worker : workers_) {
        worker->running.store(false, std::memory_order_release);
    }

    for (auto& worker : workers_) {
        if (worker->thread.joinable()) {
            worker->thread.join();
        }
    }

    workers_.clear();
    return Error{};
}

void Scheduler::schedule_local(TaskFunc task) {
    schedule_remote(std::move(task));
}

void Scheduler::schedule_remote(TaskFunc task) {
    auto* heap_task = new TaskFunc(std::move(task));
    ScheduledTask queued{&Scheduler::run_task, heap_task};
    if (!global_queue_->try_enqueue(queued)) {
        run_task(heap_task);
    }
}

void Scheduler::worker_loop(Worker& w) {
    IoCompletion completion_buffer[64];

    while (w.running.load(std::memory_order_acquire) ||
           global_queue_->approx_size() > 0) {
        int tasks_processed = 0;

        if (w.engine) {
            auto n = w.engine->wait_completions(
                std::span<IoCompletion>(completion_buffer, 64), 0, 0);
            if (n > 0) {
                tasks_processed += n;
            }
        }

        for (int i = 0; i < 16; ++i) {
            auto task = w.local_queue->pop();
            if (!task.has_value()) break;
            task->func(task->arg);
            tasks_processed++;
        }

        for (int i = 0; i < 8; ++i) {
            auto task = global_queue_->try_dequeue();
            if (!task.has_value()) break;
            task->func(task->arg);
            tasks_processed++;
        }

        if (tasks_processed == 0) {
            for (auto& other : workers_) {
                if (other->id == w.id) continue;
                if (!other->running.load(std::memory_order_acquire)) continue;
                auto task = other->local_queue->steal();
                if (task.has_value()) {
                    task->func(task->arg);
                    tasks_processed++;
                    break;
                }
            }
        }

        if (tasks_processed == 0 && w.running.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    }
}

void Scheduler::set_cpu_affinity(int worker_id) {
#ifdef __linux__
    auto cpu = config_.cpu_affinity_base + worker_id;
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(static_cast<unsigned>(cpu), &cpuset);

    auto ret = pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
    if (ret != 0) {
        std::cerr << "vortex: warning: pthread_setaffinity_np failed for worker "
                  << worker_id << " cpu " << cpu << "\n";
    }
#else
    (void)worker_id;
#endif
}

auto Scheduler::engine() -> IEngine& {
    return *workers_.front()->engine;
}

}  // namespace vortex::io
