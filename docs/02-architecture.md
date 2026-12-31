# 02: Architecture

[← Index](../README.md)

## Data flow
```
┌──────────────── Main thread ────────────────┐        ┌───────────────────── Engine Worker ─────────────────────┐
│ Scanner (public API)                         │        │ FrameIngest ── Y8 frame (pooled buffer)                  │
│  ├─ CameraController (getUserMedia, torch,  │ frames │   │                                                      │
│  │   exposure, zoom, focus POI)              │ ─────► │ Scheduler (deadline per frame, tier config)              │
│  ├─ FrameSource (MSTP | rVFC+ImageBitmap)    │        │   ├─[A] Tracker fast path: ROIs from previous frames    │
│  ├─ Overlay renderer (quads, debug)          │ ◄───── │   ├─[B] Localizer: ML heatmap + classic fallback        │
│  └─ Event bus (result, telemetry, error)     │results │   ├─[C] Candidate ranking, full-res crop, upsample      │
└──────────────────────────────────────────────┘        │   ├─[D] Enhancement cascade per ROI                     │
                                                        │   ├─[E] Decoders: 1D grayscale readers / 2D sampler →    │
                                                        │   │      zxing bit decoders (+RS erasures)               │
                                                        │   └─[F] Temporal fusion, confirmation, dedupe            │
                                                        │ (simd-mt: pthread pool for [D]/[E] per ROI)              │
                                                        └──────────────────────────────────────────────────────────┘
```

## Per-frame sequence
1. Main thread receives a frame. If a frame is already in flight, **drop it** (close the `VideoFrame`). Otherwise transfer it to the worker.
2. Worker copies the Y plane into a pooled `Frame` (or converts RGBA→Y), and closes the frame.
3. `Scheduler::begin(frame, deadline = tier.budgetMs)`.
4. Run [A]: for each live track, predict the ROI, then run decode on that ROI at the cascade level it last succeeded at.
5. If budget remains, run [B]: downsample to 160x120 → stats → ML heatmap (or classic) → candidate list, after suppressing candidates that overlap tracks that were already decoded.
6. [C]→[D]→[E] for the candidates in score order, until the deadline. Unfinished cascade steps are stored on the track and continue next frame.
7. [F] updates the tracks, fuses soft bits/codewords, and emits confirmed results.
8. Post `{results, telemetry}` back. The main thread updates the overlay and fires events.

## Core modules (`core/`)
| Dir | Responsibility | Key types / functions |
|---|---|---|
| `simd/` | intrinsics wrapper, SIMDe mapping | `v128` helpers |
| `mem/` | arena allocator, buffer pool | `Arena`, `FramePool` |
| `frame/` | Y8 image views, downsample, crop, RGBA→Y, bicubic upsample | `ImageView`, `downsample2x`, `cropRotated` |
| `preprocess/` | stats, contrast stretch, CLAHE, gamma, Sauvola, glare mask, temporal denoise, Wiener deblur | `FrameStats computeStats(...)`, `sauvola(...)` |
| `localize/` | structure tensor 1D finder, QR finder patterns, DM L-finder, ROI merge | `std::span<Candidate> localize(...)` |
| `ml/` | int8 kernels, network graph, weights | `Heatmap runLocalizer(...)` |
| `decode1d/` | scanline profile extraction, sub-pixel edges, width beam search per symbology | `Decode1DResult decode1D(profile, sym)` |
| `decode2d/` | grid fitting, soft module sampling, erasure marking, zxing bridge | `SoftBitMatrix sample(...)`, `decode2D(...)` |
| `track/` | tracks (Kalman on quad corners), fusion buffers | `Tracker`, `Track` |
| `sched/` | deadlines, cascade state machine, tier config | `Scheduler`, `Cascade` |
| `api/` | C ABI for WASM (`extern "C"`) | `se_create`, `se_process_frame`, `se_decode_image` |

## Worker protocol (summary; full spec in [08](08-public-api.md))
- `init {variant, wasmUrl, config}` → `ready {version, variant, tier}`
- `frame {id, VideoFrame | ImageBitmap | ArrayBuffer(Y8), w, h, ts}` (transferable) → `result {id, results[], telemetry}`
- `config {partial}`, `roi {rect}`, `pause`, `resume`, `decodeImage {bitmap}`, `destroy`

## Repo layout
```
squint/
  core/                C++ engine (see table)   core/tests/  unit tests + data
  third_party/zxing-cpp/   third_party/PATCHES.md   third_party/simde/
  wasm/                CMakePresets.json, bindings.cpp, build.sh, variant probes
  js/                  src/{scanner.ts, camera.ts, frame-source.ts, worker.ts, protocol.ts, tier.ts, overlay.ts}
  ml/                  synth/ (data generator), train.py, qat.py, export.py, reference_infer.py
  bench/               datasets/ (gitignored, fetched by script), cli/ (native), web/ (browser harness), report/
  demo/                Vite app (with COOP/COEP headers)
  docs/  AGENTS.md  README.md
```

## Key design rules
- **Detect small, decode big.** Localization always runs on a downsample. Decoding always reads from the full-resolution frame.
- **Never binarize globally.** Decisions are local and made as late as possible. Keep the grayscale and soft values.
- **Budgets are hard.** Every stage checks `Scheduler::timeLeft()`. Work that is cut off continues next frame on the same track.
- **Tracks carry state:** the last good cascade level, the fused codeword confidences, and the PSF estimate.
