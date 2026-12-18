# 08: Public API

[← Index](../README.md)

## TypeScript (`js/src/index.ts`)
```ts
export type Symbology =
  | 'qr' | 'microqr' | 'rmqr' | 'datamatrix' | 'aztec' | 'pdf417'
  | 'ean13' | 'ean8' | 'upca' | 'upce' | 'code128' | 'code39' | 'code93'
  | 'itf' | 'codabar' | 'gs1databar';

export interface ScannerConfig {
  symbologies: Symbology[];
  wasmBaseUrl?: string;                 // where engine-*.wasm and worker live
  variant?: 'auto' | 'simd-mt' | 'simd-st' | 'scalar-st';
  tier?: 'auto' | 'low' | 'mid' | 'high';
  torch?: 'off' | 'manual' | 'auto';
  duplicateCooldownMs?: number;         // default 1500, 0 = continuous
  regionOfInterest?: Rect;              // normalized 0..1
  minLength?: Partial<Record<Symbology, number>>;
  debugOverlay?: boolean;
}

export interface ScanResult {
  symbology: Symbology;
  text: string;
  bytes: Uint8Array;
  quad: [Point, Point, Point, Point];   // in video pixel coords
  confidence: number;                   // 0..1
  frameId: number;
  timestamp: number;
  trackId: number;
}

export interface Telemetry {
  fps: number; droppedFrames: number; tier: string; variant: string;
  stageMs: Record<'ingest'|'stats'|'track'|'localize'|'decode'|'total', number>;
  meanLuma: number; noiseSigma: number; saturatedRatio: number; sharpness: number;
}

export interface Scanner {
  attach(target: HTMLVideoElement | HTMLElement, opts?: { deviceId?: string }): Promise<void>;
  on(ev: 'result', cb: (r: ScanResult) => void): () => void;
  on(ev: 'telemetry', cb: (t: Telemetry) => void): () => void;
  on(ev: 'error', cb: (e: ScanError) => void): () => void;
  pause(): void;
  resume(): void;
  setConfig(partial: Partial<ScannerConfig>): void;
  setRegionOfInterest(rect: Rect | null): void;
  setTorch(on: boolean): Promise<boolean>;
  decodeImage(img: ImageBitmap | ImageData | Blob): Promise<ScanResult[]>; // still mode: max cascade, no deadline
  destroy(): Promise<void>;
}

export function createScanner(config: ScannerConfig): Promise<Scanner>;
export function detectCapabilities(): Promise<{ simd: boolean; threads: boolean; mstp: boolean; barcodeDetector: boolean }>;
```

### As built (agent B, 2026-11-27): accepted additions
The authoritative types are `js/src/types.ts` and `js/src/scanner.ts`. Differences from the sketch above:
- `symbologies` is `V1Symbology[]` (`'qr' | 'code128'`). Other values throw `invalid-config` (docs/00).
- **`ScannerConfig` additions:**
  - `backend?: 'se' | 'zxing' | 'native'`: the decoder in the worker. Default `'se'` (our engine). `zxing` (zxing-wasm, injected by the host build) and `native` (`BarcodeDetector`) are comparators.
  - `workerUrl?: string | URL`: the worker script. Default `./worker.js` next to the module.
  - `createWorker?: () => Worker`: a custom worker factory (wins over `workerUrl`). demo/ and bench/web use it to register the comparator backends.
  - `debug?: { telemetryEveryFrame?, echoFrames?, skipDecode? }`: harness options, not a stable API. They post telemetry every frame, echo each processed Y plane (record mode), and skip decoding (record-only).
- **`attach(target, opts?: { deviceId?, stream?, frameSource? })`:** `stream` uses a caller-provided `MediaStream` instead of opening the camera (the fake camera in the replay harness). `frameSource` forces the MSTP or rVFC/ImageBitmap path.
- **Events:** `on(ev, cb)` is typed by `ScannerEvents`: `result`, `telemetry`, `error`, plus
  - `torch` → `{ on, supported, suggested }` (the low-light loop suggests or auto-enables the torch), and
  - `echo` → `{ y, width, height, timestamp, frameId }` (only with `debug.echoFrames`).
- **Read-only extras:** `scanner.info` (`variant`, `variantReason`, `tier`, `benchMs`, `version`, `backend`, `caps`, `frameSource`), `scanner.camera` (`CameraController`), and `scanner.video`.
- **`Telemetry` additions:** `backend`, `frameId`, `frameWidth`, `frameHeight`, `ingestPath` (`y-plane` | `y-plane-scratch` | `rgba` | `canvas` | `y8`), and `candidates` / `candidateCenter` (engine-provided, which drive the focus kick).
- **Other exports:** `validateConfig`, `resolveEngineConfig`, `chooseVariant`, `CameraController`, `LowLightController`, `FocusKicker`, `FrameSource`, `drawQuads`, `videoToElementTransform`, `classifyTier`, `TIER_PROFILES`.
- The duplicate cooldown and the QR `minLength` currently run on the main thread. Once the engine does confirmation and dedupe (docs/04 §8), JS keeps them only as a fallback for the comparator backends.

### Low-light loop and packaging (agent L, wave 3, 2026-11-28)
- **`torch: 'off' | 'manual' | 'auto'`** (default `'manual'`). The loop runs at about 2 Hz on the main thread. It raises `exposureCompensation` in 1/3 EV steps while the mean luma is below 50. It never raises EV while the camera delivers fewer than 16 fps, and it steps EV back down when the camera falls below 15 fps, so exposure never costs the 15 fps floor. A frame whose full-resolution noise sigma is 7 or more is treated as gain-limited, so more EV would only add noise. The torch is suggested (`torch` event, `suggested: true`) after 1 s that is either very dark (luma < 40) or dark (luma < 50) with exposure exhausted (EV at its maximum, the frame-rate floor reached, or gain-limited noise). With `'auto'` it is switched on instead. The torch has a 3 s hysteresis, and torch glare (saturation) keeps it on. A torch the user switched on is never switched off automatically.
- **`LowLightController.update(t, now)`:** `t` is `{ meanLuma, saturatedRatio, noiseSigma?, cameraFps? }`. The two new fields are optional. Without them the loop is luma-only, as before. The scanner passes the engine's `noiseSigma`, and `cameraFps` = processed fps + dropped frames per second.
- **npm package (`js/`, `@leomarzochi/squint@0.3.0`):** ESM only, with types under `dist/types`. `npm run build` copies the engine build (`dist/engine/engine-{simd-mt,simd-st,scalar-st}.{js,wasm}` at the repository root, or `SE_ENGINE_DIR`) next to `dist/index.js`, which is the default `wasmBaseUrl`. The exports are `.`, `./worker`, `./worker-runtime`, `./clip`, `./backends/{se-wasm,zxing,native}`, `./engine-*` (the engine files) and `./package.json`. `npm run size` checks the budgets: JS wrapper < 35 KB gzipped (currently 30.1 KB, after the iOS overlay fix; the ES chunks are now whitespace-minified with esbuild) and each `.wasm` ≤ 470 KB gzipped (422–439 KB, measured 2026-12-18). `prepack` runs the build and the size check. Integration notes (asset copying, COOP/COEP, CSP) are in `js/README.md`.

### Frame paths, timing telemetry and power (agent S, 2026-12-07)
- **`attach(target, { frameSource })`** now takes a `FramePath`: `'worker-mstp' | 'mstp' | 'videoframe' | 'webgl' | 'bitmap'`, plus `'auto'` (the default) and the old `'rvfc'` (the same as `'bitmap'`). A forced path is tried first, and the automatic order follows it as fallback (docs/03 "Frame ingest"). `scanner.info.frameSource` reports the active path.
- **`ScannerConfig.resolution?: 720 | 1080`** (default 720) sets the camera request and the processing size.
- **`ScannerConfig.power?: PowerOptions`**: `maxFps` (default 20 on phones and tablets, 30 elsewhere, 0 = uncapped), `idleFps` (8, 0 = no duty cycling), `idleAfterMs` (1000), `hiddenGraceMs` (2000), `autoStopMs` (0 = off). See docs/03 "Power". `setConfig({ power })` applies at once.
- **`resume()`** also reopens a camera that was stopped by the page being hidden or by the auto-stop.
- **New event `power`**: `PowerState` = `{ state: 'running' | 'paused' | 'suspended', reason: 'user' | 'hidden' | 'idle-timeout' | 'camera-lost' | null }`.
- **`Telemetry` additions:** `framePath`, `acquireMs: { main, worker }` and `engineMs` (means per frame since the previous telemetry event), `latencyMs` (frame arrival to answer on the main thread), `ttfrMs` (from the `attach()` call to the first result, `null` until then), `processSize`, `duty`, `rateFps`, `throttledFrames` and `paused`. `droppedFrames` now includes frames the worker dropped on the `worker-mstp` path. `ingestPath` can also be `rgba-engine`, `y-plane-resized` or `webgl`.
- **Other exports:** `selectFramePaths`, `processingSize` and `FRAME_PATH_ORDER`.
- **Worker protocol:** main→worker `track` (`{ track, timeOrigin }`, the track is transferred) and `trackStop`. Worker→main `trackState` (`{ ok, error? }`). `ready.workerCaps` = `{ mstp, videoFrame, webgl2 }`. `FrameMsg` gains `acquireMs` and `path`. `ProcessedMsg` gains `ts` (main-thread clock) and `holdMs` (the rate cap). `EngineConfig` gains `rate` and `resolution`. `WorkerTelemetry` gains `timing`, `processSize`, `duty`, `rateFps`, `workerDropped` and `workerThrottled`.
- **`runWorker(scope, backends, deps)`**: `deps.glLuma` injects the optional WebGL luma readback (`LumaReadback`). The library worker does not include it.
- **Tiering:** the core-count rule (≤ 4 cores → low) now applies only when the bench is 20 ms or slower, because WebKit reports 4 cores on every device with fewer than 8. The tier cache key moved to `wse.tier.v3`.
- **Cross-origin isolation on WebKit:** Safari supports only `Cross-Origin-Embedder-Policy: require-corp`. With `credentialless`, as the demo and bench dev servers send, a WebKit page is not isolated and the scanner runs `simd-st`. `SE_WEBKIT_COEP=1` makes those servers send `require-corp` to WebKit. This is opt-in because it has not been verified on an iPhone yet.

### Read feedback: beep and vibrate (agent U, 2026-12-07)
- **`ScannerConfig.beep?: boolean`** (default `false`) plays a short beep (about 80 ms, 2 kHz square wave with a quick attack and decay, generated with Web Audio, no audio files) each time a `result` event is emitted. **`vibrate?: boolean`** (default `false`) calls `navigator.vibrate(50)` at the same point where the browser supports it (not on iOS). The demo turns the beep on by default and remembers the choice in `localStorage`.
- Both can be changed at runtime with `setConfig({ beep, vibrate })`. There is no separate `setBeep`.
- The beep follows the emitted result, so it respects the engine confirmation and the duplicate cooldown: a code held in view beeps once per cooldown window, not once per frame. With `duplicateCooldownMs: 0` a beep is still limited to one per 250 ms.
- The beep runs on the main thread, next to the `result` event. The `AudioContext` is created lazily, only when `beep` is on.
- **User gesture:** iOS and other WebKit browsers only start audio after a user gesture. The scanner creates and resumes its `AudioContext` inside `attach()` and inside `setConfig({ beep: true })`, so call both from a click or tap handler (a Start button, or the checkbox). If `attach()` runs without a gesture, the first beep may stay silent until the context is resumed by a later `setConfig({ beep: true })` from a gesture.
- When `beep` and `vibrate` are both off, there is no AudioContext, no timer and no allocation per result.

## Error codes (`ScanError.code`)
`camera-denied`, `camera-not-found`, `camera-in-use`, `wasm-load-failed`, `unsupported-browser`, `worker-crashed` (the worker is restarted automatically once), `invalid-config` (added by B: an empty or non-v1 symbology list, or a non-normalized ROI), and `camera-lost`. The camera controller watches the video track: `ended` (camera unplugged) and a permission change to `denied` are fatal, so the scanner emits a recoverable `error` and suspends with reason `camera-lost` (`resume()` reopens the camera); a `mute` longer than 3 s emits a non-fatal `error` and is cancelled by `unmute`. `ScanError` also has a `recoverable` flag.

## Worker protocol (`js/src/protocol.ts`)
| Direction | Message | Payload |
|---|---|---|
| main→worker | `init` | `{variant, wasmUrl, config}` |
| worker→main | `ready` | `{version, variant, tier, benchMs, benchImpl, backend}` |
| main→worker | `frame` | `{id, ts, w, h, frame: VideoFrame \| ImageBitmap \| ArrayBuffer, acquireMs?, path?}` (transfer) |
| main→worker | `track` / `trackStop` | `{track, timeOrigin}` (transfer) / — (worker-mstp path) |
| worker→main | `trackState` | `{ok, error?}` |
| worker→main | `processed` | `{id, ts?, holdMs?, results: ScanResult[], telemetry}` (results are sent only when non-empty; telemetry is throttled to 2 Hz) |
| main→worker | `config` / `roi` / `pause` / `resume` | partial config |
| main→worker | `decodeImage` | `{reqId, bitmap}` → `imageResult {reqId, results}` |
| main→worker | `destroy` | — |
| worker→main | `destroyed` | — (ack, added by B) |
| worker→main | `error` | `{code, message, fatal}` (a fatal error makes main restart the worker once) |

## C ABI (`core/api/api.h`, exported to WASM)
```c
typedef struct se_engine se_engine;
se_engine* se_create(const se_config* cfg);
uint8_t*   se_frame_buffer(se_engine*, int w, int h);           // JS writes Y8 here
int        se_process_frame(se_engine*, int w, int h, double ts_ms, double budget_ms);
const se_result* se_results(se_engine*, int* count);            // valid until next call
const se_telemetry* se_telemetry(se_engine*);
int        se_decode_image(se_engine*, int w, int h);           // uses frame buffer, full cascade
void       se_set_config(se_engine*, const se_config*);
void       se_destroy(se_engine*);
```

### As built (agent A, 2026-11-27): accepted amendments
`core/api/api.h` is the authoritative source (byte offsets in comments, layouts checked by `static_assert`).
- `se_telemetry` is both a `struct` (no typedef) and a function, like `struct stat` / `stat()`. C callers write `struct se_telemetry`. The WASM export is `_se_telemetry`.
- `se_frame_stride(eng)`: rows are padded to 16 bytes, so JS must write the Y8 frame at this stride (the `VideoFrame.copyTo` layout).
- `se_rgba_buffer(eng, w, h)` / `se_ingest_rgba(eng, w, h)`: the RGBA fallback path, with the RGBA→Y conversion done in WASM SIMD. `stage_ms[ingest]` is set only here, so JS adds its own copy time.
- Introspection: `se_abi_version()` (`SE_ABI_VERSION`), `se_sizeof_config/result/telemetry()`, `se_version()` (`"0.1.0+<variant>"`), and `se_config_alloc()` / `se_config_free()` for JS without struct layouts.
- Return convention: `se_process_frame` / `se_decode_image` return the result count (≥ 0), or `-(se::Status)` on error.
- Fixed layouts:
  - `se_config`, 64 B: `symbologies` (`SE_SYM_QR` 0x1 | `SE_SYM_CODE128` 0x2), `max_width`/`max_height` (default 1920x1080), `max_results` (default 1), `tier`, `min_len_code128`, `roi_x/y/w/h` (normalized), `try_harder`, then reserved.
  - `se_result`, 4160 B: `symbology`, `text_len`, `quad[8]` (TL, TR, BR, BL), `confidence`, `track_id`, `status`, `flags` (bit0 inverted, bit1 mirrored, bit2 GS1; see the flag notes below), then `text[4096]` at offset 64. `SE_MAX_RESULTS` = 8.
  - `se_telemetry`, 128 B: `frame_count`, `result_count`, `width`, `height`, `stage_ms[8]` (ingest, stats, track, localize, decode, total), `mean_luma`, `noise_sigma`, `saturated_ratio`, `sharpness`, `p2/p50/p98`, `last_status`, `ts_ms` (double), `arena_high_water_kb`, `heap_allocs`, then 8 reserved words (wave 2 telemetry goes here).
- Memory: a fixed 48 MB heap (no growth), one Y8 frame of `max_width x max_height`, an 8 MB per-frame arena, and a lazily allocated RGBA buffer.
- zxing is isolated in `core/api/zxing_bridge.cpp`, built with WASM exceptions (native EH for the SIMD variants, JS EH for scalar-st). The rest of the engine stays `-fno-exceptions`.
- `se_decode_image` uses zxing `tryDenoise = true` and `maxSymbols = 1`, which differ from zxing's defaults. This is why the vanilla-path `ours` read +0.4 pt over zxing-vanilla on synth-quick (status/C.md).

### ABI v2 (agent G, wave 2, 2026-11-27): the integrated pipeline
`SE_ABI_VERSION` is 2 and `se_version()` returns `"0.2.0+<variant>"`. The struct sizes are unchanged (64 / 4160 / 128 B): the new fields use the reserved words. The JS binding (`js/src/backends/se-wasm.ts`) picks the layout from `se_abi_version()` and still accepts ABI 1.
- **`se_config`:**
  - `min_len_qr` @44 (0 → 1).
  - `duplicate_cooldown_ms` @48: 0 → 1500, < 0 → continuous. JS `duplicateCooldownMs: 0` (continuous) is written as -1.
  - `engine_flags` @52: `SE_ENGINE_NO_ZXING` 0x1, `SE_ENGINE_NO_ML` 0x2, `SE_ENGINE_NO_TRACKER` 0x4 (bench/debug).
- **`se_result`:**
  - `level` @56: the docs/04 §7 cascade level of the decoding step.
  - `source` @60: 0 frame, 1 preprocessed crop, 2 multi-frame fusion, 3 temporal denoise, 4 zxing on the ROI, 5 zxing on the full frame.
  - `confidence` is now real: Code128 0.6–0.95, QR `1 - ecUsed/ec`, zxing 0.85.
  - `track_id` is > 0 in live mode and -1 for `se_decode_image`.
- **`se_telemetry`:**
  - `sharpness` @60 is **0..1**, `v / (v + 300)`, where v is the Laplacian variance on the 1/4 downsample. Below about 0.15 means blurry. The raw v is in `sharpness_raw` @120.
  - `candidates` @96.
  - `candidate_x` / `candidate_y` @100/104: the best undecoded candidate, normalized 0..1, or -1 for none.
  - `tracks` @108, `cascade_steps` @112, `adaptive_steps` @116.
  - `pipeline_flags` @124 (`SE_PIPE_*`: deadline hit 0x1, ML ran 0x2, zxing ROI 0x4, zxing full 0x8, fusion 0x10, still 0x20, fallback localizers 0x40, budget capped 0x80, Code 128 level 1 chunked 0x100). The last three are described below.
- **`double se_bench_tier(void)`:** the docs/03 tier workload in ms (desktop i7 WASM simd-st: about 12.6 ms). The tier thresholds in `js/src/tier.ts` and docs/03 use these units.
- **Frame buffer:** each slot holds ≥ `max_width * max_height` bytes, and **the pointer changes every frame** (FramePool history). JS must call `se_frame_buffer` before every frame. The binding does.
- **Confirmation in the engine (docs/04 §8):** min length per symbology, per-track dedupe and the (symbology, text) cooldown run inside `se_process_frame`. The worker reports `ready.engineConfirms = true`, and the main thread then skips its `DuplicateFilter`. JS min length and cooldown remain only for the comparator backends (`zxing`, `native`).

**TS additions for ABI v2:**
- `ScanResult.level?` and `ScanResult.source?` (`'frame' | 'crop' | 'fusion' | 'denoise' | 'zxing-roi' | 'zxing-full'`).
- `Telemetry.candidateCenter` is now filled (frame px; the binding scales the normalized engine value), and `Telemetry.candidates` is filled.
- `Telemetry.engine?`: `{abi, tracks, cascadeSteps, adaptiveSteps, sharpnessRaw, pipelineFlags}`.
- `ReadyMsg.engineConfirms?`.
- `FocusKicker.lowSharpness`: 0.15 for both the engine and the JS stats.

### Engine updates (agent J, 2026-12): flags and weak Code 128 reads
- **`SE_PIPE_FALLBACK_LOC` (0x40):** set when the fallback localizers added candidates for a frame. These run when the normal cascade read nothing and time is left, and they are a full-resolution Code 128 search and 2x QR regions of interest. A set bit means the frame needed the fallback path, which costs extra time.
- **`SE_PIPE_BUDGET_CAPPED` (0x80):** live mode only. The scheduler capped the frame budget because the frame was blurry or recent frames kept failing. Remaining cascade work resumes on the next frame. It is never set for still decodes.
- **`SE_PIPE_C1_CHUNKED` (0x100):** live mode only. Code 128 level 1 decoding runs in chunks on tracked candidates. The bit is set when that work was cut by the frame deadline, or when it resumed progress saved from an earlier frame of the same track. It is never set for still decodes.
- **`se_result.flags` bit0 (inverted):** now set for inverted Code 128 as well as inverted QR. Earlier engine builds set it only for QR, so a client that treated bit0 as "QR only" should stop doing so.
- **Weak Code 128 reads in live mode:** a Code 128 read with `confidence` below 0.7 needs two frames to be confirmed, so it is emitted one frame later than a strong read. Reads at 0.7 or above are emitted as soon as they decode. Still decodes are not affected.

**TS additions:**
- Worker results carry `fw` and `fh` (the display-frame size). `toScanResult` in `js/src/scanner.ts` uses them to map a landscape worker frame onto a portrait `<video>` (rotate, then scale), which fixes the iOS outline. It needs a phone check.
- `ScanResult.inverted?`, `ScanResult.mirrored?` and `ScanResult.gs1?`: decoded from `se_result.flags` by the SE backend. They are absent for the comparator backends.
- `SE_PIPE` gains `fallbackLoc`, `budgetCapped` and `c1Chunked`, and `decodePipelineFlags(flags)` and `decodeResultFlags(flags)` are exported from `js/src/backends/se-wasm.ts`.
