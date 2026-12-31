# 01: Tech decisions

[← Index](../README.md)

Each decision is recorded ADR-style: decision, why, alternatives rejected.

## ADR-1: Core in C++20 compiled to WebAssembly (Emscripten)
**Decision.** All pixel processing and decoding is C++20, compiled with Emscripten to WASM with `-msimd128`.

**Why.**
- Per-pixel work (downsampling, integral images, CLAHE, convolutions, CNN) needs SIMD. WASM SIMD128 runs at roughly 60–80% of native NEON speed. JS typed arrays run at roughly 10–25%.
- The same code builds natively, which makes unit tests and benchmarks fast and deterministic.
- zxing-cpp is C++, so reusing it is free.

**Rejected.**
- *Pure JS/TS*: too slow for the hard-frame cascade on an A53. It also has GC pauses.
- *Rust (rxing / own)*: viable, but rxing's decoders are less proven than zxing-cpp's. Mixing it with C++ adds build complexity.
- *WebGPU compute as the primary path*: not available on most low-end Android Chrome builds or older iOS. Kept as an optional accelerator in P6+.
- *Native `BarcodeDetector` (Shape Detection API)*: missing on iOS, desktop and Firefox, and its behavior is not controllable. Used only as a benchmark reference.

## ADR-2: Use zxing-cpp for bitstream decoding only
**Decision.** Vendor zxing-cpp (Apache-2.0) under `third_party/zxing-cpp` (git subtree, pinned tag). We call its **bit-matrix → content** decoders (QR, MicroQR, rMQR, DataMatrix, Aztec, PDF417) and its Reed–Solomon / Galois-field code. We also reuse its 1D symbology tables and checksum logic.

The following are **ours**:
- detection and localization
- binarization
- 1D edge and width estimation
- 2D grid fitting and soft sampling
- erasure-aware RS calls
- temporal fusion

**Why.** Decoding bitstreams is a solved and tedious problem. Read-rate gains come from everything *before* the bit matrix.

**Required patches** (list in `third_party/PATCHES.md`):
- Expose RS decoding with an **erasure list** (Forney with known erasure positions).
- Expose decoders that accept a `BitMatrix` plus per-module confidence.
- Strip its detectors and binarizers from the WASM build to save size.

## ADR-3: A Web Worker with three build variants
| Variant | Flags | Condition |
|---|---|---|
| `simd-mt` | `-msimd128 -pthread -sPTHREAD_POOL_SIZE=3` | `crossOriginIsolated === true` and `hardwareConcurrency ≥ 4` |
| `simd-st` | `-msimd128` | SIMD detected (`WebAssembly.validate` on a SIMD probe module) |
| `scalar-st` | none | fallback |

The engine always runs in a dedicated worker. In `simd-mt`, parallelism is **per-ROI** (decode candidates in parallel) and **per-tile** (preprocessing). It is never per-frame, because latency matters more than throughput. COOP/COEP headers: (`Cross-Origin-Embedder-Policy: credentialless`, `Cross-Origin-Opener-Policy: same-origin`).

## ADR-4: Frame acquisition with zero-copy luminance first
- Primary: `MediaStreamTrackProcessor` (in the worker where supported, or on the main thread and transferring `VideoFrame`), then `VideoFrame.copyTo(buffer, {rect, layout})` of the **Y plane only** when `format` is `I420` / `NV12`.
- Fallback A: `requestVideoFrameCallback` → `createImageBitmap(video, {resizeWidth, resizeHeight})` → transfer → `OffscreenCanvas.getContext('2d', {willReadFrequently:true}).getImageData` → RGBA→Y SIMD kernel.
- Fallback B (optional, P6): WebGL2 renders the video texture to a R8 framebuffer at the target size, then `readPixels`. This is good on devices with slow 2D canvas readback.

Details are in [03-camera-and-frames.md](03-camera-and-frames.md).

## ADR-5: Our own tiny int8 CNN runtime
**Decision.** A purpose-built inference path in `core/ml/` with fixed layer types (conv3x3, dwconv3x3, conv1x1, ReLU6, add, upsample). The weights are compiled in as a header, or loaded as a small binary blob.

**Why.** ONNX Runtime Web and TF.js cost 1–5 MB and their initialization is slow. A fixed 100k-param net needs about 20 KB of weights and about 15 KB of code.

## ADR-6: TypeScript wrapper and tooling
- TS 5.x strict, Vite library mode, ESM only, with no runtime dependencies.
- The WASM is loaded via `WebAssembly.instantiateStreaming`, with a `wasmBaseUrl` option. Files are content-hashed for caching.
- Tooling: Emscripten ≥ 3.1.60, CMake ≥ 3.25 with presets, clang-format, Vitest for TS, GoogleTest (or doctest) for C++, Playwright for browser tests.

## Browser support matrix
| Browser | Min | Variant | Frame path |
|---|---|---|---|
| Chrome Android | 94 | simd-st / simd-mt | MediaStreamTrackProcessor |
| Safari iOS | 16.4 | simd-st (mt if isolated) | createImageBitmap fallback |
| Firefox Android | 115 | simd-st | createImageBitmap fallback |
| Samsung Internet | 17 | simd-st | MSTP |
| Older | — | scalar-st | canvas |
