# 03: Camera & frames

[← Index](../README.md)

## getUserMedia constraints
```ts
{
  audio: false,
  video: {
    facingMode: { ideal: 'environment' },
    width:  { ideal: resolution === 1080 ? 1920 : 1280 },   // ScannerConfig.resolution, default 720
    height: { ideal: resolution === 1080 ? 1080 : 720 },
    frameRate: { ideal: 30, min: 15 },
    // applied after start via track.applyConstraints({advanced:[...]}) when getCapabilities() lists them:
    // focusMode: 'continuous', exposureMode: 'continuous', whiteBalanceMode: 'continuous',
    // pointsOfInterest: [{x:0.5, y:0.5}], zoom: 1.5..2.0 (clamped to caps)
  }
}
```
- **Camera selection:** on Android, multi-camera phones may give the ultra-wide lens by default, and that lens cannot focus close. Enumerate the devices and prefer a label without "wide"/"ultra"/"0.5". If `getCapabilities().focusMode` contains `continuous`, prefer that device. Cache the choice in `localStorage`.
- **Zoom:** 1.5–2x improves the pixel/module ratio for small codes. Apply it only if the user has not set a zoom.
- **Focus kick:** when the tracker sees a candidate but there is no decode for more than 600 ms and the sharpness is low, briefly set `focusMode: 'single-shot'` with the POI at the candidate center, then go back to continuous.

## Low-light control loop (runs on the main thread, about 2 Hz)
Inputs come from worker telemetry: `meanLuma`, `noiseSigma`, `saturatedRatio`.
1. If `meanLuma < 50` and `exposureCompensation` is supported: step it up by +0.33 EV, up to the maximum.
2. If it is still `< 40` after 1 s, or exposure is not controllable: show the torch button with a pulse. With `torch: 'auto'`, enable `torch: true`.
3. If `saturatedRatio > 8%` while the torch is on (torch glare on glossy labels): leave the torch on. Glare handling takes over (see 04 §5). Do not toggle the torch rapidly: there is a 3 s hysteresis.
4. Never request a frame rate below 15 fps. A longer exposure means more motion blur, so prefer more gain plus temporal denoise.

## Frame ingest
Frames reach the worker on one of five paths (`FramePath` in `js/src/types.ts`). `selectFramePaths()` in `js/src/frame-path.ts` picks them best first from feature detection on the main thread plus the worker's own capabilities (`ready.workerCaps`). If a path fails it falls back to the next one. `attach(target, { frameSource })` forces a path, and the demo accepts `?path=…` for A/B tests on a phone.

| Path | Where it runs | Used by default on |
|---|---|---|
| `worker-mstp` | A clone of the camera track is transferred to the worker and read there with `MediaStreamTrackProcessor`. | Safari 18+ and every iOS browser (WebKit exposes MSTP only in workers) |
| `mstp` | MSTP on the main thread; each `VideoFrame` is transferred. | Chrome (its tracks are not transferable) |
| `videoframe` | `new VideoFrame(video)` per rVFC callback, transferred. | Firefox 130+, and WebKit when the track transfer fails |
| `webgl` | `createImageBitmap(video)` transferred; the worker draws it into a luma render target with WebGL2 and reads back 1 byte per pixel. | Only when forced, and only in workers that inject the readback (measured slower, see below) |
| `bitmap` | `createImageBitmap(video, { resizeWidth, resizeHeight })` at the processing size; 2D canvas `getImageData` + RGBA→Y. | Last fallback |

### VideoFrame paths (worker-mstp, mstp, videoframe)
In the worker, a frame whose format is `I420`, `I420A` or `NV12` is copied with `VideoFrame.copyTo`, and only the Y plane lands in the engine buffer, at the engine's row stride. `RGBA/RGBX` frames are copied into the engine's RGBA buffer and converted by the WASM SIMD kernel (`se_ingest_rgba`, `Y = (77R + 150G + 29B) >> 8`). `BGRA/BGRX` frames use `copyTo(..., { format: 'RGBA' })` where the browser supports it, and a JS conversion otherwise. A YUV frame with more than 1.2 times the pixels of the processing resolution (a camera that ignored the constraints) is copied as a Y plane and resized in JS (bilinear), which is far cheaper than a GPU readback. If `copyTo` throws (some GPU-backed frames), the worker switches to the injected WebGL readback or the canvas from then on.

When the track is transferred, the main thread does no per-frame work at all. The worker keeps the newest frame read while the engine is busy, closes the older one (counted in `droppedFrames`), and starts it the moment the previous frame finishes. The main thread sends `performance.timeOrigin` with the track, so result timestamps are on the main-thread clock. A track that delivers no frame within 2.5 s is treated as unsupported, and the next path is tried.

A `VideoFrame` may carry a display `rotation` and `flip`. The worker maps result quads and the candidate center from processing pixels to the display orientation of the video, so overlays line up on every path.

### Processing resolution
`ScannerConfig.resolution` sets both the camera request and the processing size: 720 (default, 1280x720 on every tier) or 1080 (1920x1080). The engine API has no per-frame full-resolution ROI crop, so small codes do not get extra pixels from a 1080p camera unless `resolution: 1080` is set. On the VideoFrame paths the camera's Y plane is processed as delivered, or resized when it is clearly larger. The bitmap and WebGL paths resize to the same box (`processingSize()`), so they never read back full-resolution RGBA. Telemetry reports `processSize` when it differs from the frame size.

The WebGL readback (`bench/web/src/gl-luma.ts`) is not part of the library bundle. The demo and bench workers inject it with `runWorker(scope, backends, { glLuma: () => GlLuma.create() })`.

### Measurements (Playwright, macOS Intel i7, 2026-12-07)
Hard clips upscaled to 1920x1080 by the fake camera, tier high, engine simd-st, medians per frame. WebKit on a Mac is not iOS, so read these as relative gains.

| Browser, path | Acquire main | Acquire worker | Effective fps | Median TTFR |
|---|---|---|---|---|
| WebKit, bitmap at full resolution (before) | not measured | 18 ms | 13.7 | 290 ms |
| WebKit, worker-mstp | 0 ms | 3 ms | 30 | 96 ms |
| WebKit, videoframe | 0 ms | 3 ms | 30 | 153 ms |
| WebKit, bitmap (resized) | 9 ms | 17 ms | 21 | 307 ms |
| WebKit, webgl | 8 ms | 29 ms | 16 | 272 ms |
| Chromium, mstp | 0 ms | 7 ms | 30 | 61 ms |
| Chromium, videoframe | 0 ms | 8 ms | 30 | 111 ms |
| Chromium, webgl | 4 ms | 18 ms | 27 | 195 ms |
| Chromium, bitmap (resized) | 4.5 ms | 14 ms | 27 | 138 ms |

The fake camera's frames are RGBA, so the VideoFrame paths take the RGBA route there. Real cameras deliver NV12, which needs only a Y-plane copy. The WebGL readback lost to the resized bitmap in both browsers, so it is not in the automatic order.

## Power (battery and heat)
The worker used to process every camera frame flat out, and the owner's iPhone got hot. Four controls now run by default (`ScannerConfig.power`):

- **Processing cap.** At most `maxFps` frames per second are processed: 20 by default on phones and tablets (including iPadOS), 30 on desktops, and 0 means uncapped. The camera keeps delivering 30 fps for the preview. Frames skipped by the cap are counted in `throttledFrames`, not in `droppedFrames`.
- **Idle duty cycle.** `ProcessScheduler` (`js/src/scheduler.ts`) lives in the worker. It is `active` while the engine has reported a candidate, a live track or a read within the last `idleAfterMs` (1000 ms). Otherwise it is `idle` and processes `idleFps` (8) frames per second. The first frame that shows a candidate switches it back to the full rate at once, and it starts active after attach and resume. Spacing is measured start to start, so a slow engine never adds extra waits.
- **Page hidden.** On `visibilitychange` to hidden or `pagehide`, processing pauses at once. After `hiddenGraceMs` (2000 ms) the frame path and the camera are stopped. They restart when the page becomes visible again. A stream passed with `attach({ stream })` is paused but never stopped.
- **Auto-stop (off by default).** With `autoStopMs > 0`, the camera stops after that long without a pointer, key or touch event. The next interaction or `resume()` reopens it.

How the cap reaches each path: after each frame the worker answers with `holdMs`, the time until the scheduler allows the next frame. The main-thread `FrameSource` holds the newest frame (MSTP) or re-acquires the video's current frame (rVFC) when the hold expires. On the `worker-mstp` path the worker applies the hold itself.

The scanner emits a `power` event (`{ state: 'running' | 'paused' | 'suspended', reason }`). Telemetry carries `duty`, `rateFps` (the target), `fps` (measured), `throttledFrames` and `paused`.

### Camera lost
The camera controller watches the video track. `ended` (camera unplugged) and a permission change to `denied` are fatal: the camera is stopped, the scanner emits a recoverable `error` (`camera-lost` or `camera-denied`) and suspends with `power.reason = 'camera-lost'`. `resume()` reopens the camera. A `mute` longer than 3 s emits a non-fatal `camera-lost` error and is cancelled by `unmute`. See `docs/08-public-api.md` for the error codes.

## Frame pool and backpressure
- At most **1 frame in flight**. Drop the rest, and count the drops in telemetry.
- Pacing: the newest frame that arrived while the worker was busy is sent as soon as the worker answers, with no timer in between. On the MSTP paths it is held as a single pending frame (older ones are closed at once). On the rVFC paths the video's current frame is acquired again when a callback was skipped.
- The worker keeps a 4-slot `FramePool` (aligned Y8 buffers in the WASM heap). The JS copies straight into `HEAPU8` at the slot's offset, so no intermediate buffer is used.
- History for temporal denoise and fusion: the last 4 frames are kept as references into the pool.

## Device tiering (`js/src/tier.ts`)
At init, the worker calls the engine's `se_bench_tier()`. It times 20 x (2x downsample of a synthetic 1280x720 frame + Sauvola w15 on a 320x180 tile) + 1 CNN pass, and returns the median of the runs that fit in about 150–200 ms. The thresholds below are in those units: desktop i7 WASM simd-st measures 12.6 ms, and a Cortex-A53 is estimated at 50–75 ms. They need an owner device pass before they are final. Comparator backends without the engine use a JS placeholder, scaled by 1.56 to the same units.

The core-count rule applies only when the bench is not fast (bench ≥ 20 ms). WebKit reports `navigator.hardwareConcurrency = 4` on every device with fewer than 8 cores (an anti-fingerprinting cap), so a 6-core iPhone 17 Pro Max reported 4 cores and was classified `low` (720p camera, cascade capped at level 4). The tier cache key is `wse.tier.v3`, so tiers cached under the old rule are measured again.

| Tier | Condition (bench ms / cores) | Resolution | ML | Max cascade | Budget/frame |
|---|---|---|---|---|---|
| low | > 45 ms, or ≤ 4 cores with a bench of 20 ms or more | 1280x720 | on (it is cheap) | level 4 | 100 ms |
| mid | 20–45 ms | 1280x720 | on | level 6 | 60 ms |
| high | < 20 ms | 1920x1080 | on | full | 33 ms |

`tier` can be forced via config. The result is cached in `localStorage` together with the UA.
