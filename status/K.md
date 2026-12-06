# Agent K (wave 3): status

Owned: core/decode2d, sched, ml, localize, track, simd. Build dirs build/K-native, build/K-wasm, build/K-bench.
Nothing committed. Load avg 20–75 most of the session (J/L/K benches): all timings = upper bounds, A/B interleaved.

## 1. Blurry frames (live): DONE in sched, NEEDS J's 3-line pipeline wiring (Requests)
- `BudgetPolicy` + `Scheduler::shapeBudget(sharp01)` / `endFrame(read, deadlineHit)`: blurry (sharp01 < 0.25) or
  2+ failing frames in a row -> deadline capped to 12 ms; cascade carries over via track resumePos. `fullEvery`
  (deep frame every N) tested, worse -> 0.
- decode2d: re-sample variants before BR-anchor search (variants 129 hits vs ring 21 on quick); anchor rings
  capped at 1 in live (auto via timeUp; `QrOptions::maxAnchorRing`). Ring 2–4 = 90% of anchor samplings, ~1 hit/5000.
- Tool `clip_replay` (core/sched/tools): real-time .seclip replay, busy frames dropped (browser worker model).
- Hard clips, native, interleaved x5, load ~20 (before = J's pipeline, after = + K diff, shadow tree):

| clip | med ms | p95 | drops | f2fr |
|---|---|---|---|---|
| qr-dim-noise-shake | 31.2 -> 12.1 | 36.3 -> 14.3 | 13 -> 0 | 9 -> 9 |
| qr-motion-sweep | 29.9 -> 14.3 | 40.9 -> 34.0 | 15 -> 7 | 7 -> 7 |
| code128-motion-sweep | 21.8 -> 18.2 | 44.0 -> 33.5 | 11 -> 4 | 8 -> 8 |
| qr-moving-glare | 20.7 -> 11.2 | 33.7 -> 15.2 | 6 -> 1 | 1 -> 1 |
- 0 wrong reads. Quiet-load run (load 4): qr-dim-noise-shake 23.5 -> 10.8 med / 12.3 p95, f2fr 9 -> 8.
- WASM: not replayed (shadow WASM build skipped); cap is wall-clock, so WASM med expected ~12–14 ms. Not verified.
- p95 on qr-motion-sweep / c128 sweep still ~33: sharp-but-failing frames before the streak (2) triggers.

## 2. QR finder: PARTIAL (target 0.5–0.75 not met)
- `localizeQR`: level-0 grouping first; strong triple (score >= 0.55, modules < 4.5 px) -> skip half-res level.
  300 scenes min-of-5 interleaved: 1.46 -> 1.17 ms (-20%, load ~40). Load-6 split before: L0 binarize 0.32,
  L0 scan 0.46, level 1 0.28, grouping 0.07 ms.
- qr_bench read rates identical on all 22 conditions; 2000 negatives 0 false. New `QRABMASK`, `QRPROF` modes.
- Not done: row scan/binarize SIMD rework (H's already SIMD; next lever = cross-check walks, 2-row scan w/o loss).

## 3. Code 128 L1: gate DONE (sched), chunking NOT done (decode1d = J)
- `Scheduler::allowC128Level1(worth, estMs)`: live: worth >= 0.25 or timeLeft >= 2x est. Wired in diff below.
- Preemptible L1 chunks / cheaper failing L0: decode1d-internal -> J (H's `staleLines=3` on tier-low still open).

## 4. ML false positives: DONE
- Logistic calibration of component features (mean/peak prob, log cells, kind purity, kind prob, aspect,
  orientation mag/coherence, 2D), fit on val_syn (python, heads via new `ml_dump`). `minCalibrated` 0.05.
- se-bench --ml-only quick: negatives 1.03 -> 0.57 FP/frame; all FP 0.357 -> 0.178; recall 96.7 -> 96.1
  (val_syn -1.0, eval_fb -0.5 pts). Cost: ML recall small-1.5px 79 -> 75, 1.2px 55 -> 51.
- e2e quick read rate unchanged (small-1.5px 80 -> 84, 1.2px 20 -> 18 = -1 image). No retrain.

## 5. Checks
- native ctest 12/13: test_preprocess fail (L's, preprocess_test.cpp:509) earlier; test_pipeline 5 ms-deadline
  check fails only at load 60–75 (passed at 01:20 with same K code). WASM simd-st: K modules 0 warnings,
  ctest 7/7 (sched, ml, decode2d, track, simd, localize, common).
- bench quick (K-bench, load 35): no bucket read-rate drop > 2 pts vs K-base (load 6); 0 false. p95 NOT
  comparable (load 35 vs 6, clean med 3.5 -> 7.0 = pure load). Rerun at quiet load needed. Still mode
  unaffected by sched changes; decode2d still-mode work only shrinks (early exit), ML removes candidates.
- New tests: test_sched (budget shaping, L1 gate), test_ml (calibration).
- Repro: scratchpad scripts mlfeat.py / mllr*.py (not in repo); `clip_replay [--budget ms] clips...`
  (`CAP= STREAK= FULL= SHARP=` env), `SE_QR_STATS=1`, `SE_ML_CALIB=` (native only).

## Requests
- **J (core/api)**: apply diff (pipeline.cpp, engine.h, api.h). Needs nothing else; measured in shadow tree.
```diff
--- pipeline.cpp.orig	2026-11-28 01:18:48
+++ pipeline.cpp	2026-11-28 01:18:49
@@ -459,6 +459,7 @@
       Code128Info info;
       *r = runC128(x, x.frame, it.c, 0, glareFor(x), true, &info, &gs1);
       it.c128LinesTried = info.linesTried;
+      it.c128L1Worth = estimateLevel1Worth(info);
       it.c128Anchored = info.bestAnchored;
       it.c128EdgeDensity = info.edgeDensity;
       // light-on-dark: edges seen but no start/stop anchor -> same L0 with the profile negated
@@ -575,6 +576,7 @@
     case kC1Blur:
       // heavy-blur stage (3-8 ms): when L0 anchored nothing (blur), or on a blurry frame / still image.
       // Skipped on sharp frames where L0 anchored lines (glare / damage: L1 cannot help).
+      if (!x.still && !x.e->sched.allowC128Level1(it.c128L1Worth, x.e->stepCost[kC1Blur])) return false;
       if (x.still || x.sharp01 < kBlurSharp) return true;
       if (it.c128LinesTried >= 0 && it.c128LinesTried <= 4) return true;  // nothing anchored: blur
       // anchored lines but no read: glare/damage on a sharp frame -> L1 cannot help
@@ -1073,6 +1075,8 @@
     if (small.data && downsampleTo(frame, small) == Status::Ok) x.st = computeStats(small);
   }
   x.sharp01 = normalizeSharpness(x.st.sharpness);
+  // live: blurry / repeatedly failing frames get a capped budget; the cascade resumes next frame
+  if (!still && S.shapeBudget(x.sharp01)) x.flags |= SE_PIPE_BUDGET_CAPPED;
   x.noiseFull = x.st.noiseSigma * 4.f;  // a 4x4 box average divides white-noise sigma by 4
   T.mean_luma = x.st.meanLuma;
   T.noise_sigma = x.st.noiseSigma;
@@ -1328,6 +1332,7 @@
     }
   }
   if (x.useTracker) e->tracker.endFrame(x.seq);
+  if (!still) S.endFrame(e->resultCount > 0 || x.stop, (x.flags & SE_PIPE_DEADLINE_HIT) != 0);
   T.tracks = x.useTracker ? e->tracker.liveCount() : 0;
   T.cascade_steps = x.steps;
   T.adaptive_steps = still ? 0 : e->adaptive.steps();
--- engine.h.orig	2026-11-28 01:18:48
+++ engine.h	2026-11-28 01:18:49
@@ -58,6 +58,7 @@
   int8_t steps[kMaxSteps];
   int nSteps = 0;
   int c128LinesTried = -1;  // from the L0 attempt this frame (skip rule for L1)
+  float c128L1Worth = 1.f;  // estimateLevel1Worth of the L0 attempt this frame (1 = unknown: allow)
   int c128Anchored = -1;    // L0 longest anchored partial (symbols); -1 = L0 not run
   float c128EdgeDensity = 0;  // L0 line-0 edge density (inverted-polarity gate)
   bool decoded = false;
--- api.h.orig	2026-11-28 01:18:49
+++ api.h	2026-11-28 01:19:04
@@ -115,6 +115,7 @@
 #define SE_PIPE_FUSION 0x10        /* a QR fusion decode was attempted */
 #define SE_PIPE_STILL 0x20         /* se_decode_image */
 #define SE_PIPE_FALLBACK_LOC 0x40  /* fallback localizers added candidates (full-res Code 128, 2x QR ROIs) */
+#define SE_PIPE_BUDGET_CAPPED 0x80 /* live: blurry / failing frame, budget capped (sched BudgetPolicy) */
 
 typedef struct se_engine se_engine;
 
```
- **J (decode1d)**: L1 split into resumable chunks (resume token in Code128Info + `timeUp` between stages);
  wave-2 soak bug class (no-stop read, conf 0.60) seen once here on code128-moving-glare (`GLR12`, f57) before
  your latest changes, gone in last runs.
- **L (preprocess)**: test_preprocess fails `preprocess_test.cpp:509 CHECK(eo < 0.75 * eb)`.
- **L (bench)**: rerun `bench/run.sh --suite quick` at quiet load for the p95 gate; browser replay of hard clips
  after J applies the diff.
