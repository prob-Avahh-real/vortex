# Vortex RPC Code Generator

`vortex-codegen` parses a `.proto`-compatible IDL file and emits a C++ header with:
- `constexpr Schema<N>` tables for each message
- enums and nested message layouts
- service method identifiers

## Build

The generator is built by the top-level CMake project:

```bash
cmake -B build -G Ninja -DVORTEX_BUILD_CODEGEN=ON
cmake --build build --target vortex-codegen
```

## Usage

```bash
./build/codegen/vortex-codegen --lang=cpp --out=generated/ my_service.proto
```

## Architecture

```
.proto file → hand-written recursive-descent parser → AST → C++ generator
```

## Status

Implemented and covered by the `vortex_codegen_order` CTest case, which generates
headers from `codegen/test_order.proto`.
