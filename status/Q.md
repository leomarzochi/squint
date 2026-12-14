# Q: P2.5 comparators (still suites)
- runner: bench/web/scripts/run-stills.mjs + stills.html (headless Chrome, 1 page, 1 worker). devDeps in bench/web: @undecaf/zbar-wasm 0.11.0 (LGPL, bench only), jsqr 1.4.0, @ericblade/quagga2 1.14.1.
- baselines: bench/report/baselines/{zbar-wasm,zxing-wasm,jsqr,quagga2}-{quick,zxing-samples}.json. scoreboard.py --cmp + make-scoreboard.sh; SCOREBOARD regenerated.
- sanity: zxing-wasm = native zxing-vanilla exactly (quick 1081/1976, zxing-samples 146/158).
- quick hard QR/C128 %: ours 71.7/79.4, zxing 55.6/42.1, zbar 33.9/6.1, jsqr 8.8/-, quagga2 -/7.2.
- zxing-samples hard QR/C128 %: ours 97.8/100, zxing 91.2/100, zbar 70.6/90.9, jsqr 69.1/-, quagga2 -/45.5.
- false reads: quick zbar 1, quagga2 28, jsqr 0. zxing-samples zbar 9, jsqr 10, quagga2 1.
- timing caveat: load 5-47 (ML training). quick: zbar/zxing-wasm/quagga2 repeat 3, jsqr repeat 1 (0.6 s/img); zxing-samples repeat 1. Browser main thread, not comparable to native. quagga2 ms include its image load.
- scoring: n/a engines run own symbology + negatives only. n/a not counted as miss. Per-symbology tables in SCOREBOARD.
- not done: full suite (not asked), clip replay for zbar/jsqr/quagga2 (replay still zxing-wasm only).

# Q (wave 8): QR live speed (time-to-first-read, live p95)
Builds: build/Q-native, build/Q-base (pre-change binaries, A/B), build/Q-var (2F score off, live-suite check), build/Q-wasm. No git, no pipeline.cpp edits.

## Measured (before)
- Real QR clips (Bent, Foil x2, Qr_glare 57-04/57-53): live 0/5. ~12 ms/frame median (fail cap), p95 ~29 ms.
- Where time goes, Bent 57 frames: c128 steps ~770 ms (raw 163, blur 185, deblur 242) vs QR steps ~17 ms.
  403 Linear1D cands (fakes on the QR's own module texture + text) vs 30 QR. QR = 2-finder cand, score 0.24-0.26
  (0.3 * timing) < 4th fake C128 (0.34-0.40) -> cut by top-N (nCand 4). qr-raw ran on 3 of 57 frames.
- Synthetic/hard QR clips f2fr: motion-blur-settle 19, motion-sweep 2-6, dim-noise-shake 8, rest 1.
- Per failing frame: qr-mlquad (effort 2 on ML-only box, no finder) 4-6 ms/call, 0 hits / 55 calls on all clips;
  qr-sauvola x3 + qr-stretch 2-4 ms each (mostly prep crop); c128 steps on QR texture ~1/3 of decode ms (synthetic).

## Changes (core/decode2d only)
- qr_decode.cpp: live (timeUp set) effort 2 with no finder at any corner -> return NotFound before sampling.
- qr_decode.cpp: live effort 1 without the TL/TR/BL triple -> search missing corners (BR too) at radius 3
  (Y's request). Live only: in stills the bar fakes of C128 images cost c128 p95 +12 %.
- qr_finder.cpp: 2-finder score 0.3*alt -> 0.8*alt (0.6-0.8), capped below every triple of the same image
  (uncapped: angle-0/qr_0033 33 -> 136 ms, fake 2F ahead of a weak 0.54 triple).
- tests (test_qr.cpp): live effort-2 no-finder skip (no sampling live, full search still), live effort-1
  missing-corner search (180 deg candidate + 2.5 module corner error; fails without the change), 2F score range.

## Results (after)
- clips f2fr: motion-blur-settle 19 -> 2 (p95 29.4 -> 9.4 ms), motion-sweep 6 -> 2 (p95 30.2 -> 25.8),
  Bent live NO -> yes f2fr 2 (first live real QR read). Others unchanged. Foil/Qr_glare QR still unread. 0 wrong.
- C128 clips (synthetic, hard, Good_code_128, Hard_angle, Qr_glare 52-20/55-55): f2fr/p95 unchanged.
- quick stills (ours, 2x2 runs side by side, repeat 3): reads 1656 -> 1658 (glare-large +1, small-1.5 +1),
  0 false. overall p95 +0.4 % (min) / +0.7 % (med). glare-large -4 %, small-1.5px -12 %, clean -11 %.
  blur-motion-8px +8.0 % JUSTIFIED: per-symbology p95 qr -0.4 %, c128 -0.8 %; one image (qr_0014) moves into the
  p95 slot: a fake 2F cand (0.60) now outranks the reading ML cand (0.50), its level-5 deblur runs first (+29 ms).
  contrast-25% +5.8 % min / +2.4 % med (noise).
- ours-live quick: reads 1168 = 1168, 0 false, overall p95 -5.7 %. Per-bucket p95 swings +-40 % also with the 2F
  change off (Q-var): tracker state carried across unrelated stills; not attributable.
- soak ours-live 200k seed 20261206: 0 wrong.
- soak seed 20261208 (open C128 issue): base 3, Q 5 then 4 (two runs). All fake-code128 bad-check / mixed C128,
  set changes run to run (load-timing). Same seed 80k --budget-ms 1e5 side by side: base 1 (clip 2245), Q 0.
  No QR wrong read in any run. The C128 bad-check false reads stay open (HANDOFF step 0, not QR).
- gates: native ctest 13/13, WASM simd-st 14/14, 0 warnings. js untouched (no dist rebuild needed for tests).

## Requests (pipeline owner, core/api/pipeline.cpp)
- R1 (biggest live cost): drop or demote Linear1D candidates whose centre is inside a Matrix2D candidate quad
  (QR module texture fakes). Real QR clips: c128 steps are ~95 % of decode ms; synthetic QR clips ~1/3.
- R2: top-N kind diversity: keep one slot for the best Matrix2D candidate when the top-N is full of 1D.
  With R2 the 2F score boost could go back down (it costs the blur-motion-8px tail above).
- R3: qr-sauvola20/34/50 run back to back on blurred QR frames (3 crops x 3-4 ms, 0 hits on the clips): one
  sauvola per frame, rotate the window across frames.
- Foil: still needs logo erasure + thin-ring finder detection (Y). Bent live read is 1 frame (f2): fragile.

## 2F boost re-sweep (coordinator, with R2 live)
- kTwoFinderScore 0.3 / 0.5 / 0.8, clips: first-read frame identical (Bent 2, blur-settle 2, sweep 2), 0 wrong. Hard_angle 1/1/5 (lower is better, one run).
- quick stills (2 runs each vs 0.8): 0.3 loses 2 reads (glare-large, small-1.5), glare-large p95 +28 %; 0.5 reads equal, blur-motion-8px -0.5 % (no gain). 0.8 kept.
- blur-motion-8px +8 % stays accepted (one synthetic image, qr_0014; per-symbology p95 unchanged).
