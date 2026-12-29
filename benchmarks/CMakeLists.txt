# Benchmarks
if(NOT TARGET benchmark::benchmark)
    find_package(benchmark CONFIG REQUIRED)
endif()

add_executable(vortex_benchmarks
    codec_bench.cpp
    flow_control_bench.cpp
    protocol_bench.cpp
    rpc_bench.cpp
    main.cpp
)

target_link_libraries(vortex_benchmarks PRIVATE vortex benchmark::benchmark)
target_compile_features(vortex_benchmarks PRIVATE cxx_std_23)
vortex_apply_warnings(vortex_benchmarks)
target_include_directories(vortex_benchmarks PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
