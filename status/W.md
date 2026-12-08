# Agent W: real-world Code 128 (glare polarity flip, steep angle)

Builds: build/W-native, build/W-wasm. No git. Scratch: scratchpad W (py/prof.py, blocks.py, align.py, recs.py, pos3.py).

## Changes
- localize/linear1d: `refineAxis` (sheared codes, steep perspective: bar-extent centres in 4 segments along the scan
  dir, line fit, tilt 3-25 deg + straight -> scan dir turned onto the code axis). Only long thin comps (len >= 4 hgt).
  `detail::g_linearDebug`, `detail::g_linearAxis` (A/B).
- api/pipeline.cpp, C128-only (V: no overlap with QR fns):
  - `localizeFallback`: full-res 1D localizer noise = noiseFull/2 (noiseFull ~3.4 on phone frames, real ~0.4-1:
    energy gate dropped short-bar codes); dedupe also drops cands centred inside an earlier same-direction 1D cand.
    New helpers `c128SameDirection`, `c128RectContains`. Debug print under SE_PIPE_PROFILE=2.
  - `runC128` new arg `Code128Accum*`; `c128AccSlot` (per tracker slot, engine.h `C128Acc c128Acc[]`, reset with
    c1Resume); kC0Raw passes it.
- decode1d/code128:
  - `pruneNotches`: narrow element (< 1.5 module) staying within 35% of the amplitude from its neighbours' level
    -> both edges dropped (speck / metallic sparkle inside bars). Off for modules < 2.5 px and next to saturation
    (hi >= 240); runs as a 2nd edge variant after the unpruned passes. DEFAULT OFF (`detail::g_c128Notch` = 0):
    soak seed 20261208 +2 false reads (clips 725, 3222) with it on; no real-clip read gained.
  - `Code128Options::mixedPolarity` (either-polarity anchors), default OFF (reads inverted codes as-is, breaks the
    inverted flag; no real-clip gain).
  - stitch geometry: anchors only from records with >= 2 syms, <= 1 merge when any exist (texture anchors skewed N).
  - `Code128Accum` cross-frame votes (per side index, frame-best only, N histogram, start votes); accept: every pos
    best in >= 3 frames, w >= 2 x second + 1, N and start in >= 2 frames, checksum verifies only. acceptPath 4, conf 0.6
    (live 2-frame confirm intact).
  - reject empty payload (nCodes < 3): model-based stage fitted one on a negative after the axis change.
  - Info: `nBestStop`, `bestStop[]` diagnostics. Debug >= 3 dumps edges.
- tests: decode1d "cross-frame accumulator", "real frame: sheared ... axis fit" (data/real/c128_hard_angle_crop.pgm),
  "real frame: glare-textured ... notch" (data/real/c128_glare_flip_crop.pgm). pipeline_test weak-confirm + decode1d
  soak repro: also set g_c128Notch=0 for the "old path" (notch pruning removes that false read too).
- bench_decode1d: negq cmd, env NOTCH/AXIS/STOPCHECK; locfile FULL/NOISE/LDBG; e2efile MINLW/LDBG/ACCXY; fx INV/LEVEL.

## Tree state (8 Dec 08:50)
- Builds + native ctest 13/13 green, WASM simd-st 14/14, 0 warnings. V's "code128.cpp:2201 compile error" = my
  mid-edit state then; current tree compiles.

## Soak findings
- T baseline (build/T-native) is NOT clean on new seeds: seed 20261208 100k -> 3 wrong (clips 1101, 2245, 2549,
  fake-code128 bad-check/no-stop); fake-code128 30k seed 20261209 -> 1 wrong (clip 114). Pre-existing, also in W.
- axis fit: refined (all 4 segments valid, bar half-heights within 2.5x): bench glare-stripe 0026 kept.

## Real clips (final, live budget 30 tier 2 / still 8 fr)
| clip | before | after |
|---|---|---|
| Hard_angle | NO, 0/8 | yes f2fr 9, 7/8 |
| Qr_glare 52-20 | NO, 0/8 | NO, 0/8 |
| Qr_glare 55-55 | NO, 0/8 | NO, 0/8 |
| Good_code_128 | yes f2fr 1, 8/8 | yes f2fr 1, 8/8 |
Glare diagnosis: one symbol per clip unreadable in the polarity transition (55: pos 3 '49' read 7x among ~20 junk
syms in 30 frames; 52: pos 6 '18' never). Other 9/10 positions decisive (52 via accumulator, 55 with notch on).
Next: dedicated transition-symbol read (local polarity per element + model fit), not done.

## Gates
- native ctest 13/13; WASM simd-st 14/14, 0 warnings.
- quick A/B vs build/T-native side by side, 1 thr, repeat 3, load 3.9/3.7 (bench/out/W-ab4-{T,W}.json): reads
  identical (83.81 / hard 81.75, 0 lost 0 won), 0 false. p95 +5..9% on several buckets, QR and C128 alike (QR path
  untouched by W) -> tree drift vs the T binary (V's concurrent QR work), not isolable without a W-off build.
  With notch on: +5 C128 reads (contrast-10/15, motion-8, small-1.5) but soak false reads.
- soak ours-live 200k seeds 20261206-07 (bench/out/soak-W2): 0 wrong. fake-code128 30k seed 20261202: 0 wrong.
  Seed 20261208 100k: 2 wrong (2245, 2549) = pre-existing, T binary has 3 on that seed.
- dist NOT rebuilt (V).

## Requests
- V (truth): add `Hard_angle-2026-12-08T01-08-43-821Z` expected code128 `LVQG42389`.
- M/docs: Code128Info acceptPath 4 (cross-frame), Code128Accum (internal, no public API change).
