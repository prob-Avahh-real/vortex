# Resolve third-party dependencies.
#
# Prefer an installed package (vcpkg, distro, or CMAKE_PREFIX_PATH). If a
# package is missing, fetch a pinned upstream release so a clean checkout
# configures without a package manager.

include(FetchContent)

option(VORTEX_FETCH_DEPS "Fetch missing dependencies with FetchContent" ON)

if(VORTEX_BUILD_TESTS)
    find_package(GTest CONFIG QUIET)
    if(NOT GTest_FOUND)
        if(NOT VORTEX_FETCH_DEPS)
            message(FATAL_ERROR "vortex: GTest was not found and VORTEX_FETCH_DEPS is OFF")
        endif()
        message(STATUS "vortex: fetching GTest v1.15.2")
        FetchContent_Declare(GTest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG v1.15.2
            GIT_SHALLOW TRUE
        )
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(GTest)
    else()
        message(STATUS "vortex: using installed GTest")
    endif()
endif()

if(VORTEX_BUILD_BENCHMARKS)
    find_package(benchmark CONFIG QUIET)
    if(NOT benchmark_FOUND)
        if(NOT VORTEX_FETCH_DEPS)
            message(FATAL_ERROR "vortex: benchmark was not found and VORTEX_FETCH_DEPS is OFF")
        endif()
        message(STATUS "vortex: fetching benchmark v1.9.1")
        FetchContent_Declare(benchmark
            GIT_REPOSITORY https://github.com/google/benchmark.git
            GIT_TAG v1.9.1
            GIT_SHALLOW TRUE
        )
        set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
        set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
        set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(benchmark)
    else()
        message(STATUS "vortex: using installed benchmark")
    endif()
endif()
