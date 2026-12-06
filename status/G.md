# Agent G (integration, wave 2): status

Done. Owned: core/sched, core/track, core/api, wasm/. Nothing committed. Build dirs: build/G-native, build/G-wasm,
build/G-bench (bench), build/G-wasm-<variant> (dist). Load avg 12–41 during runs: timings are upper bounds.

## Pipeline (core/api/pipeline.cpp, engine.h)
1. Stats on the 1/4 downsample (`downsampleTo` + `computeStats`). Full-res noise = 4 x σ(1/4).
2. [A] Fast path: every decoded live track -> 1 item at its `lastDecodedStep`, Kalman-predicted quad.
3. [B] Localize. ML 160x120 (A's `downsampleTo`, not F's resize) every frame w/o tracks (hits>=2), else every 3rd.
   localizeLinear on the 1/2 downsample (frame > 960 px wide) or the full frame. localizeQR: live on ML 2D ROIs
   (2x box, full-res if <= 360 kpx); full frame if ML is off / in still mode. ML merged with classic by IoU>0.25
   (score boost); ML-only boxes become candidates (QR: effort-2 step).
4. [C] Rank `score*area_w*(1+0.5*track_bonus)`, top N (adaptive), associate to tracks. Undecoded tracks missed
   by the localizer get an item on the predicted quad.
5. [D/E] WorkQueue of (item, step), priority fast-path > level > score. Steps (docs level):
   C128: raw L0 (0), stretch/gamma (1), zxing-ROI (1), D-L1 heavy blur (1, skip rule), CLAHE (2), Sauvola (3),
   2x upsample <2 px (4), Wiener/Gauss on rotated crop (5), temporal denoise (6).
   QR: effort0 + fusion (0), effort1 (1), stretch (1), zxing-ROI (1), ML-quad effort2 (2), CLAHE (2),
   Sauvola k .2/.34/.5 (3), upsample <2.5 px (4), deblur (5), temporal (6).
   L1 skip rule: run if still / sharp01<0.25 / L0 anchored <=4 lines; else only if sharp01<0.6 and no glare.
   Gates: `Scheduler::timeUp` passed to both decoders; non-interruptible steps need their EMA cost (prior seeds,
   ML calibrated at create). Cut-off items store `resumePos` on the track, resumed next frame.
   False-read guard: Code128 from a preprocessed crop needs confidence >= 0.7 (removed a 1-char read from deblur).
6. zxing full frame: live every 4th frame if its EMA cost fits; still always (tryHarder/rotate/invert/denoise).
7. [F] Confirmer: QR/C128 strong, min length per symbology, per-track dedupe + (sym,text) cool-down. Single-code
   stop on the first confirmed OR suppressed read.
- Still (`se_decode_image`): pass A classic localizers, levels 0–1; pass B ML + full cascade; then zxing. No
  tracker/cool-down.
- Frames: FramePool 1 write + up to 4 history slots (<= 20 MB budget), rotated after each live frame
  -> **JS must call se_frame_buffer every frame** (B already does).
- `SE_PIPE_PROFILE=1` (per-step table at exit), `=2` (+ every emit).

## Bench: quick suite, se_decode_image, native, load 12 (bench/out/G-ours-quick.json)
| bucket | ours | zxing | | bucket | ours | zxing |
|---|---|---|---|---|---|---|
| clean | 100 | 100 | | contrast-40 | 100 | 51.3 |
| motion-2 | 100 | 100 | | contrast-25 | 90.8 | 19.7 |
| motion-5 | 93.4 | 81.6 | | contrast-15 | 54.0 | 0 |
| motion-8 | 55.3 | 36.8 | | contrast-10 | 2.6 | 0 |
| motion-12 | 35.5 | 10.5 | | dark-0.3/0.15/0.08 | 100/100/100 | 100/89.5/44.7 |
| defocus-1/2/3 | 100/57.9/13.2 | 100/22.4/1.3 | | small-3/2px | 98.7/100 | 98.7/93.4 |
| glare-small | 94.7 | 89.5 | | small-1.5/1.2px | 80.3/19.7 | 25.0/1.3 |
| glare-large | 75.0 | 44.7 | | angle-0/30/60 | 100/100/98.7 | 100/50/50 |
| glare-stripe | 67.1 | 14.5 | | curved | 100 | 97.4 |
| **hard** | **75.6** | **48.9** | | **overall** | **78.3** | **54.7** |
False reads: **0** (negatives 0). P3 gate (>= zxing every bucket, 0 false, +15 hard): **met** (+26.7).
Latency (still mode, native, load 12): median 3.9 ms (zxing 4.3), mean 36 ms, p95 188 ms (zxing 5.7):
failing images run the full cascade (negatives p95 690 ms). report.py flags p95 on hard buckets -> justified
(still mode = no deadline); live mode is budget-bound. Zero-hit steps on quick: c128-sauvola, qr-sauvola x3,
qr-mlquad (~40 s of 300 s total): candidates to drop/gate (H/I).

## Live timings
- 5 ms budget, 40 hard 720p frames: worst 5.08 ms native, 5.53 ms WASM simd-st (8.9 at load 30).
- Fusion e2e: v5-L QR, 18% glare moving + code drifting: decoded frame 2 via fusion (source 2, level 6).
- Blur e2e: Code128 σ3 defocus read by D-L1 (level 1).
- Alloc: 0 operator-new per frame after warm-up (zxing off, C128 + blur + negatives, 24 frames).
- se_bench_tier: native 15–17 ms, WASM simd-st 13–15, simd-mt 13, scalar-st 28 ms (desktop i7).

## Sizes (dist/engine, gz -9) — budget 450/470 KB
simd-st.wasm 402,722 · simd-mt.wasm 408,531 · scalar-st.wasm 394,844 · js 3.5 / 7.5 / 4.7 KB. All 3 smoke 40/40.

## Tests
native ctest 13/13, WASM simd-st ctest 14/14 (test_sched, test_track, test_api golden 40/40, test_pipeline,
smoke). test_pipeline: fusion, L1 blur, 5 ms deadline (native <= 6.5, WASM <= 10), alloc counter, bench_tier.

## ABI v2 changes (for agent I: docs/08 + byte offsets; for B: binding)
- `SE_ABI_VERSION` 1 -> 2, `se_version` "0.2.0+". **B's binding checks abiVersion 1 -> must update to 2.**
- se_config: `min_len_qr` @44 (0->1), `duplicate_cooldown_ms` @48 (0->1500, <0 = continuous),
  `engine_flags` @52 (1 no zxing, 2 no ML, 4 no tracker), reserved @56..63.
- se_result: `level` @56 (cascade level), `source` @60 (0 raw, 1 crop, 2 fusion, 3 temporal, 4 zxing ROI,
  5 zxing full). `confidence` now real (C128 0.6–0.95, QR 1-ecUsed/ec, zxing 0.85). `track_id` > 0 live.
- se_telemetry: `sharpness` @60 now 0..1 = v/(v+300) (v = Laplacian variance on 1/4; blurry < ~0.15–0.25);
  `candidates` @96, `candidate_x/y` @100/104 (normalized 0..1, -1 none), `tracks` @108, `cascade_steps` @112,
  `adaptive_steps` @116, `sharpness_raw` @120, `pipeline_flags` @124 (SE_PIPE_*).
- `double se_bench_tier(void)` exported (`_se_bench_tier`).
- Frame buffer: each slot >= max_width*max_height bytes (B's assumption holds); pointer changes every frame.

## Requests
- **B (js binding, not edited by me):** abiVersion 2; write min_len_qr (minLength.qr), duplicate_cooldown_ms
  (JS 0 -> write -1; default 1500); read level/source, candidates, candidate_x/y (focus kick: already normalized),
  tracks; keep JS QR min-length + cooldown but engine is now authoritative (JS dedupe now redundant; held code
  emits once per track, not every 1500 ms). Recalibrate tier thresholds for se_bench_tier units (desktop ~14 ms;
  suggest high < 20, low > 60, A53 est. 60–75 ms) — owner device pass needed.
- **I:** docs/08 "As built" from the ABI list above; regression report should mark still-mode p95 as justified.
- **H:** (1) `Code128Info::edgesFound` (better L1 skip rule); (2) D-L1 cost 4.3 ms avg, qr-effort1 8.9, qr-deblur
  15, qr-upsample 11.7 ms per failing call: dominant still-mode cost; (3) qr-sauvola/c128-sauvola/qr-mlquad
  0 hits on quick; (4) Code128 decoder produced a 1-char read on a Wiener-deblurred QR crop (conf 0.6) — guarded
  in the pipeline, worth a decoder-side check; (5) native ML is scalar (7 ms) -> SIMDe would cut still latency;
  (6) bench_decode1d tool currently fails to compile (`toStr` undeclared, your in-progress edit).
- Coordinator: P3.9, P4.1, P4.2, P5.5 integration done (desktop); on-device timings pending.
