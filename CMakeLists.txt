cmake_minimum_required(VERSION 3.28)
project(vortex VERSION 0.2.0 LANGUAGES CXX)

# C++23 required
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Build options
option(VORTEX_BUILD_TESTS "Build unit tests" ON)
option(VORTEX_BUILD_BENCHMARKS "Build benchmarks" ON)
option(VORTEX_BUILD_EXAMPLES "Build examples" ON)
option(VORTEX_BUILD_CODEGEN "Build the IDL code generator" ON)
option(VORTEX_USE_IO_URING "Enable io_uring backend (Linux 5.19+)" ON)
option(VORTEX_USE_ASAN "Enable AddressSanitizer" OFF)
option(VORTEX_USE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
option(VORTEX_USE_TSAN "Enable ThreadSanitizer" OFF)

# Compiler warnings are applied only to Vortex targets so fetched
# GoogleTest / Benchmark sources are not built with -Werror.
function(vortex_apply_warnings target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic -Werror
            -Wshadow -Wnon-virtual-dtor -Wold-style-cast
            -Wcast-align -Wunused -Woverloaded-virtual
            -Wconversion -Wsign-conversion -Wnull-dereference
            -Wdouble-promotion -Wformat=2)
    endif()
endfunction()

# Sanitizers
if(VORTEX_USE_ASAN)
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address)
endif()
if(VORTEX_USE_UBSAN)
    add_compile_options(-fsanitize=undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=undefined)
endif()
if(VORTEX_USE_TSAN)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()

list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
include(Dependencies)

find_package(Threads REQUIRED)

if(VORTEX_BUILD_TESTS)
    enable_testing()
endif()

# Subdirectories
add_subdirectory(src)
if(VORTEX_BUILD_CODEGEN)
    add_subdirectory(codegen)
endif()
if(VORTEX_BUILD_TESTS)
    add_subdirectory(tests)
endif()
if(VORTEX_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
if(VORTEX_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
