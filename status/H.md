# status/H: module performance & gaps (wave 2)

Build dirs: `build/H-native`, `build/H-wasm` (modules `common;simd;mem;frame;preprocess;localize;decode1d;decode2d;ml`).
ctest: 9/9 native, 9/9 wasm-simd-st. Full `SE_MODULES=all` wasm build (`build/H-wasm-all`): my modules compile
and pass; only G's `core/api/pipeline.cpp:720` fails to compile (const `ok` assigned): G's file, not mine.
No git commits. Timings are on a shared machine; load average given per row.

## 1. QR finder speed (core/decode2d/qr_finder.cpp)
- Binarizer: no integral image. 15x15 sums = running u16 column sums (1 fused add/sub pass per row) + 3+5-tap
  horizontal box, SIMD compare 16 px/step, compare skipped on flat chunks. Flat blocks: 5x5-block mean
  (40x40, from 8x8 block sums) instead of per-pixel 45x45: the only intended output change.
  Block min/max + dilation + block sums in SIMD.
- Row scan: SIMD `bin[x] != bin[x+1]` bitmask, then a transition list, then a vectorized integer 1:1:3:1:1
  pre-filter (strictly looser than `ratioOk`), so only ~2% of runs reach the float test.
- Half-res level uses `frame/downsample2x` (SIMD).
- Kept: `qr::g_reference=1` (wave-1 path, A/B), `g_rowMode` (row step 2 + fill-in: rejected, it loses 11 pts at
  2 px and 15 pts at 1.5 px), `g_stageMask` (profiling).

| localizeQR 640x360 (300 scenes v1-10, A/B interleaved) | before | after |
|---|---|---|
| native (SSE2 via SIMDe), load 10 | 2.74 ms | 1.12 ms |
| wasm simd-st (node), load 10 | 2.92 ms | 1.18 ms |
| single-scene min-batch (QRLOOP), native / wasm, load 9 | ~1.8 / 2.8 ms | 0.69 / 0.84 ms |
Target 0.5–0.75 ms: met on the single scene, **not** on the 300-scene average (≈1.1 ms at load 10). Left:
cross-check walks and level-1 scan (~0.25 ms). A row stride costs read rate (see above).
- Read rate unchanged: qr_bench synthetic hard 86.2 → 86.1% (motion-8: 33 → 32, 1 image); 0 wrong; 2000 negatives:
  0 false.

## 2. Code128 level-0 failing cost (core/decode1d)
- `Code128Options::staleLines` (default **0 = off**): the edge stage stops after K lines with no new full read and
  no anchored growth of ≥ 2 symbols. Glare-touched lines never count. K=3: defocus σ2 failure 2.1 → 1.04 ms (load 9),
  but synth-quick loses 1–2 images on blur-motion-12, defocus-1 e2e, contrast-10/15 GT. So it is off by default.
  Use it on tier-low only.
- `estimateLevel1Worth(const Code128Info&)` + new level-0 info fields (bestAnchored, softFull, checksumFailed,
  glareLines, edgeDensity). `bench_decode1d l1worth 20`: skipping level 1 below 0.25 saves 42% of the level-1 time
  spent on failures, and loses 6 of 78 level-1 reads.
- **Not done:** SIMD in sampleLine/smoothing (the profile: sampleLine 37%, beam 25%, envelope 13%); level-1 split.

## 3. Small codes / low contrast / easy-bucket losses
- `localizeQRInRois(img, scale, rois, n, out, max, scratch, bytes, padFrac=0.15, Arena* upsample=nullptr)`:
  finder on ROI crops; with an arena the ROI is bicubic 2x first. Using a GT-jittered ROI (an ML stand-in) + 2x:
  **1.5 px 58 → 100%, 2 px 95 → 100%** (zxing 65/96). 0 false on 2000 negatives with central ROIs + 2x.
  The real gain is capped by ML recall at 1.5 px (~79%, status/F).
- Code128 e2e: full-res localize **fallback** when the half-res candidates fail (harness `Pipeline::minLocalizeWidth`;
  G should copy it). synth-quick e2e all 77.5 → 80.2%: small-2px 89 → 97, 1.5px 53 → 74, glare-small 95 → 97,
  glare-stripe 79 → 87, 3px 95 → 97. 0 wrong, 0 false.
- Localizer low-contrast tier `LinearLocalizerParams::lowTierNoiseK` (default 0; suggested 0.8): the extra
  coherent low-energy candidates are appended after the normal ones. Gives +0.3 pts overall (defocus-3, 1.5 px).
  contrast-15% e2e stays at 63% (its gate is the noise-relative K=3, and an OR-gating variant lost other buckets).
  **Gap remains.** `minEnergyNoisy` was added but has no effect (the floor is not the binding gate).
- QR easy-bucket losses: the cause was the glare mask flagging saturated white paper (see 5). With the new
  preprocess mask, synth-quick QR: clean/angle-30/60/defocus-1/dark-0.3/contrast-40/small-2px → 100%,
  glare-large 55 → 71%, hard 68.9 → **70.5%**, no bucket down. 1 left: angle-0 qr_0033 (v4, 180°: right
  finders, wrong grid, not fixed).

## 4. Inverted polarity
`invertImage(src, dst)` (frame_ops, SIMD, in place OK). Test: an inverted QR fails directly and reads after inversion.
The cascade step (an inverted ROI at a higher level) is G's. Code128 on inverted images is not tested.

## 5. Glare mask (core/preprocess/glare.cpp)
`GlareParams::structureDark = 185`: an 8x8 block with saturated AND dark (< 185) pixels is cleared (visible print,
so not specular glare). 0 = old behaviour. preprocess tests pass. qr_bench `QRMASK_PRE=1` uses this mask.

## 6. Dedupe / SIMDe
- core/ml now uses `simd/simd.h` (SIMDe natively): native ML 7.7 → **1.0 ms**, parity 24/24 still bit-exact
  (test_ml native + wasm).
- QR finder: its integral image is gone, and it uses frame downsample2x.
- **Not done:** Sobel/bilinear/noise/glare helpers in decode1d/localize tests, F's `resizeTo160x120`.

## 7. ML false positives: **not done** (no time). Proposed: structure-tensor coherence inside the box.

## API changes (all additive, defaults keep old behaviour except glare structureDark)
- decode2d: `localizeQRInRois(...)`; `qr::binarizeForTest(...)`; debug globals `qr::g_reference/g_rowMode/g_stageMask`.
  `se_decode2d` now links `se_frame` PUBLIC (needs `frame` in SE_MODULES).
- decode1d: `Code128Options::staleLines`; `Code128Info::{bestAnchored, softFull, checksumFailed, glareLines,
  edgeDensity}`; `estimateLevel1Worth()`.
- localize: `LinearLocalizerParams::{minEnergyNoisy, lowTierNoiseK, lowTierCoherence, lowTierMinEnergy}`.
- frame: `invertImage()`. preprocess: `GlareParams::structureDark` (**default on**, changes masks on saturated print).

## Requests to G
1. ML-guided QR: when the full-frame QR finder misses, call `localizeQRInRois` on the ML 2D boxes with an upsample
   arena if `moduleEstimatePx < 2`.
2. Code128: localize again on the full frame (or 640x360) when the half-res candidates fail, then dedupe the
   candidates by centre. Set `lowTierNoiseK = 0.8`.
3. Scheduler: gate level 1 with `estimateLevel1Worth(info0) >= 0.25` under budget pressure; `staleLines = 3` on tier-low.
4. Inverted polarity: `invertImage` on the ROI at cascade level ≥ 3, then the same finders/decoders.

## Repro
Data: `python3 core/decode1d/tests/synth_to_pgm.py bench/datasets/synth-quick <dir>` + a QR list (bucket\tpgm\thex).
`QRAB=1 qr_bench` (A/B timing), `QRLOOP=l [QRSTAGE=n] qr_bench`, `qr_bench --list <qr.tsv>` (`QRMASK_PRE=1`),
`QRROI=1 qr_bench --no-perf`, `LOCW=400 LOCLOWK=0.8 bench_decode1d synth <list>`, `bench_decode1d l1worth 20`,
`bench_decode1d neg 2000` (0 false), `qr_bench --neg 2000` (0 false).
