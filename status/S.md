# S: iOS/WebKit frame path, instrumentation, power (2026-12-07)

## Verified causes (iPhone 17 Pro Max slow)
- WebKit: MSTP only in workers (probe: main `undefined`, worker `function`); camera track transferable → worker MSTP gives NV12. Old code fell back to createImageBitmap(full-res) + canvas getImageData. Confirmed by owner clips: frameSource=rvfc.
- Tier misdetect: WebKit caps hardwareConcurrency to 4 on <8-core devices → `cores<=4 → low` → 720p, cascade lvl 4. Fixed: core rule only if bench >= 20 ms. Cache key → wse.tier.v3.
- simd-st not mt on iOS: dev servers send COEP credentialless; WebKit supports only require-corp → not isolated. Fix opt-in: `SE_WEBKIT_COEP=1` (bench/web/vite-shared.ts). NOT default: Playwright WebKit getUserMedia hung on isolated page (later hung on any page too = local mock cam broke mid-session, so unclear). Needs iPhone check.

## Done
- Paths (js/src/frame-path.ts, frame-source.ts, worker-runtime.ts, scanner.ts): worker-mstp > mstp > videoframe > bitmap; webgl only forced. Fallback chain (DataCloneError, trackState fail, 2.5 s no-frame, VideoFrame ctor error). Track clone transferred; timeOrigin → main clock. Quads mapped proc→source + VideoFrame rotation/flip.
- bitmap path: createImageBitmap resize to processing size.
- BGRA: copyTo({format:'RGBA'}) → WASM se_ingest_rgba; JS fallback. No wasm/ change.
- Pacing: newest frame pending (MSTP) / re-acquire on answer (rVFC); no timers except rate-cap hold.
- WebGL luma (gl-luma.ts) moved to bench/web/src, injected via runWorker deps.glLuma (demo+bench). Slower everywhere locally; kept out of lib for size.
- Telemetry: framePath, acquireMs{main,worker}, engineMs, latencyMs, ttfrMs, processSize, duty, rateFps, throttledFrames, paused; droppedFrames incl worker drops. Demo HUD over video + `?path=` override.
- Power: ProcessScheduler (scheduler.ts) cap 20 fps mobile / 30 desktop, idle 8 fps after 1 s w/o candidate/track/read, wake on candidate; holdMs protocol; visibility/pagehide pause + camera stop after 2 s, restore on visible; autoStopMs (off). `power` event. resolution default 720 (camera + processing), 1080 opt-in; oversized YUV → JS resizeY.
- Bench: run-replay --browser webkit|chromium|firefox --path --scale --tier --res --power; run-live-paths.mjs (mock camera). Results in bench/web/results/S/.
- Gates: npm test 94 pass, typecheck ok, size 29.6 KB gz (< 30; added esbuild per-chunk minify in js/vite.config.ts). dist/engine untouched.

## Numbers (Mac i7, Playwright; relative only)
Hard clips upscaled 1920x1080 (scale 3), medians:
- WebKit before (bitmap full-res): fps 13.7, worker ingest 18 ms (+main bitmap unmeasured, ~9), TTFR 290 ms.
- WebKit worker-mstp: fps 30, acq main 0 / worker 3 ms, engine 12, TTFR 96. videoframe: 30 fps, 0/3 ms, TTFR 153. bitmap resized: 21 fps, 9/17 ms. webgl: 16 fps, 8/29 ms.
- Chromium before (mstp): fps 27.5, ingest 8.6, TTFR 49. After mstp: 30.5 fps, 0/7 ms, TTFR 61 (noise). videoframe 30 fps 0/8. bitmap 27 fps 4.5/14. webgl 27 fps 4/18.
Live mock camera (NV12 1080p, uncapped): WebKit worker-mstp 30 fps acq 0/1–2 ms vs bitmap 18 fps 9.7/15 ms, latency 12 vs 58 ms. Chromium mstp 0/0.4 ms vs bitmap 5.6/33 ms.
720p default power (scale 2): WebKit 27.5 fps, acq 0/2 ms, engine 12, TTFR 239 (simd-st; 1080 run was simd-mt, confounded); Chromium 25.9 fps, TTFR 53.
Engine ms ~same at 720 vs 1080 locally (11 vs 12).

## Open / not verified
- No device run of new code beyond coordinator's 3 clips (worker-mstp, high, 1080p ~30 fps). Power features untested on device.
- Firefox not measured (not installed).
- WebKit live default-power check failed: Playwright WebKit getUserMedia started hanging for all pages late in session (env issue, not code); clip replays fine.
- VideoFrame.rotation mapping untested on iOS portrait.

## Requests
- Optional: `se_ingest_bgra` (core/api) to drop the JS BGRA fallback. Low priority (cameras give NV12).
