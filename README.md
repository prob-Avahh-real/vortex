# Vortex RPC

**C++23 RPC framework** with a unary TCP runtime, a framed transport library, and a zero-copy codec.

[![CI](https://github.com/prob-Avahh-real/vortex/actions/workflows/ci.yml/badge.svg)](https://github.com/prob-Avahh-real/vortex/actions/workflows/ci.yml)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-blue)](https://en.cppreference.com/w/cpp/23)
[![License](https://img.shields.io/badge/license-Apache%202.0-green)](LICENSE)

Vortex is a from-scratch C++23 RPC toolkit. The current runtime supports unary request/response over TCP, static and DNS-SRV service discovery, load balancing, retries, circuit breaking, and Prometheus metrics. Framing, flow control, multiplexing, and the codec are implemented as libraries with unit tests.

## Quick Start

```bash
git clone https://github.com/prob-Avahh-real/vortex.git
cd vortex
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(nproc)"
ctest --test-dir build --output-on-failure
```

CMake will use installed GoogleTest / Google Benchmark when available, and otherwise fetch pinned upstream releases. vcpkg remains optional:

```bash
cmake -B build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake
```

## What is implemented

| Area | Status |
|------|--------|
| Unary RPC client/server over TCP | Implemented and covered by `RpcServer.EchoRoundTrip` |
| Static list, DNS SRV, in-memory registry | Implemented |
| etcd / Consul discovery | Not implemented; no stub backends are exported |
| Frame codec, parser, flow control, multiplexer | Implemented as libraries |
| io_uring / epoll engines | Implemented; io_uring falls back to epoll if setup fails |
| IDL codegen (`vortex-codegen`) | Built from source by CMake |
| Streaming RPC | Unary fallback only; not a separate streaming protocol |

## Architecture

```
Service IDL (.proto) → vortex-codegen → schema headers
        ↓
RPC Runtime (client / server / channel / LB / retry / circuit breaker)
        ↓
Unary TCP framing: method_id(2) + payload_len(4) + payload
        ↓
Transport libraries (frame / multiplex / flow control)
        ↓
Codec (constexpr schema + bounds-checked field access)
        ↓
I/O engines (io_uring with epoll fallback)
```

## Documentation

- [Getting Started](docs/getting-started.md)
- [Architecture](docs/architecture.md)
- [API Reference](docs/api.md)
- [Performance Report](PERFORMANCE.md)

## Building & Testing

```bash
# Prerequisites: CMake 3.28+, Ninja, GCC 14+ or Clang 19+

cmake -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DVORTEX_BUILD_TESTS=ON \
  -DVORTEX_BUILD_BENCHMARKS=OFF
cmake --build build -j "$(nproc)"
ctest --test-dir build --output-on-failure

# Sanitizers
cmake -B build-asan -G Ninja -DVORTEX_USE_ASAN=ON -DVORTEX_USE_UBSAN=ON
cmake --build build-asan -j "$(nproc)"
ctest --test-dir build-asan --output-on-failure
```

Clang 19+ is required with libstdc++ 14 because Clang 18 reports `__cpp_concepts=201907`, which hides `std::expected`.

## Directory Layout

```
vortex/
├── CMakeLists.txt
├── cmake/Dependencies.cmake
├── .github/workflows/ci.yml
├── docs/
├── include/vortex/
├── src/
├── tests/
├── benchmarks/
├── examples/
└── codegen/
```

## License

Apache License 2.0 — see [LICENSE](LICENSE).
