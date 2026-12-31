# Agent B: web/JS status (2026-11-27)

Owned: `js/`, `demo/`, `bench/web/`, `status/B.md`. Node 20.17, so the stack is **Vite 6.4 / Vitest 3.2 /
TS 5.7** (Vite 7+ needs Node ≥ 20.19). Nothing was committed. No servers are left running.

## Done
| Task | Where | Notes |
|---|---|---|
| P1.1 caps | `js/src/caps.ts` | SIMD probe (`WebAssembly.validate`, i8x16.popcnt module), threads = `crossOriginIsolated` + SAB, MSTP, BarcodeDetector (+ format check). `chooseVariant` follows ADR-3, and a forced variant degrades safely. |
| P1.2 camera | `js/src/camera.ts` | Constraints per tier. Rear-lens ranking avoids ultra/wide/0.5/tele/front and prefers `camera2 0` and iOS "Back Camera". It switches to a continuous-focus lens and caches the deviceId in localStorage. Per-capability `applyConstraints` for focus/exposure/WB/POI/zoom 1.5–2x, plus torch, exposureCompensation and zoom. The chosen device is logged. getUserMedia errors map to the docs/08 codes. |
| P4.8 low light | `camera.ts` `LowLightController`, `FocusKicker` | 2 Hz loop in Scanner. +⅓ EV while luma < 50. Torch hint/auto after 1 s below 40 (or immediately with no exposure control). 3 s hysteresis. Saturation (torch glare) keeps the torch on. Auto-off only after 3 s very bright and unsaturated. A user-set torch is never auto-disabled. EV steps back down when bright. Focus kick: single-shot + POI after 600 ms of an undecoded low-sharpness candidate, then back to continuous. |
| P1.3 frame source | `js/src/frame-source.ts` | MSTP (main thread, VideoFrame transferred) + rVFC/createImageBitmap fallback (+ rAF poll). 1 in flight, drop counter, 2 s lost-message guard. Every frame is either transferred or closed (tested with a leak counter). |
| P1.4 worker + protocol | `js/src/protocol.ts`, `worker-runtime.ts`, `worker.ts` | Full docs/08 protocol + `destroyed` ack. Ingest paths: I420/NV12/I420A `copyTo` **straight into the engine frame buffer at `se_frame_stride`** (`y-plane`, or `y-plane-scratch` if capacity is short). RGBX/BGRX go through `copyTo` → `se_rgba_buffer` + `se_ingest_rgba` (`rgba-engine`) or a JS converter. ImageBitmap/opaque frames use OffscreenCanvas. Telemetry is throttled to 2 Hz. 5 s backend watchdog. Errors are fatal → main restarts the worker **once**, then gives up with `worker-crashed`. |
| Backends | `js/src/backend.ts`, `backends/` | `EngineBackend` interface. `SeWasmBackend` (api.h offsets, sizes/ABI checked at startup, simd-mt → simd-st fallback). `ZxingWasmBackend` (zxing-wasm module **injected**, so it is not a js/ dependency). `NativeBackend` (BarcodeDetector). Demo/bench workers register all three. The library worker registers se + native. |
| P1.5 API | `js/src/scanner.ts`, `index.ts`, `types.ts` | `createScanner`/`Scanner`/`detectCapabilities` per docs/08, v1 symbologies `qr` \| `code128` only (validated), single code, duplicate cooldown on the main side. Additions: `backend`, `workerUrl`, `createWorker`, `debug{telemetryEveryFrame,echoFrames,skipDecode}`, `attach(target,{deviceId,stream,frameSource})`, events `torch` and `echo`, `scanner.info/camera/video`, error code `invalid-config`. |
| P1.7 tier | `js/src/tier.ts` | `classifyTier` per the docs/03 table. Uses `se_bench_tier` when exported, else a JS placeholder (downsample + integral-image box filter on 1280x720, median of ≤ 20 iterations within 180 ms, ×0.35 scale). It is swappable via `TierBenchImpl`. Cached in localStorage keyed by UA (main thread). |
| Build | `js/vite.config.ts` | ESM lib, 7 entries + `.d.ts` (`tsc`). gz sizes: index 10.5 KB, worker side ≈ 9 KB (budget 30 KB). **0 runtime deps.** |
| P1.6 demo | `demo/` | Result list, quad overlay (object-fit aware), telemetry panel, torch button (pulses on hint), torch mode, backend switch (ours / zxing-wasm / BarcodeDetector), **record mode** → `.seclip` download with tags, expected text, notes, device and camera metadata, max duration and a "record only" option. COOP/COEP (copied from the repro), `host: true`, HTTPS (basic-ssl), `/engine/` served from `dist/engine` and copied into the build. |
| P2.4 replay | `bench/web/replay.html`, `src/replay.ts`, `src/fake-camera.ts`, `scripts/run-replay.mjs` | Fake camera via `canvas.captureStream(0)` + `requestFrame` at the recorded timestamps. `.seclip` + `.y4m`. JSON: read, frames/time-to-first-read, wrong reads, per-frame ms, stage median/p95, drops. Playwright (system Chrome, headless) over a folder of clips × backends × variant. |
| Clip format | `bench/web/CLIP_FORMAT.md`, `js/src/clip.ts` | `SECLIP01` + uint32 header length + JSON header + Y8 frames. |
| Synthetic clips | `bench/web/scripts/gen-synthetic-clips.mjs` | zxing-wasm writer (module matrix only) + our renderer: 640x360, 45 frames @ 30 fps. qr-clean-drift (+ .y4m), qr-motion-blur-settle (26 px → 0 blur), qr-dark-noise (gain 0.22, σ 4), qr-small-glare (3.2 px modules), code128-clean-drift, code128-tilt-blur-settle. |

## Verification
- `cd js && npm test`: **9 files, 62 tests pass**. caps (6), tier (4), protocol/worker runtime (11), camera + low-light + focus kick (16), frame source/leaks (4), scanner/luma/overlay (9), clip (3), zxing backend (3), SE binding (6). The SE tests are 4 against a fake module laid out per api.h, plus **2 against the real `dist/engine/engine-simd-st`**: an odd 630 px width (strided buffer) QR decode, and Y8 Code128 + RGBA→`se_ingest_rgba` QR through the full worker runtime.
- `tsc --noEmit` is clean for js, demo and bench (strict + `noUncheckedIndexedAccess`). `npm run build` passes for js, demo and bench/web.
- **Headless Playwright replay** (`node scripts/run-replay.mjs --backend se,zxing --require-read`), desktop Chrome 157, macOS, 4 cores, `crossOriginIsolated: true`, MSTP:

| clip | ours (simd-mt) f2fr / TTFR / median ms | zxing-wasm f2fr / TTFR / median ms |
|---|---|---|
| code128-clean-drift | 1 / 26 ms / 1.0 | 1 / 32 ms / 3.9 |
| code128-tilt-blur-settle | 26 / 842 ms / 1.5 | 26 / 849 ms / 5.7 |
| qr-clean-drift (.seclip / .y4m) | 1 / 37 ms / 2.0 · 1 / 32 ms / 2.0 | 1 / 40 ms / 2.4 · 1 / 40 ms / 2.3 |
| qr-dark-noise | 1 / 32 ms / 2.3 | 1 / 39 ms / 2.6 |
| qr-motion-blur-settle | 19 / 617 ms / 1.5 | 19 / 613 ms / 2.5 |
| qr-small-glare | 1 / 35 ms / 1.6 | 1 / 37 ms / 2.4 |

  All 14 runs read, with 0 wrong reads. Ours processed 45/45 frames with 0 drops on every clip. `se` also verified with `--variant simd-st` (median 1.1 ms) and `--variant scalar-st` (2.4 ms) on qr-motion-blur-settle. Both backends hit the same first-read frame because ours is still the vanilla zxing path (P0.5). The synthetic clips verify the plumbing; they are not a benchmark. Results: `bench/web/results/replay-se-zxing.json`.
- **Demo smoke** (dev server started briefly, then stopped; Chrome fake camera): COOP/COEP headers present, isolated. Ours: `simd-mt`, Y-plane path, 3.9 ms/frame, 0 drops. zxing-wasm works. Backend switching works. Record → `.seclip` download works (25 frames 1280x720).

## Run the demo on a phone
```sh
cd demo && npm install && npm run dev        # HTTPS on :8890, host: true
```
1. Put the phone on the same Wi-Fi and open `https://<mac-LAN-IP>:8890/`. Accept the self-signed certificate warning (Android: "Advanced → Proceed"; iOS: "Show details → visit").
2. Tap **Start camera**. The status line shows backend · variant · tier · chosen lens. The caps line shows whether the page is cross-origin isolated (needed for `simd-mt`).
3. Remote debugging: Android `chrome://inspect`, iOS Safari Web Inspector.
4. Record: enter tags, the expected text and notes, then tap **● Record** (it auto-stops at "max s"). The `.seclip` downloads. Copy it into a folder and run `node bench/web/scripts/run-replay.mjs --clips <folder> --backend se,zxing`.
5. `npm run build && npm run preview` serves the production build with `dist/engine` copied in (HTTPS too).

## Known gaps / not done
- **On-device acceptance** (P1.2 "works on reference Android/iOS", P1 gate ≥ 15 fps on tier-low) is not measured. Agents have no devices.
- The **tier bench** is a JS placeholder with a guessed ×0.35 scale. The engine has no `se_bench_tier` yet. On 4-core machines the tier is always `low` (docs/03 rule "≤ 4 cores → low").
- The **focus kick is inert with our engine**: `se_telemetry` has no candidate center, and its `sharpness` is unnormalized (about 1000 on the fake camera), while the kicker threshold assumes 0..1 (the JS stats used for comparators are 0..1).
- The **native comparator** does not work in headless desktop Chrome on macOS (`detect()` never settles; the watchdog catches it on clips longer than 5 s). Use it on Android.
- In rVFC mode, `video.play()` is awaited with a 3 s cap. With Safari/iOS (ImageBitmap path, memory) it is untested.
- Demo recordings contain processed frames only (backpressure). Use "record only" for the full camera rate. Clip size is about 28 MB/s at 720p30.
- `MediaStreamTrackProcessor` runs on the main thread; transferring the track to the worker (where supported) is not done.
- docs/08 is not edited (not my dir). The coordinator should add the API additions listed in the P1.5 row.

## Requests
**To agent A (engine/ABI):**
1. **Sharpness units:** please normalize `se_telemetry.sharpness` to 0..1 (or document the units). The focus kick and UI assume 0..1.
2. **Focus-kick input:** add `int32 candidates; float candidate_x, candidate_y` (best undecoded candidate, frame px, −1 = none) in the telemetry reserved words when the localizer lands. The binding has a slot ready (`BackendTelemetry.candidates/candidateCenter`).
3. **`se_bench_tier()`** (double ms of the docs/03 workload). `tier.ts` uses it automatically if exported.
4. **Frame capacity:** I set `max_width = max_height = 1920` so that portrait 1080x1920 frames fit, and I assume the frame buffer holds `max_width*max_height` bytes, so the whole I420 frame (Y at stride + chroma) can be `copyTo`'d in place. Please confirm, or export `se_frame_capacity(eng)`.
5. **QR min length / dedupe:** `se_config` has `min_len_code128` only. QR `minLength` and `duplicateCooldownMs` are applied on the JS side for now; add them if the engine needs them (e.g. for fusion).
6. `try_harder` is 0 in live mode (as you documented: slow). Tell me if a tier should turn it on.

**To the coordinator:** reflect the TS API additions (P1.5 row) in docs/08, and tick P1.1, P1.3–P1.7 (desktop) and P2.4/P2.5 (harness). P1.2/P4.8 are done in code, but their device acceptance is pending.
