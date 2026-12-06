# Agent A (foundation): status

Scope: P0.1, P0.3, P0.4, P0.5, P0.6 plus the kernels for P3.1, P3.5, P3.6, P4.6 and P4.7. All deliverables are done.
Build dirs: `build/A-native`, `build/A-native-debug`, `build/A-wasm` (simd-st with tests), `build/A-wasm-<variant>` (engine only).

## What is done
| Deliverable | Where | Notes |
|---|---|---|
| P0.3 SIMD wrapper | `core/simd/simd.h`, `core/simd/parity.h` | WASM uses `wasm_simd128.h`. Native uses **SIMDe v0.8.2** (vendored at `third_party/simde`, MIT, single amalgamated header), so the SIMD paths are compiled and parity-tested natively too. `scalar-st` sets `SE_SIMD=0`. `parity.h` provides a deterministic RNG and bit-exact compare. |
| P0.4 memory | `core/mem/arena.h`, `malloc_counter.h` | `Arena` (64-byte aligned, reset/mark/rewind/`ArenaScope`, `allocImage` with stride padded to 16), `FramePool`, and the counting `operator new` (`se_malloc_counter`, auto-linked with `-DSE_DEBUG_MALLOC_COUNTER=ON`). |
| Frame ops | `core/frame/frame_ops.h` | rgbaToY, downsample2x, downsampleTo, cropRotated, upsample2xBicubic, integral images (sum u32 + squared u64). |
| Preprocess | `core/preprocess/preprocess.h` | computeStats, percentileStretch / stretchLut / gammaLut / applyLut, claheLite, sauvola (Sauvola + Wolf, binary or threshold map, plus a variant that reuses the integral image), glareMask (+ bloom ring), temporalDenoise, estimateMotionPsf, wienerDeblur1D (any angle), gaussianDeblur, Fft. |
| P0.5 C ABI | `core/api/api.h`, `api.cpp`, `zxing_bridge.cpp` | Vanilla path: stats on a 1/4 downsample, then zxing `ReadBarcodes` (QR + Code128). `// INTEGRATION POINT` in `api.cpp`. |
| P0.1/P0.6 WASM | `wasm/CMakeLists.txt`, `wasm/build.sh`, `wasm/smoke_test.mjs` | `engine-{simd-st,simd-mt,scalar-st}.{js,wasm}` in `dist/engine/`. |
| CI | `scripts/ci.sh` | Native build + ctest, WASM simd-st build + ctest, 3 variants, node smoke on all three, gz size budget check. Uses `-j4` by default (`JOBS`). |
| Licensing | `LICENSE` (Apache-2.0, copied from zxing-cpp), `NOTICE`, `third_party/PATCHES.md` | PATCHES table is empty. The RS-erasure patch from agent E is expected as the next entry. |
| Golden data | `core/tests/data/api/` | 40 PGMs (22 Code128 + 18 QR) with `.txt` expected text and `manifest.txt`, converted from zxing `test/samples/{qrcode-1..4,code128-1,2}`. The selection is deterministic: all Code128 files, plus every 7th of the 124 eligible QR files. |

## Test results
Native (`ctest --test-dir build/A-native`, Apple clang 15, SIMDe):
```
1/6 Test #1: test_common ......................   Passed    0.01 sec
2/6 Test #2: test_simd ........................   Passed    0.00 sec
3/6 Test #3: test_mem .........................   Passed    0.01 sec
4/6 Test #4: test_frame .......................   Passed    0.02 sec
5/6 Test #5: test_preprocess ..................   Passed    0.39 sec
6/6 Test #6: test_api .........................   Passed    0.39 sec
100% tests passed out of 6
```
WASM simd-st (`ctest --test-dir build/A-wasm`, emcc 7.0.1, node):
```
1/7 Test #1: test_common ......................   Passed    0.27 sec
2/7 Test #2: test_simd ........................   Passed    0.06 sec
3/7 Test #3: test_mem .........................   Passed    0.06 sec
4/7 Test #4: test_frame .......................   Passed    0.08 sec
5/7 Test #5: test_preprocess ..................   Passed    0.18 sec
6/7 Test #6: test_api .........................   Passed    0.16 sec
7/7 Test #7: wasm_smoke_simd-st ...............   Passed    0.14 sec
100% tests passed out of 7
```
`native-debug` (malloc counter ON): 6/6 pass. ld prints a harmless "duplicate libraries" warning. All of our code compiles with no warnings at `-Wall -Wextra`.

- **Golden (P0.5):** the subset decodes **40/40** natively, in WASM ctest, and through the C ABI in node for simd-st, simd-mt and scalar-st (avg 1.0 / 0.9 / 1.3 ms per image). All **146/146** eligible files from those sample dirs also decode (`SE_GOLDEN_DIR=<converted dir> test_api`).
- **SIMD parity:** every SIMD kernel is bit-exact with its scalar reference, natively (SIMDe) and in WASM. This covers rgbaToY, downsample2x, upsample2xBicubic, applyLut, glareMask and temporalDenoise.
- **No heap allocation:** a test in each of test_frame and test_preprocess asserts `AllocCounter.delta()==0` over every kernel. `se_telemetry.heap_allocs` reports the per-call count, which is currently non-zero only because of zxing.
- **Synthetic accuracy checks:**
  - noiseSigma lands within 12% of the true value (3, 8, 15).
  - Sauvola, Sauvola k=0.2 and Wolf each agree with ground truth on more than 97% of pixels on bars under a 4x illumination ramp. A global threshold scores below 85%.
  - CLAHE raises local contrast by more than 2.5x.
  - The PSF estimate is within ±1.5 px for L = 5, 9, 15, 7 (vertical), and within 2 px / 12° at 30°.
  - Wiener cuts the error by more than 40% on horizontal and vertical bars and by more than 20% at 30°. Gaussian deblur cuts it by more than 25%.
  - temporalDenoise with 4 frames reduces noise to below 0.62x.

## Timings (ms, best of 25)
Measured with 3 agents running (load average about 4). Frame-level kernels run at 1280x720, ROI kernels at 256x128. Native means x86 i7 with SIMDe. WASM means the simd-st build under node 20.

**Earlier timings taken under load average ~65 (6 agents building) were 3–10x inflated and are unreliable. They are not used here.**

| kernel | size | native | WASM simd-st |
|---|---|---|---|
| rgbaToY scalar / simd | 1280x720 | 0.209 / 0.206 | 0.791 / **0.294** |
| downsample2x scalar / simd | 1280x720 | 0.032 / 0.026 | 0.045 / 0.037 |
| downsampleTo → 320x180 | 1280x720 | 0.191 | 0.264 |
| downsampleTo → 160x120 | 1280x720 | 0.094 | 0.145 |
| integral sum / sum+sq | 1280x720 | 0.458 / 0.830 | 0.659 / 1.496 |
| computeStats | 320x180 | 0.127 | 0.173 |
| downsampleTo + computeStats (P3.1) | 1280x720 | 0.317 | **0.407** |
| cropRotated | 256x128 out | 0.302 | 0.516 |
| upsample2xBicubic scalar / simd | 256x128 → 512x256 | 0.175 / 0.054 | 0.187 / 0.085 |
| percentileStretch | 256x128 | 0.024 | 0.034 |
| applyLut scalar / simd | 1280x720 | 0.327 / 0.323 | 0.360 / 0.485 |
| claheLite 8x8 | 256x128 | 0.121 | 0.214 |
| sauvola / wolf (w=15) | 256x128 | 0.188 / 0.302 | 0.278 / 0.436 |
| glareMask scalar / simd | 256x128 | 0.290 / 0.027 | 0.370 / 0.027 |
| glareMask simd | 1280x720 | 0.596 | 0.571 |
| temporalDenoise n=4 scalar / simd | 256x128 | 0.318 / 0.052 | 0.392 / 0.060 |
| estimateMotionPsf | 256x128 | 0.103 | 0.144 |
| wienerDeblur1D 0° L=7 | 256x128 | 0.461 | 0.463 |
| wienerDeblur1D 30° L=7 | 256x128 | 1.770 | 2.597 |
| gaussianDeblur σ=1.5 | 256x128 | 0.955 | 0.969 |

- The 16-swizzle SIMD LUT is slower than scalar in WASM, so `applyLut` always dispatches to scalar. `applyLutSimd` is kept but unused.
- An A53 is likely 3–5x slower than this desktop. Even so, P3.1 (0.4 ms here) and the docs/04 ROI targets (CLAHE ≤ 1 ms, Wiener ≤ 2 ms per 256x128) look reachable. The oblique Wiener (2.6 ms) is the exception: it pays for two extra bilinear resamples.
- To reproduce: `build/A-native/core/preprocess/se_kernel_bench` and `node build/A-wasm/core/preprocess/se_kernel_bench.js`.

## Sizes (`dist/engine/`, gzip -9)
| file | raw | gz | budget (docs/06) |
|---|---|---|---|
| engine-simd-st.wasm | 495,915 | **248,689** | 450 KB ✓ |
| engine-simd-mt.wasm | 508,781 | **253,169** | 470 KB ✓ |
| engine-scalar-st.wasm | 525,940 | 254,338 | — |
| engine-simd-st.js / simd-mt.js / scalar-st.js | 7,567 / 20,909 / 14,810 | 2,647 / 6,407 / 3,830 | — |

## Decisions and deviations (please review)
1. **zxing exceptions in WASM.** zxing's QR decoder throws and catches internally, so building it without catching would abort the module on a malformed symbol.
   - zxing is built with exceptions: `-fwasm-exceptions` for simd-st and simd-mt (Chrome 95+, Safari 15.2+, Firefox 100+), and JS-based `-fexceptions` for scalar-st, the old-browser fallback.
   - The setting is controlled by the `SE_WASM_EH` cache var in the root CMakeLists.txt.
   - Our code stays `-fno-exceptions`. `core/api/zxing_bridge.cpp` is the only TU that includes zxing headers and catches everything.
2. **`se_telemetry`.** docs/08 names both a type and a function `se_telemetry`. The header therefore declares `struct se_telemetry` (no typedef) plus `const struct se_telemetry* se_telemetry(se_engine*)`, the same pattern as `stat()`. The WASM export is `_se_telemetry`. C/C++ callers must write `struct se_telemetry`.
3. **Additions to docs/08's ABI:**
   - `se_frame_stride` (rows are padded to 16, so JS must honor the stride).
   - `se_rgba_buffer` / `se_ingest_rgba` for the ImageBitmap/RGBA fallback.
   - `se_abi_version`, `se_sizeof_*`, `se_version`, `se_config_alloc/free`.
   - Struct layouts are fixed and `static_assert`ed: `se_config` 64 B, `se_result` 4160 B (text at offset 64), `se_telemetry` 128 B.
4. **No closure compiler.** `--closure 1` needs a Java runtime, which is not installed. `SE_WASM_CLOSURE` defaults to OFF and the JS glue is still only 2.6–6.4 KB gz.
5. **ESM glue naming.** The glue is ES6 with a `.js` name, so `dist/engine/package.json` (`{"type":"module"}`) exists only for node.
6. **Single-frame pool.** `se_create` keeps one Y8 frame of `max_width x max_height` (default 1920x1080), an 8 MB per-frame arena, and the RGBA buffer, which is allocated lazily on the first `se_rgba_buffer` call. The heap is fixed at 48 MB.
7. **Root CMake additions.** Existing conventions are unchanged. New items:
   - `SE_USE_SIMDE` (default ON natively) and `SE_DEBUG_MALLOC_COUNTER`.
   - `SE_EXTRA_DIRS` (default `wasm;bench/cli`), so an owner can skip other agents' subprojects.
   - `se_add_test` now defines `DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS` on test sources, so `REQUIRE` works under `-fno-exceptions`.
   - zxing gets `-msimd128` / `-pthread` in the matching variants. `-pthread` is required for simd-mt to link.

## Known gaps
- The zxing path allocates per frame (`heap_allocs > 0`). Our own stages do not. This goes away when wave 2 replaces the full-frame call.
- `se_process_frame` ignores `budget_ms` until the scheduler lands. In live mode it runs zxing with tryHarder, tryRotate and tryInvert off unless `try_harder=1`. `confidence` is always 1.0 and `track_id` is -1.
- The FFT is scalar radix-2 (it auto-vectorizes). There is no SIMD for cropRotated, CLAHE, Sauvola or the integral images; those are gather or prefix-sum bound.
- `estimateMotionPsf` relies on the structure-tensor direction. On strongly anisotropic content, such as the bars of a 1D code, pass `angleHintRad` from the track velocity.
- I have no on-device (A53 / iPhone) numbers. I verified the simd-mt smoke test only under node, not in a COOP/COEP browser page.

## Requests for other owners
- **Agent B (js/):** load `dist/engine/engine-<variant>.js` (default export `createEngine`) and use the byte offsets in `core/api/api.h`. Write Y8 rows at `se_frame_stride()`. Use `se_rgba_buffer` + `se_ingest_rgba` for the RGBA fallback. The telemetry getter is `_se_telemetry`. `stage_ms[0]` (ingest) is set only by `se_ingest_rgba`, so JS should add its own copy time.
- **Wave 2 (track/sched/cascade owners):** plug in at `// INTEGRATION POINT` in `core/api/api.cpp`. Take scratch from `e->arena` (reset per frame) and write into `e->scratchResults` / `e->scratchFlags`.
- **Agent E:** add the RS-erasure patch row to `third_party/PATCHES.md`. zxing is still unmodified.
- **Bench owner:** `bench/cli/src/engine_ours.cpp` already uses `struct se_telemetry` correctly. When I built, the bench subproject failed to compile once, while that file was being edited. My builds now pass `-DSE_EXTRA_DIRS=` to skip it.
- **Coordinator:** please review deviations 1–3 and, if accepted, reflect `se_frame_stride` / `se_rgba_buffer` and the `struct se_telemetry` naming in docs/08. Roadmap ticks: P0.1 (my presets + wasm), P0.3, P0.4, P0.5 and P0.6 are done. P3.1, P3.5 and P3.6 kernels are done, minus the module estimate. P4.6 and P4.7 kernels are done.
