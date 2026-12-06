# Coordinator backlog (inputs for wave 2)

Collected from the wave-1 status reports. Wave-2 owners should pick these up.

## From B (web)
- Engine: normalize `sharpness` telemetry to 0..1 (currently ~1000-scale), or B changes its threshold.
- Engine: add the best undecoded candidate's position + count to telemetry, so the JS focus-kick can fire.
- Engine: export `se_bench_tier` (the real micro-benchmark), replacing B's JS placeholder.
- Engine: confirm the frame buffer covers the full max_width × max_height (B sets 1920×1920 for portrait).
- Move QR min-length + the duplicate cooldown from JS into the engine confirmation logic (docs/04 §8).
- docs/08: document B's API additions: the `backend`, `createWorker` and `debug` options, `attach({stream})`, the `torch`/`echo` events, the `invalid-config` error.

## From A (foundation)
- `se_process_frame` ignores `budget_ms`; `confidence` is always 1; `track_id` is -1. All of these are fixed by the scheduler/tracker integration.
- simd-mt has been run only under node and in headless Chrome. It still needs a check in a real COOP/COEP page on a phone.

## From F (ML)
- P5.5: integrate the ML localizer with the classic finders (union + IoU dedupe, cadence: every frame without tracks, else every 3rd).
- bench CLI: add the `--ml-only` flag (localizer recall/latency per bucket).
- Dedupe F's `resizeTo160x120` with A's `downsampleTo`. Native ML builds are scalar-only: enable SIMDe for core/ml.
- Watch: ~0.93 FP/frame on the synth negatives bucket; sub-1.5 px modules are found only 57–79% of the time (detect at 192x144 on tier-high?).

## From E (QR)
- The QR finder is ~4x over budget (2.2 ms native at 640x360 → ~9–13 ms on phone vs 3 ms). Fixes: SIMD the row scan, run it on the ML ROIs only, or run it at 320x180 with a refine pass.
- Small modules lose to zxing (1.5 px: 58 vs 65%). Fall back to zxing's finder at cascade level ≥ 2, or upsample the ROI first.
- Small losses on the easy synth-quick buckets (1–2 of 38). Keep a zxing fallback in the cascade until these are fixed.
- Preprocess: make the glare mask not flag overexposed white paper.
- Integration: one `QrFusionAccumulator` per track. Keep `SE_ZXING_EH_FLAGS` stable.

## From D (Code 128)
- Scheduler: call decodeCode128 at level 0, then level 1 (the model-based heavy-blur stage, 3–8 ms). Level 1 needs splitting or a skip rule. Pass the frame noiseSigma and the `timeUp` hook.
- A failing level-0 attempt costs 0.9–2.5 ms, which is 2–3x over the phone budget.
- The 1D localizer misses on the downsample hurt glare-small (95 vs 100%) and small-module 2 px (89 vs 97.4%). Fallback: run the localizer at 640x360, or use ML candidates.
- Gaps: low contrast ≤ 15% (localizer gates), inverted codes, perspective tests.
- Dedupe the duplicated helpers (downsample, noise estimate, glare mask, Sobel, bilinear) with core/frame + core/preprocess.
- Nice to have: a GS1 flag in DecodeResult. Bench: check how zxing text with control characters is escaped.

## Owner-only (cannot be done by agents)
- On-device fps / camera checks (P1 gate ≥ 15 fps on tier-low).
- Recording real clips with the demo record mode.
