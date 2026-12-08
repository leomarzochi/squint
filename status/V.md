# Agent V: real-clip QR (glare, foil, bent): diagnosed, NOT solved (0 new reads)
Builds: build/V-native, build/V-wasm-simd-st. No git. No pipeline.cpp edits.
Scratch: scratchpad/V: vclip (per-frame cw errors vs TRUTHCW + simulated fusion), qd (decode from a given finder
triple), enc.py (truth cw, mixed segments), tmat/shiftf/sep/blind/curv/d8 (grid vs truth, oracle warps).
Reverted experiment sources kept: scratchpad/V/qr_sampler.trace.cpp, qr_finder.ffn.cpp.

## truth.json (+ clips copy, in sync)
Added Bent (arm text), Foil-wrinkle-qr + Foil-missing_limit (wa.me), Hard_angle (C128 LVQG42389, for W).
Glare_on/Glare_plus: no read -> still no truth (format v4-H mask 3; data != wa.me, so a different text).

## Real bench (live budget 30 tier 2 + 8 still frames): bench/out/V-real-base.json
1/11 live (Good_code_128), all QR clips NO live, 0/8 still (ours + zxing-vanilla), 0 wrong. Unchanged at the end.

## Findings
- Fusion (why it fails): arm clips 57-04/57-53 are static: the SAME 15-20 of 44 cw are wrong in every frame
  (systematic geometry/photometry), simulated fusion stays at 17 -> fusion cannot reach 5. Erasures cannot
  either (17 errors > 10 parity). Accumulator also locks the first key it sees twice (frames_ > 1): on Foil the
  key flips v3/v4 per frame -> may lock a wrong version. Not fixed (no read gain possible now).
- Foil (wa.me, v4-H m3, byte mode verified): localizer quads often from wrong triples (decodeQR finder
  predictions 5 modules off; findFinderNear finds them at the right spot). Even with the true triple ~260 module
  errors. Oracle per-5x5-block shift: 260 -> 96 (smooth 2D wrinkle warp up to 0.8 module); separable row/col
  oracle 219 -> 122. Blind local fits (edge energy, +-0.5 / +-1 module) do not find it (231 -> 238/255).
- Bent: cylinder bend; timing row is a CURVE in the image, ~1.25 module off the finder+alignment homography and
  also 1 module off along the line (wrong parity); straight-line timing fails (q 0.58). zxing also 0.
- Mondelez finders: thin outer ring, grey centre; findFinderNear still finds them at correct predictions.

## Tried, reverted (no gain)
- findFinderNear extra threshold passes (38 / 62 %): Foil per-frame cw errors identical.
- Sequential polarity-aware timing tracker + Viterbi perpendicular timing trace (+ trace points as residual-field
  control points): Bent/Foil cw errors unchanged (trace rejected: parity off by 1 module).
- Function-pattern-guided curvature fit (python, 4 quadratic warp params): Bent func errors 40 -> 34, data ~50 %.

## Kept (debug only, g_debug, production 0)
- qr_decode: g_debug >= 3 dumps the grid also when the format fails. qr_sampler: g_debug >= 3 prints timing offsets.

## Gates
- native ctest: decode2d/track/preprocess/sched/ml etc pass; test_decode1d, test_api, test_pipeline FAIL on C128
  cases (W's in-progress decode1d). WASM simd-st: full build blocked by W's code128.cpp:2201 compile error; my
  modules (decode2d, track, preprocess) 3/3 pass, 0 warnings.
- quick bench A/B, 200k soak, dist rebuild: NOT run (tree not buildable while W edits decode1d; my shipped change
  is debug-only, behaviour = T).

## Next (proposal)
- Geometry is the blocker on all 5 QR clips: needs a parity-free 2D warp anchored on timing curves (trace both
  parities), finder rings/edges and symbol border, then fit per-region; or ML corner/grid regression.
