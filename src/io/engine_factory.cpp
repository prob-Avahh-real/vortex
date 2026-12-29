#include <vortex/io/engine.h>
#include <vortex/io/epoll_engine.h>
#include <vortex/io/uring_engine.h>

namespace vortex::io {

auto create_engine(EngineType type) -> std::unique_ptr<IEngine> {
    if (type == EngineType::kIoUring) {
#ifdef VORTEX_USE_IO_URING
        UringEngine::Config config;
        config.sqpoll = false;  // SQPOLL often requires extra privileges
        auto engine = std::make_unique<UringEngine>(config);
        if (engine->ring_fd() >= 0) {
            return engine;
        }
#endif
    }

    return std::make_unique<EpollEngine>(EpollEngine::Config{});
}

}  // namespace vortex::io
