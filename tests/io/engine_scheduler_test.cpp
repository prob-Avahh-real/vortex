#include <gtest/gtest.h>
#include <vortex/io/engine.h>
#include <vortex/io/scheduler.h>

#include <atomic>
#include <chrono>
#include <thread>

using namespace vortex::io;

TEST(EngineFactory, CreatesUsableEngine) {
    auto engine = create_engine(EngineType::kEpoll);
    ASSERT_NE(engine, nullptr);
    EXPECT_EQ(engine->pending_count(), 0u);

    auto uring = create_engine(EngineType::kIoUring);
    ASSERT_NE(uring, nullptr);
}

TEST(Scheduler, RunsSubmittedTasks) {
    Scheduler::Config cfg;
    cfg.num_workers = 2;
    cfg.engine_type = EngineType::kEpoll;
    Scheduler scheduler(cfg);
    ASSERT_FALSE(scheduler.start());

    std::atomic<int> counter{0};
    for (int i = 0; i < 32; ++i) {
        scheduler.schedule_remote([&counter]() { counter.fetch_add(1); });
    }

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (counter.load() < 32 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_EQ(counter.load(), 32);
    EXPECT_FALSE(scheduler.shutdown());
}
