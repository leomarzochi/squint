# 03: Camera & frames

[← Index](../README.md)

## getUserMedia constraints
```ts
{
  audio: false,
  video: {
    facingMode: { ideal: 'environment' },
    width:  { ideal: tier === 'high' ? 1920 : 1280 },
    height: { ideal: tier === 'high' ? 1080 : 720 },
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
### Path 1: MediaStreamTrackProcessor (Chrome/Samsung)
```ts
const proc = new MediaStreamTrackProcessor({ track });
const reader = proc.readable.getReader();
// loop: read VideoFrame; if inFlight → frame.close(); else transfer to worker
```
In the worker:
```ts
const layout = await frame.copyTo(yBuf, { rect: {x:0,y:0,width:w,height:h}, layout: [{offset:0, stride:w}] });
// only valid when frame.format is 'I420' | 'NV12' | 'I420A'. Copy plane 0 only.
```
If the format is `RGBX/BGRX`, fall back to the RGBA→Y kernel. Transferring the `ReadableStream` to the worker (where supported) avoids a main-thread hop.

### Path 2: rVFC + ImageBitmap (Safari/Firefox)
```ts
video.requestVideoFrameCallback(async (now, meta) => {
  if (inFlight) return reschedule();
  const bmp = await createImageBitmap(video);            // full res; for detection-only frames use resizeWidth
  worker.postMessage({ type:'frame', bmp, ... }, [bmp]);
});
```
The worker draws to an `OffscreenCanvas` (`willReadFrequently: true`), runs `getImageData`, and converts RGBA→Y in WASM: `Y = (77R + 150G + 29B) >> 8`, SIMD.

### Path 3: WebGL2 luma (optional, P6)
Draw the video texture to an R8 FBO with a luma shader, then `readPixels`. Use it only if the micro-benchmark shows `getImageData` above 8 ms.

## Frame pool and backpressure
- At most **1 frame in flight**. Drop the rest, and count the drops in telemetry.
- The worker keeps a 4-slot `FramePool` (aligned Y8 buffers in the WASM heap). The JS copies straight into `HEAPU8` at the slot's offset, so no intermediate buffer is used.
- History for temporal denoise and fusion: the last 4 frames are kept as references into the pool.

## Device tiering (`js/src/tier.ts`)
At init, the worker calls the engine's `se_bench_tier()`. It times 20 x (2x downsample of a synthetic 1280x720 frame + Sauvola w15 on a 320x180 tile) + 1 CNN pass, and returns the median of the runs that fit in about 150–200 ms. The thresholds below are in those units: desktop i7 WASM simd-st measures 12.6 ms, and a Cortex-A53 is estimated at 50–75 ms. They need an owner device pass before they are final. Comparator backends without the engine use a JS placeholder, scaled by 1.56 to the same units.

| Tier | Condition (bench ms / cores) | Resolution | ML | Max cascade | Budget/frame |
|---|---|---|---|---|---|
| low | > 45 ms or ≤ 4 cores | 1280x720 | on (it is cheap) | level 4 | 30 ms |
| mid | 20–45 ms | 1280x720 | on | level 6 | 33 ms |
| high | < 20 ms | 1920x1080 | on | full | 33 ms |

`tier` can be forced via config. The result is cached in `localStorage` together with the UA.
