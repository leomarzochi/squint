# Agent T: first real-device clips (iPhone 17 Pro Max)

Builds: build/T-native (all), build/T-wasm. No git. Scratch: scratchpad/T (debug tools qrdbg, loc1d, ffn, grid/cmp scripts).

## 1. Live "reads nothing": ROOT CAUSE = clip_replay header parser (tool bug, not engine)
- clip_replay took the FIRST `"width":` / `"height":` in the JSON header. Phone clips carry
  `device.cameraSettings.{width:1080,height:1920}` (portrait camera) before the top-level 1920x1080
  -> the 3 landscape clips replayed as 1080x1920 garbage. Also `expected` with escaped quotes (QR JSON
  text) parsed as `{\`, and only the first expected entry.
- Fix: core/sched/tools/seclip_header.h (top-level-only keys, string unescape, all expected texts),
  used by clip_replay. New flags `--expect TEXT` (repeatable, overrides header), `--reads`; summary line
  gains `| hits N`.
- Good_code_128 after fix: N engine f2fr 1, T f2fr 1 (budget 30, tier 2). Engine was fine.
- Portrait clips (720x1280) had matching dims -> their failures are real (glare, curvature).
- Tests: test_sched "seclip header: top-level size, escaped expected texts"; test_api "real frame: Code 128
  on a box label, live and still" (core/tests/data/real/c128_box_1080p_crop.pgm, 1200x800 crop, live
  within 3 frames landscape + transposed portrait, still).
- Device-side: the JS replay/demo use JSON.parse (unaffected). If the phone also read nothing on
  Good_code_128, that is NOT explained by this bug -> needs an on-device check (agent S / coordinator).

## 2. Real-clip bench: bench/real/run_real.py + bench/real/truth.json (copy in bench/web/clips/real/)
- Per clip: live read (clip_replay, budget 30, tier 2), f2fr, wrong, ms med/p95; still mode on K sampled
  frames for `ours` + `zxing-vanilla` (se-bench, temp suite). `--out json`.
- truth: expected + others (other codes in view). Clips 0/1 have no truth (QR text unknown, nothing reads it).

| clip | live before (N bin) | live after | still ours 8 fr | zxing 8 fr |
|---|---|---|---|---|
| Glare_on_parte_of_the_qr (1080p QR+logo) | NO | NO | 0/8 | 0/8 |
| Glare_plus_wrinkle (1080p) | NO | NO | 0/8 | 0/8 |
| Good_code_128 (1080p) | NO (tool bug) | f2fr 1 | 8/8 | 8/8 |
| Qr_glare-52-20 (C128 heavy glare) | NO | NO | 0/8 | 0/8 |
| Qr_glare-55-55 (C128 half glare) | NO | NO | 0/8 | 0/8 |
| Qr_glare-57-04 (QR on arm) | NO | NO | 0/8 | 0/8 |
| Qr_glare-57-53 (QR on arm) | NO | NO | 0/8 | 0/8 |
0 wrong reads anywhere. ms/frame live med 7-13, p95 10-30 (budget-capped).

## 3. Real QR / glare robustness: diagnosed, NOT solved (0 new reads)
Diagnosis per clip (debug grid dump: `qr::g_debug >= 2` prints the sampled grid):
- Arm QR (57-04/57-53): v2-L (10 EC cw, <= 5 errors), format decodes perfectly (cost 0), RS fails.
  (a) BL finder ring cut by a scratch on both centre lines -> finder missed -> 2-finder guess off by ~1
  module at the bottom. FIXED decoder-side (findFinderNear off-centre cross-check retry, see below):
  finder now found. (b) Remaining: glare sparkle washes out the dark modules in the right-middle
  (grey speckle, not saturated) -> > 5 codeword errors. Needs washout -> erasure marking or fusion.
  Truth is RIGHT: the code uses mixed segments byte `{"id":"` + numeric `40000000000` + byte rest (my
  first segno check used pure byte mode -> false mismatch). True codewords (scratch truecw.py) vs our
  grid: 18/44 cw wrong (37 modules); v2-L fixes 5. Geometry vs photometry (scratch fitgeo.py, oracle):
  best single homography 33 module errors; oracle best shift per 5x5-module block still 23 -> mostly
  photometric (top glare sparkle, bottom-right curl/foil), geometry worth ~10-14 modules. Not a grid bug.
- Mondelez QR (clips 0/1): v4 + centre logo, curved pouch, glare blob; format ok (ec idx 3, mask 3), RS
  fails in all 4 blocks. Global homography + timing offsets do not follow the bend.
- SanDisk C128 (52-20/55-55): bars under glare are SPECULAR: bars brighter than the paper on the left
  ~40% (polarity flips inside one code), unreadable in the middle. Needs polarity-agnostic edge decode.
Tried, reverted: linear1d merge needing v-overlap vs the taller fragment (quick contrast-25% C128
-10.5 pts). Tried twice, reverted: dense local grid fit (per-3-module node shift maximising sample variance,
median field): qr_bench strong curvature +0/100, curvature+tilt +1/100, 0 real reads, still ms up.
Tried, reverted: frame-wide off-centre finder retries (glare-over-finder 98.3 -> 90.0 %), accepting
triples with one timing pattern (glare-over-finder -1.7, no real gain).

## Kept engine changes
- qr_finder findFinderNear: 2nd pass (only if the 1st finds nothing) retries the vertical/horizontal
  cross-checks 0.6/1.1 module off the centre line; stricter accept (module 0.8-1.25x, >= 4 rows).
  Test: test_decode2d "findFinderNear: ring cut on the centre lines (real frame)"
  (core/tests/data/real/qr_finder_scratch.pgm, 160x160). qr_18 golden kept (pass 1 only on miss).
- pipeline: SE_PIPE_PROFILE=2 also prints every localizer candidate (debug only).

## Gates
- native ctest 13/13; WASM simd-st 14/14, 0 warnings; dist rebuilt (prefix T): simd-st 415.0 KB gz,
  simd-mt 419.6, scalar-st 406.1.
- quick A/B vs build/N-native, side by side, 1 thr, repeat 3, load 3.9/4.5 (bench/out/T-ab-base2.json,
  T-ab-new.json): overall 83.65 -> 83.81, hard 81.58 -> 81.75, +3 QR (defocus-3, glare-large,
  contrast-15), 0 losses, 0 false. p95 flag only motion-2px 3.60 -> 3.98 ms (+11%, sub-ms).
- real still mode: ours ms/frame on the failing real frames up ~40-100% (findFinderNear 2nd pass on
  misses; e.g. arm QR 75 -> 161 ms). Live unaffected (budget).
- real bench: bench/out/T-real-final.json.
