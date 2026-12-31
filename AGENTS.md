# Rules for executing agents

Read [README.md](README.md) first, then the doc for your phase in [docs/09-roadmap-tasks.md](docs/09-roadmap-tasks.md).

## Toolchain on this machine (macOS 14, Intel i7, 8 threads)
Run this in every shell before building:
```sh
export PATH="$HOME/Library/Python/3.9/bin:$PATH"   # cmake 4.x, ninja (pip wheels)
export EMSDK_PYTHON="$HOME/.local/share/uv/python/cpython-3.12-macos-x86_64-none/bin/python3.12"
source "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1   # emcc 7.x, em++, node for WASM tests
```

### Building in parallel with other agents
- Use **your own build dir** and **only your modules**, so another owner's half-finished module cannot break you:
  ```sh
  cmake --preset native-release -B build/<you>-native -DSE_MODULES="common;frame;decode1d"
  cmake --build build/<you>-native && ctest --test-dir build/<you>-native --output-on-failure
  cmake --preset wasm-simd-st -B build/<you>-wasm -DSE_MODULES="..."   # WASM tests run under node
  ```
- Module convention: `core/<mod>/CMakeLists.txt` defines `add_library(se_<mod> STATIC ...)`, links `se_flags` PUBLIC, and adds tests with `se_add_test(test_<mod> SOURCES ... LIBS se_<mod> ...)` (doctest; test data under `core/tests/data/<mod>/`, path macro `SE_TEST_DATA_DIR`).
- zxing-cpp is target `ZXing` (built with only QR + 1D enabled). Include it as `#include "ReadBarcode.h"` etc.
- SIMD: guard WASM intrinsics with `#if defined(__wasm_simd128__)` and always keep a scalar path. Parity tests run in the `wasm-simd-st` build under node.
- Write your progress and results in `status/<you>.md` (not in the roadmap file, which the coordinator updates).
- **Only edit files in the directories you own.** If you need a change elsewhere, write it in your status file under "Requests".
- C++: Apple clang 15 (native), Emscripten latest (WASM).
- Python 3.9 with numpy 1.26, Pillow and torch 2.2.2 (CPU only). Do not upgrade them.
- Node 20 / npm 10 for `js/`, `demo/` and the browser harness.
- Shared contract types live in `core/common/types.h`. Do not change them without coordination.
- v1 scope: [docs/00-v1-scope.md](docs/00-v1-scope.md) (QR + Code 128, single code, Apache-2.0).

## How to pick up work
1. Take the **lowest-numbered unfinished task** in `docs/09-roadmap-tasks.md` whose dependencies are done.
2. Read the docs linked from that task. Do not redesign decisions recorded in `docs/01-tech-decisions.md`. If one of them is blocking you, write a proposal in `docs/adr/NNNN-title.md` and stop.
3. Implement, test, benchmark, then tick the task's checkbox and add a one-line result (metrics) under it.

## Definition of done (every task)
- [ ] Native build (`cmake --preset native-release`) passes unit tests (`ctest`).
- [ ] WASM builds for `simd-st` (and the other variants if the task touches them) compile with no warnings at `-Wall -Wextra`.
- [ ] Every new algorithm has unit tests with fixed input images in `core/tests/data/`.
- [ ] Bench run (`bench/run.sh --suite quick`) attached to the PR or task note. **No regression above 2% in read rate, and none above 5% in p95 latency, on any bucket**, unless the regression is explicitly justified.
- [ ] No heap allocation in the per-frame hot path (checked by the arena-allocator debug counter).
- [ ] Public TS types updated if the API changes (`docs/08-public-api.md` too).

## Conventions
- C++20, `-fno-exceptions -fno-rtti`. Errors are returned as `enum class Status`. Only `std::` headers that do not allocate implicitly in the hot path.
- Images: `struct ImageView { uint8_t* data; int w, h, stride; }`, Y8 only inside the core. Buffers are 64-byte aligned.
- SIMD: write once with `wasm_simd128.h` intrinsics wrapped in `core/simd/simd.h`. The native build maps them via SIMDe. Every SIMD kernel has a scalar reference and a test that checks they agree bit-for-bit.
- Names: `snake_case` files, `PascalCase` types, `camelCase` functions. TS uses strict mode.
- Each module directory has a short `README.md` stating its inputs, outputs and cost per frame.
- Reporting style is caveman, to save tokens. Final reports and `status/*.md` notes use short fragments and key numbers only, with the final report at most 15 lines. Failures and blockers are still stated plainly. Public docs (README, `docs/`) stay normal prose.

## No-go list
- **Never decompile, disassemble, inspect, copy or benchmark any commercial SDK**. Benchmark against open-source projects only (docs/07).
- Do not add ONNX Runtime Web, TF.js, OpenCV.js or other multi-MB dependencies.
- Do not change zxing-cpp outside `third_party/zxing-cpp/`. Every patch goes into `third_party/PATCHES.md` (file, reason, upstream status).
- Do not put work on the main thread except camera control and drawing.
- Do not use training data whose license forbids commercial use.
