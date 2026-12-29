# Vortex Performance Report

This report only includes numbers produced by the in-repo Google Benchmark binary.
Earlier drafts listed Protobuf / FlatBuffers / Cap'n Proto comparisons and
io_uring vs epoll cluster results that are **not** reproduced by any script in
this repository. Those figures have been removed.

## How to reproduce

```bash
cmake -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DVORTEX_BUILD_BENCHMARKS=ON \
  -DVORTEX_BUILD_TESTS=OFF
cmake --build build-release -j "$(nproc)"
./build-release/benchmarks/vortex_benchmarks --benchmark_min_time=0.15s
```

## Environment used for the numbers below

| Item | Value |
|------|-------|
| Date | 2026-12-29 |
| Host | Cloud VM, 4× Intel Xeon @ 2.40 GHz |
| Kernel | Linux 6.12.120+ |
| Compiler | GCC 14.2.0 |
| Build | `-DCMAKE_BUILD_TYPE=Release` |
| Command | `./build-release/benchmarks/vortex_benchmarks --benchmark_min_time=0.15s` |

These are microbenchmarks on a shared VM. Treat them as a baseline for this
repository, not as a production latency claim.

## Measured results

| Benchmark | CPU time |
|-----------|----------|
| `BM_WriteInt32` | 3.14 ns |
| `BM_WriteInt64` | 1.02 ns |
| `BM_WriteDouble` | 1.75 ns |
| `BM_WriteString32B` | 4.28 ns |
| `BM_WriteAllFields` | 79.8 ns |
| `BM_ReadInt32` | 3.90 ns |
| `BM_ReadDouble` | 2.23 ns |
| `BM_ReadAllFields` | 17.3 ns |
| `BM_SchemaFindField` | 0.174 ns |
| `BM_RoundTripAllTypes` | 126 ns (324.6 MiB/s) |
| `BM_FrameHeader_Encode` | 1.74 ns |
| `BM_FrameHeader_Parse` | 1.82 ns |
| `BM_FrameBuilder_DataFrame_64` | 27.8 ns |
| `BM_FrameParser_CompleteFrames` | 1839 ns / 100 frames |
| `BM_FlowControlWindowUpdate` | 17.4 ns |
| `BM_LoadBalancerPick` | 4.12 ns |
| `BM_CircuitBreakerAllowRequest` | 1.75 ns |
| `BM_ChannelCall` | 121 ns |

`BM_ChannelCall` currently measures the no-server failure path (`target=127.0.0.1`,
`port=0`). It is not an end-to-end RPC latency number.

## What is not claimed

- No comparison against Protobuf, FlatBuffers, or Cap'n Proto is published here,
  because those libraries are not benchmarked by this repository.
- No io_uring vs epoll QPS or tail-latency claim is published here.
- No "<100μs p99" product claim is published here.

Re-run the command above on the target machine before quoting any number.
