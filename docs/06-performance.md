# 06: Performance

[← Index](../README.md)

## Reference devices (buy or borrow before P1 ends)
| Tier | Example | SoC | Browser |
|---|---|---|---|
| low | Samsung Galaxy A03/A04e, Moto E13, Nokia C-series (Android Go) | Cortex-A53/A55, ≤ 4 GB | Chrome stable |
| low-iOS | iPhone 8 / SE 2nd gen | A11/A13 | Safari 16.4+ |
| mid | Galaxy A14/A15, Redmi Note 12 | A76+A55 | Chrome |
| high | Pixel 7+, iPhone 13+ | — | Chrome / Safari |

## Per-frame budget (tier-low, 1280x720)
| Stage | Budget |
|---|---|
| Ingest (Y-plane copy or RGBA→Y) | ≤ 3 ms |
| Downsample + stats | ≤ 2 ms |
| Tracker fast path | ≤ 4 ms |
| ML localizer (or classic) | ≤ 6 ms |
| Decode cascade (all ROIs) | ≤ 15 ms |
| **Total** | **≤ 30 ms** (≥ 15 processed fps alongside the camera and UI) |

Time-to-first-read in normal light: ≤ 400 ms p50, ≤ 800 ms p95 (measured from `attach()` resolving to the first result).

## Scheduler (`sched/`)
- `Scheduler::begin(deadlineMs)`. `timeLeft()` uses `emscripten_get_now()`.
- The work items are `(track|candidate, cascadeLevel)`. They sit in a priority queue: tracks first, then candidates by score, and lower levels first.
- Every cascade step is atomic and short (≤ 3 ms). The scheduler checks the deadline between steps. Items left over are stored on the track/candidate and resume next frame.
- Adaptive: when the mean engine time per frame stays above 1/12 s for 2 s, shrink the max cascade level and N candidates. Grow them back when it is below 1/20 s. The frame rate itself is not used, because the JS side idles at 8 fps on purpose.
- The budget is a ceiling for frames with an undecoded candidate: 100 ms on tier-low, 60 ms on mid, 33 ms on high. Blurry or repeatedly failing frames get 40% of it.
- In `simd-mt`, the top-K ROIs are dispatched to the pthread pool. The main worker thread does localization for the next frame meanwhile (pipelining, one frame of latency at most).

## Memory
- Fixed WASM heap: 48 MB on tier-low, 64 MB otherwise. `ALLOW_MEMORY_GROWTH=0` avoids the growth stalls and the detached views.
- Arenas: a frame arena reset every frame, plus persistent track storage. A debug counter asserts zero `malloc` calls after warm-up.
- All image buffers are 64-byte aligned with the stride padded to 16.

## Build flags (`wasm/CMakePresets.json`)
```
common:  -O3 -flto -fno-exceptions -fno-rtti -DNDEBUG
         -sENVIRONMENT=worker -sMODULARIZE=1 -sEXPORT_ES6=1 -sALLOW_MEMORY_GROWTH=0
         -sINITIAL_MEMORY=48MB -sSTACK_SIZE=1MB -sFILESYSTEM=0 -sASSERTIONS=0
         -sEXPORTED_FUNCTIONS=[_se_*,_malloc,_free] --closure 1
simd-*:  -msimd128            (no -mrelaxed-simd: keep plain SIMD128 for Safari 16.4)
simd-mt: -pthread -sPTHREAD_POOL_SIZE=3 -sSHARED_MEMORY=1
post:    wasm-opt -O3 --enable-simd [--enable-threads]
```
- Profile-guided choices: check `-Os` vs `-O3` per module. Decoders may be `-Os` to save size, kernels must be `-O3`.

## Size budget
| Artifact | gz target |
|---|---|
| engine-simd-st.wasm (incl. zxing decoders + model) | ≤ 280 KB (265 KB measured) |
| engine-simd-mt.wasm | ≤ 280 KB (271 KB measured) |
| JS wrapper + worker | ≤ 35 KB |

Measured in CI. The build fails if any engine wasm is over 280 KB gz or the JS wrapper is over 35 KB gz.

## Profiling
- Native: `perf` / Instruments on the native build with the same code paths.
- Browser: Chrome DevTools remote profiling (`chrome://inspect`) on the device. Per-stage `telemetry` timings are shown in the demo's debug overlay.
- Bench CLI flag `--per-stage` prints the stage histograms.

## Hot-path rules
- No `std::vector` growth, `std::string` or `std::function` in the hot path.
- LUTs for gamma and the RGB→Y weights. Integral images in `uint32` (720p fits).
- Prefer separable filters. Box filters via the integral image. FFT only on small ROIs.
- Avoid JS↔WASM chattiness: one call per frame (`se_process_frame`). Results are written into a preallocated struct array that JS reads as a typed-array view.
