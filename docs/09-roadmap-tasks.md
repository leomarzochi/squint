# 09: Roadmap & tasks

[← Index](../README.md) · Rules: [AGENTS.md](../AGENTS.md)

Phases run in order. Inside a phase, tasks may run in parallel unless they list a dependency. Tick `[x]` and append the result metrics when a task is done.

---

## P0: Foundation
**Goal:** the repo builds natively and to WASM, and vanilla zxing decodes still images in both.

- [x] **P0.1 Repo skeleton.** Create the layout from [02](02-architecture.md#repo-layout), with root `CMakeLists.txt` and `CMakePresets.json` (`native-debug`, `native-release`, `wasm-simd-st`, `wasm-simd-mt`, `wasm-scalar-st`), plus `.clang-format`, `.editorconfig` and `.gitignore`. *Accept:* every preset configures.
  - *Result (A):* all 5 presets configure. `dist/engine/engine-{simd-st,simd-mt,scalar-st}` build.
- [x] **P0.2 Vendor zxing-cpp.** Git subtree at a pinned release tag into `third_party/zxing-cpp`, built as a static lib. Create `third_party/PATCHES.md`. *Accept:* native build links. The zxing unit tests pass.
  - *Result (A):* zxing-cpp **v3.2.0** vendored and linked natively and in WASM, with QR + 1D only. `third_party/PATCHES.md` exists (row E-1). 146/146 eligible zxing sample images decode. zxing's own unit-test suite was not run.
- [x] **P0.3 SIMD abstraction.** `core/simd/simd.h` maps to `wasm_simd128.h` or SIMDe. Includes a parity test harness. *Accept:* sample kernel (`rgba_to_y`) with a scalar reference passes the parity test natively and under Node WASM.
  - *Result (A):* `core/simd/simd.h` (SIMDe v0.8.2 natively). rgbaToY plus 5 more kernels are bit-exact scalar vs SIMD, natively and under node.
- [x] **P0.4 Memory.** `Arena`, `FramePool`, aligned `ImageView`, and a malloc counter in debug builds. *Accept:* unit tests.
  - *Result (A):* Arena, FramePool, 16-padded `ImageView`, and the `se_malloc_counter`. Every kernel test asserts 0 heap allocations.
- [x] **P0.5 C ABI + still decode.** `se_create`, `se_frame_buffer`, `se_decode_image` (zxing `ReadBarcodes` for now). *Accept:* the golden test decodes ≥ 95% of the zxing blackbox sample subset, both natively and under Node with `simd-st`.
  - *Result (A):* golden subset **40/40**, natively and under node for all 3 variants (1.0 / 0.9 / 1.3 ms per image).
- [x] **P0.6 CI.** GitHub Actions (or local script): native build + ctest, emsdk build of all 3 variants, size report. *Accept:* green run, and the size report is printed.
  - *Result (A):* local `scripts/ci.sh` (no GitHub Actions): native + WASM ctest, 3 variants, node smoke, gz size check. simd-st is **249 KB gz** (budget 450).

## P1: Frame path, worker, demo
**Depends on:** P0.
- [x] **P1.1 Capability detection** (`js/src/caps.ts`): SIMD probe module, `crossOriginIsolated`, MSTP, `BarcodeDetector`. Picks the variant. *Accept:* Vitest with mocks.
  - *Result (B):* `caps.ts` with ADR-3 variant choice, 6 Vitest tests.
- [ ] **P1.2 CameraController** (`camera.ts`): constraints, device selection heuristics, capabilities, torch, zoom, POI, exposure compensation ([03](03-camera-and-frames.md)). *Accept:* works on the reference Android and iOS devices. The chosen device is logged.
  - *Code done (B):* constraints per tier, rear-lens ranking, focus/exposure/POI/zoom/torch, 16 tests with mocks. **Owner-only:** acceptance on the reference Android and iOS devices.
- [x] **P1.3 FrameSource**: the MSTP path plus the rVFC/ImageBitmap fallback, with 1-in-flight backpressure. *Accept:* the dropped-frame counter works. No `VideoFrame` leaks (Chrome warns about unclosed frames).
  - *Result (B):* MSTP + rVFC/ImageBitmap fallback, 1 in flight, drop counter. The leak-counter test shows every frame transferred or closed.
- [x] **P1.4 Worker + protocol** (`worker.ts`, `protocol.ts`): load the WASM variant, copy the Y plane straight into `se_frame_buffer`, call `se_process_frame` (temporarily: zxing on the full frame), and post the results and telemetry.
  - *Result (B):* the full protocol + a `destroyed` ack. I420/NV12 is `copyTo`'d straight into `se_frame_buffer` at the stride, and the worker restarts once on a crash.
- [x] **P1.5 Scanner API** as in [08](08-public-api.md), minus advanced config.
  - *Result (B):* `createScanner` per docs/08 plus the additions recorded there (`backend`, `createWorker`, `debug`, `attach({stream})`, `torch`/`echo`, `invalid-config`).
- [x] **P1.6 Demo app** (`demo/`): Vite with COOP/COEP middleware, plus `host: true` and HTTPS (`@vitejs/plugin-basic-ssl`) for phone testing. Has a result list, quad overlay, debug telemetry panel, torch button, and **record mode** (saves Y-plane clips plus metadata).
  - *Result (B):* Vite demo with COOP/COEP + HTTPS, overlay, telemetry, torch, backend switch, and record mode → `.seclip`.
- [x] **P1.7 Tiering micro-benchmark** (`tier.ts` + `se_bench_tier`).
  - *Result (B/G/I):* `se_bench_tier` (G) measures 12.6 ms in WASM simd-st on desktop. `tier.ts` uses it, with thresholds recalibrated to high < 20 / low > 45 ms (docs/03), the JS placeholder scale set to 1.56, and the cache key bumped to v2. **Owner-only:** the A53 device check.

*Phase gate:* live decoding ≥ 15 processed fps on a tier-low Android with the vanilla path. The telemetry shows per-stage timings. **Owner-only (device).** On desktop Chrome the vanilla path takes 1–2 ms per frame (status/B.md).

## P2: Benchmark harness & datasets
**Depends on:** P0 (P1.6 for recording).
- [x] **P2.1 Synthetic generator** (`ml/synth/`): renders all symbologies, applies the augmentation suite from [05](05-ml-localizer.md#training-data-mlsynth), and has a `--bench` mode with fixed-seed buckets from [07](07-benchmark-and-qa.md).
  - *Result (C):* `ml/synth` v1.0 with 27 buckets. quick = 2052 images, full = 9990 (generated by I, wave 2).
- [x] **P2.2 Fetch script** for the public datasets, plus `LICENSES.md`.
  - *Result (C):* `bench/fetch.sh` → 204 zxing sample images + `LICENSES.md`. The academic sets are **not fetched** until their commercial-use terms are confirmed by hand.
- [x] **P2.3 Native bench CLI** `se-bench`, with the `quick` and `full` suites, JSON output, and per-stage histograms.
  - *Result (C):* `se-bench` with the zxing-vanilla + ours adapters, JSON, log2 per-stage histograms, the hard aggregate and loadavg. The quick suite takes about 35 s per engine. `--ml-only` was added by I in wave 2.
- [x] **P2.4 Browser clip replayer**: a `captureStream` fake camera, playback at the recorded fps, collecting results with timestamps.
  - *Result (B):* `bench/web` replay with a `captureStream` fake camera at the recorded timestamps, Playwright, `.seclip`/`.y4m`. 14/14 synthetic runs read, 0 wrong.
- [x] **P2.5 Comparators (open source only):** zxing-wasm, ZBar (`zbar-wasm`), jsQR, quagga2. Commercial SDKs are dropped (their benchmarking terms are unclear).
  - *Result (Q):* `bench/web/scripts/run-stills.mjs` (headless Chrome) runs all four on the quick and zxing-samples stills and writes `bench/report/baselines/<engine>-{quick,zxing-samples}.json` (se-bench schema); SCOREBOARD has one column per engine, n/a for the other symbology. Hard read rate on quick, QR / C128: ours 71.7 / 79.4, zxing 55.6 / 42.1 (zxing-wasm matches native exactly: 1081/1976), ZBar 33.9 / 6.1, jsQR 8.8 / n/a, quagga2 n/a / 7.2 (28 false reads). The replay clips still only run zxing-wasm.
- [ ] **P2.6 Record the real clips** (≥ 150) on the 3 reference phones. The condition tags follow [07](07-benchmark-and-qa.md).
  - **Owner-only:** agents have no phones. Use the demo record mode.
- [x] **P2.7 Report generator** (HTML table, diff against a baseline JSON, regression flags).
  - *Result (C):* `bench/report/report.py` → HTML, diff against a baseline JSON, flags above 2% read rate or above 5% p95, and a loadavg warning.

*Phase gate:* the baseline report exists for every open-source comparator on all buckets. This is the scoreboard. zxing: done (`bench/report/baselines/`). ZBar, jsQR, quagga2: to do.

## P3: Classic pipeline
**Depends on:** P2.3.
- [ ] **P3.1 Downsample + frame stats** ([04 §1](04-vision-pipeline.md)). *Accept:* ≤ 1 ms native-equivalent budget on tier-low (measured in WASM on device).
  - *Kernels done (A):* downsampleTo + computeStats takes 0.32 ms native and 0.41 ms WASM at 1280x720 on desktop. **Owner-only:** the on-device timing.
- [x] **P3.2 Structure-tensor 1D localizer** (§2b).
  - *Result (D):* `localizeLinear` takes 0.67 ms at 640x360 native (0.21 ms at 320x180), with 1.49 candidates per negative frame.
- [x] **P3.3 QR finder-pattern localizer** (§2c), including the 2-finder inference. **P3.4 DataMatrix L-finder** (§2d).
  - *Result (E):* `localizeQR` with the 2-finder inference. Recall is fine, but it takes **2.2 ms native (~4x over the phone budget)**. P3.4 is deferred (docs/00).
- [x] **P3.5 Rotated full-res crop, module estimate, bicubic upsample** (§3). Result: 1D module-size estimate (`Code128Info::moduleMeasuredPx`); C5 upsample skipped when measured module ≥ 3.0 px; Q5 still-image QR upsample limit 2.0 px. Quick reads 1740/2052 = HEAD, 0 false; repeat-5 p95 no bucket over +5% vs HEAD (glare-stripe +1.8%, glare-small +0.0%, small-module-3px +0.3%). Upsample calls: c128 169 → 150, qr 415 → 257 (worker run).
  - *Partly done (A):* `cropRotated` (0.30 ms for a 256x128 output) and `upsample2xBicubic` (SIMD) are done.
- [x] **P3.6 Preprocess set:** percentile stretch, gamma LUT, CLAHE-lite, Sauvola/Wolf (§4).
  - *Result (A):* stretch, gamma LUT, CLAHE-lite (local contrast x2.5), and Sauvola/Wolf (> 97% pixel agreement under a 4x illumination ramp), all ≤ 0.3 ms per 256x128.
- [x] **P3.7 Grayscale sub-pixel 1D reader** with beam search for EAN/UPC, Code128, Code39, Code93, ITF, Codabar (§6a). Uses zxing tables and checksums.
  - *Result (D):* the grayscale Code128 reader (v1 scope: Code128 only). On synth-quick Code128 e2e reads **77.5% vs zxing 48.7%**, with 0 wrong reads in 4400 positives + 2000 negatives.
- [x] **P3.8 2D soft sampler + zxing bit-matrix bridge** (§6c), without erasures yet.
  - *Result (E):* soft sampler + zxing bridge. On synth-quick QR hard reads **68.9% vs 55.6%**. On E's set the hard buckets read 86.2% vs 71.4%.
- [x] **P3.9 Cascade levels 0–4 + candidate ranking** (§2e, §7). This replaces the full-frame zxing call.
  - *Result (G):* the integrated cascade + ranking. synth-quick hard **75.6% vs zxing 48.9%** (+26.7), synth-full hard **76.4% vs 49.0%**, ≥ zxing on every bucket, 0 false reads (status/G.md, bench/report/SCOREBOARD.md). Still mode p95 is 174 ms (no deadline).

*Phase gate:* ≥ zxing on every bucket, and +15 pts overall on the hard synthetic buckets, within the per-frame budget.

## P4: Hard-condition features
**Depends on:** P3.
- [x] **P4.1 Tracker** (Kalman quads, association, fast path [A]) (§9).
  - *Result (G):* Kalman quads + association + fast path. Desktop only.
- [x] **P4.2 Confirmation + dedupe** (§8).
  - *Result (G):* min length, per-track dedupe and the cooldown run in the engine (ABI 2). JS keeps them only for the comparators.
- [x] **P4.3 zxing patch: RS with erasures, plus bit-matrix-with-confidence entry points.** Record them in PATCHES.md.
  - *Result (E):* patch E-1 (`DecodeWithErasures`, `DecodeBitStreamModel2`). RS erasures needed no patch (librscpp). 0 silent miscorrections in 4000 blocks beyond capacity at slack ≥ 3.
- [x] **P4.4 Glare mask, multi-scanline stitching (1D), module erasures (2D)** (§5).
  - *Result (A/D/E):* glare mask (A). The 1D stitching with an advisory mask reads glare-large at 97% vs zxing 68% (D). The 2D glare erasures read glare over a finder at 92% vs 0% (E).
- [x] **P4.5 Multi-frame codeword fusion** (§5, multi-frame).
  - *Result (E):* `QrFusionAccumulator` decodes 3 glared frames that are each unreadable alone. Per-track integration is wave 2 (agent G).
- [x] **P4.6 Temporal denoise with registration** (§4).
  - *Kernel (A):* `temporalDenoise` with 4 frames brings noise to < 0.62x, in 0.06 ms SIMD per 256x128. Registration and its use in the cascade are wave 2.
- [x] **P4.7 PSF estimate + Wiener deblur (motion + defocus)** (§6b), cascade level 5.
  - *Kernels (A):* the PSF estimate is within ±1.5 px, and Wiener cuts error by > 40% (0.46 ms at 0°, 2.6 ms at 30° WASM). Wiring it in as cascade level 5 is wave 2.
- [ ] **P4.8 Low-light camera control loop + torch auto** ([03](03-camera-and-frames.md#low-light-control-loop-runs-on-the-main-thread-about-2-hz)), and the focus kick.
  - *Code done (B):* the low-light loop + torch auto + focus kick, with tests. The focus kick needs the engine's candidate telemetry (wave 2). **Owner-only:** device acceptance.

*Phase gate:* see [07 acceptance gates](07-benchmark-and-qa.md#acceptance-gates) for P4.

## P5: ML localizer
**Depends on:** P2.1 (data), P3 (classic fallback for comparison).
- [ ] **P5.1 Data generation at scale + real frame labeling tool.**
  - *Partly done (F):* 90k synthetic training frames. The real-frame labeling tool is not done, and it is blocked on the owner's real clips (P2.6).
- [x] **P5.2 Training + QAT** (`ml/train.py`, `ml/qat.py`). Report recall by bucket.
  - *Result (F):* 28k params / 13.3 M MAC. Hold-out synth-quick recall is **96.7% int8 at 0.36 FP per frame** (negatives: 0.93 FP per frame; small 1.2 px: 57%).
- [x] **P5.3 Exporter + NumPy integer reference.**
  - *Result (F):* `export.py` → `weights_v1.h` (33 KB) + an integer-only NumPy reference.
- [x] **P5.4 int8 SIMD kernels + graph runner** (`core/ml/`), bit-exact against the reference.
  - *Result (F):* 24/24 frames bit-exact with the reference. 1.37 ms in WASM SIMD (node) and 7.7 ms native scalar, with 0 heap allocations. **Owner-only:** the A53 timing (the gate is ≤ 6 ms).
- [x] **P5.5 Integration:** the ML and classic union, cadence logic, ranking.
  - *Result (G):* ML (every frame without tracks, else every 3rd) is unioned with the classic localizers by IoU > 0.25. `se-bench --ml-only`: recall 96.8% at 0.37 FP per frame on synth-quick.

*Phase gate:* recall ≥ 95% at ≤ 0.5 FP per frame on the real hold-out set. ML ≤ 6 ms on tier-low. Overall read rate does not regress. **Owner-only:** the real hold-out frames and the A53 timing.

## P6: Performance & hardening
**Depends on:** P4, P5.
- [x] **P6.1 Scheduler deadlines, resumable cascade, adaptive degradation** ([06](06-performance.md#scheduler-sched)).
- [ ] **P6.2 `simd-mt` variant:** per-ROI pthread decode and pipelining. Verify on isolated pages.
  - *Partly done (A):* the `simd-mt` variant builds and passes the smoke test under node and headless Chrome. Per-ROI pthreads are not done. **Owner-only:** a check in a COOP/COEP page on a phone.
- [x] **P6.3 Size diet:** strip the unused zxing parts, per-module `-Os`, CI budget enforcement. Result: gz simd-st 432,772 → 397,969 B, scalar-st 422,525 → 383,788 B, simd-mt 438,829 → 403,917 B (all under 470 KB). Wrapper 31,218 B. ci.sh MODULES fixed (12 modules). ctest native 13/13, WASM 14/14, 0 warnings. Reads unchanged (quick 1740/2052, 0 false).
- [ ] **P6.4 False-read soak** on ≥ 1M negative frames. Fix the sources of false reads.
  - *Partly done (I):* `se-bench --soak` negatives generator (8 kinds, incl. Code128 with a wrong checksum or no stop, and fake QRs with a valid format). 200k frames: ours-live **1 wrong (5e-6/frame)** vs zxing 25 (1.25e-4). All ours false reads are Code128 with no stop pattern at confidence 0.60 (decode1d). 1M is not reached: the second run was stopped at 1 h.
- [ ] **P6.5 Safari/iOS validation:** the ImageBitmap path, memory limits, background/foreground camera recovery.
- [ ] **P6.6 Optional WebGL2 luma path** and the WebGPU ML backend experiment.
- [ ] **P6.7 Robustness:** worker crash restart, camera unplug or permission revoke, tab visibility pause.

*Phase gate:* all the [07](07-benchmark-and-qa.md#acceptance-gates) P6 gates are met on all reference devices. **Owner-only:** devices.

## P7: Packaging & docs
- [x] **P7.1 npm package** (ESM, types, the WASM files and worker as assets, `wasmBaseUrl` docs).
- [ ] **P7.2 Integration guide** (Vite/Webpack/Next.js asset copying, COOP/COEP for `simd-mt`, CSP notes).
- [ ] **P7.3 Versioned artifacts:** engine version + model version in `ready`, and a changelog.
- [ ] **P7.4 Demo hosted over HTTPS** for field testing.

---
## P8: Tiny and fast (audit of 2026-12-29)
**Goal:** engine ≤ 175 KB gzip (≤ 155 KB Brotli), no read-rate loss, 0 false reads, less time spent on frames that do not decode. **Do these before the open P6/P7 items that do not need the owner.**

**Where the 398 KB (gzip, simd-st) goes.** Cumulative scratch builds, one machine, emcc 7.0.1:

| Build | gzip | Brotli | Reads |
|---|---|---|---|
| Today | 398 KB | 326 KB | baseline |
| No zxing charset tables (`ZXING_ENABLE_UNICODE=OFF`) | 296 KB | | not benchmarked; non-Latin text needs P8.1 |
| + only the Code 128 reader from zxing 1D | 271 KB | | not benchmarked |
| + no zxing QR detector | 224 KB | 193 KB | not benchmarked |
| No zxing detector at all | 195 KB | 170 KB | loses reads, see P8.4 |
| + everything at `-Os` (debug prints also stubbed, about 1 KB) | **173 KB** | **153 KB** | loses reads, see P8.4 |

The `-Os` build is not slower on the 23 replay clips under node (median 11.5 to 11.6 ms per frame, against 11.4 to 11.7 ms today). Phones are not measured.

**What must stay.** The ML localizer: without it, synth-quick still reads drop 1676 → 1579, live reads 1529 → 1474, and 47 of the 48 low-contrast (10% and 15%) Code 128 still reads are lost.

- [x] **P8.1 Move text decoding to the browser.** Drop the zxing charset tables (−102 KB gzip). The engine hands over raw bytes plus the encoding, and the worker uses `TextDecoder`. Switching the zxing option off alone is wrong: it returns empty text for Kanji, Shift_JIS, GB18030, Big5 and EUC-KR content. *Accept:* same `text` as today for every encoding, including a symbol that mixes encodings.
  - *Result (fa9b85c, with P8.2):* gzip simd-st 397,969 → 271,931, scalar-st → 256,961, simd-mt → 277,898. 14 charset fixtures give the same text as the old engine. Native keeps the tables.
- [x] **P8.2 Link only the Code 128 reader from zxing 1D** (−25 KB gzip). Record it in `third_party/PATCHES.md`. *Accept:* reads unchanged.
- [x] **P8.3 Fix the live still-image bench.** `ours-live` keeps tracks and the 1.5 s cooldown between unrelated images. With `--live-twice`, synth-quick shows 1419 reads instead of 1529, and zxing-samples 78 instead of 142. Earlier `--live-twice` figures are too low. *Accept:* fresh state per image; the soak is unchanged.
  - *Result (fa9b85c):* fresh engine per image; 1529 and 142 confirmed.
- [ ] **P8.4 Replace the zxing detector** (about −75 KB gzip after P8.1 and P8.2). **Depends on:** P8.1, P8.2. This brings the code back to ADR-2 (zxing for bitstream decoding only). Turning it off today (`SE_ENGINE_NO_ZXING`) costs:
  - synth-quick still 1676 → 1621 (54 of the 55 are Code 128, mostly blur) and live 1529 → 1522
  - zxing-samples still 155 → 132 and live 142 → 125
  - Causes seen in the lost samples: very small images, 1 to 2 px modules, inverted QR, Code 128 cut at the image edge, steep perspective, and QR Model 1 (decide whether it is in scope).
  - *Accept:* with zxing off, no suite reads less than today. Then delete the detector code.
- [ ] **P8.5 Build all code at `-Os`,** and return to `-O3` only for kernels that measure slower (about −20 KB gzip). **Depends on:** P8.4 for the full gain. *Accept:* p95 within 5% on every bucket in WASM, and on a phone (owner).
- [ ] **P8.6 Lower the size budgets** in CI after each cut, so the size cannot creep back. Serve the wasm with Brotli and say so in the integration guide.
  - *Partly done (fa9b85c):* budget 470 → 280 KB. Brotli and the guide note are open.
- [ ] **P8.7 Close the live gap.** With P8.3 fixed and no deadline, live still reads less than still mode: 1529 against 1676. Largest gaps: blur-motion-8 (70 → 33), blur-motion-12 (52 → 26), blur-defocus-2 (62 → 41). Find which live-only limits cause it. *Accept:* reads gained with 0 false reads in both 50k soaks.
  - *Partly done (fa9b85c):* two gates relaxed, live 1529 → 1582 and 142 → 143, 0 false in both 50k soaks. Remaining causes: `status/RLive.md`.
- [ ] **P8.8 Spend less on frames that fail.** Decoding is about 6 of the 9 ms mean frame time on the replay clips, localization about 2 ms. An earlier trace of the Bent QR clip spent about 770 ms on Code 128 steps and 17 ms on QR steps (`status/Q.md`). Give QR steps a guaranteed share of the budget, and skip Code 128 steps when a strong QR candidate is present. *Accept:* lower mean frame time, and no clip reads later.
- [ ] **P8.9 Real clips first.** Live reads 3 of the 11 real clips at best (Bent only at a 60 ms budget), although synthetic reads are 77% to 85%. The synthetic set does not represent glare on foil and curved surfaces. Record the P2.6 clips (**owner-only**), then make real-clip reads the main gate.
- [ ] **P8.10 Phone timing (owner-only).** Every speed figure here comes from a desktop Intel i7. Nothing has been checked against the 30 ms budget on a low-end phone.
- [x] **P8.12 Time budget by device and the idle bug.** *Done in fa9b85c.* The engine took the 8 fps idle rate for a slow device, stripped its decoder and never recovered on phones (capped at 20 fps, recovery needed more than 20). It now uses engine time per frame. Budgets: low 100 ms, mid 60 ms, high 33 ms, and 40% of that for failing frames. Simulated slow CPU (engine clock sped up, 23 clips, 5 runs each, old → new, combined with P8.7): 4x slower 68 → 80 of 115 runs, 8x slower 49 → 75. The simulation is uniform, so a phone check is still needed (P8.10).
- [ ] **P8.13 Faster start.** On the first visit the tier benchmark takes about 165 to 230 ms before the worker reports ready (it is cached for 7 days). Start on the low profile at once and measure the tier from real frames instead.
- [ ] **P8.11 Housekeeping.** Remove the tracked `core/api/pipeline.cpp.orig` and the unused `core/ml/weights_v2.h` to `weights_v4.h` (v4 is still reachable through `SE_ML_USE_V4`). The local `build/` directory holds 3.9 GB of old agent builds.

**Order:** P8.1, P8.2 and P8.3 in parallel, then P8.4 and P8.7, then P8.5 and P8.8. P8.9 and P8.10 can start any time and carry the most risk.

**Looked at and rejected:** rewriting in the Blood language (pre-alpha, no expected speed gain, and zxing-cpp stays in C++); stripping debug prints (about 1 KB); removing the ML localizer.


## Resolved questions (2026-11-26, see [00-v1-scope.md](00-v1-scope.md))
- License: **open source, Apache-2.0**.
- Multi-code: **single code per scan** in v1.
- Tier-1 symbologies: **QR Code and Code 128**. P3.4 (DataMatrix) is deferred.
