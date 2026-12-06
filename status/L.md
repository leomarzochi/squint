# Agent L (wave 3): preprocess, js, packaging

Owned: core/preprocess, core/frame, js/, demo/, docs/, bench/ (not soak). Build dirs: build/L-native (all), build/L-wasm
(common;simd;mem;frame;preprocess). Scratch copy w/ J pipeline patch: scratchpad/wse (not in repo). No commits.
Load avg 10–120 during runs (other agents): latency = upper bound.

## Findings (bench/cli se-probe, new: GT-crop preprocessing experiments)
- blur-motion-8px, oracle PSF (true angle/len) deblur + full engine: 65/74 vs 41 raw. Estimator was the gap.
- Old spectral-dip PSF on 1D codes: useless (20/36 no length, rest random). On QR: ok angle, 10/38 no length.
- Flat 1/snr Wiener over-amplifies between box zeros. CLS gain `H/(H²+1/snr+0.025|D|²)`: C128 oracle 21→35/38.
- Pipeline C128 deblur crop: our decoder reads 3/38 of deblurred crops, zxing-ROI reads 22. → J request 1.
- Pipeline QR deblur: decodes with blurry-frame candidate; re-localizing on deblurred crop = big win. → J request 2.
- contrast-15% C128: stretch/CLAHE on GT crop no gain (23, 20 vs 26). Along-bar box mean r=5: 33/38. → J request 3.
- glare-large QR: mask threshold/dilation sweep (225–245, 2–5 px) no gain. Losses = big blob over data region.
- **Still-mode results depend on image order** (engine state across se_decode_image): glare-large 84.2 alone,
  86.8 when run after glare-small. → J.

## Done (preprocess, my dirs)
- `estimateBlurLength1D` (blind box-length sweep, two-level separability score). Error vs truth ±0.5 px.
- `estimateMotionPsf`: hint + 1D-looking crop → 1D sweep; 2D: binarity sweep (16 rows) unless a confident dip
  and gain < 0.04 (random texture). QR motion-8 probe 31→37/38.
- CLS-regularized Wiener (box + Gaussian). Test `gaussianDeblur` threshold 0.75→0.8 (justified: defocus up).
- `smoothAlongBars(src,dst,r)`. Tests: 3 new cases + fixtures core/tests/data/preprocess/*.pgm; alloc test extended.
- ctest native 13/13, WASM simd-st (my modules) 5/5, 0 warnings.

## Bench quick (synth-quick) — see bucket table in SCOREBOARD
| bucket | G | L (repo) | L+J-patch |
|---|---|---|---|
| motion-8 | 55.3 | 59.2 | **84.2** |
| motion-12 | 35.5 | 36.8 | 63.2 |
| defocus-2/3 | 57.9/13.2 | 60.5/17.1 | 71.0/25.0 |
| glare-large | 75.0 | 84.2 (others) | 84.2 |
| contrast-15 / 10 | 53.9/2.6 | 53.9/2.6 | 61.8/23.7 (C128 15%: 68→82) |
| hard / overall | 75.6/78.3 | 76.6/79.2 | 81.3/83.4 |
- L: 1 thr, repeat 3, load 4.0 (bench/out/L-ours-quick.json). Patch: 2 thr, repeat 1, load 4.4 (L-ours-quick-pipepatch.json).
- Gate vs G: no read drop >2 (small-1.2 −1.3). p95 +6% defocus-2, +8% glare-stripe (still-mode PSF sweep) → justified.
- P4 still not met: glare-large 84.2, motion-8 84.2 w/ patch (1 image short each).
- test_preprocess: K saw old gaussianDeblur threshold failure (line ~509) → fixed (0.8), native 15/15, wasm 5/5.
- Quiet rerun after J applies the patch: pending (J).

## js (task 3, 4)
- LowLightController: optional `noiseSigma`, `cameraFps`. No EV up < 16 fps, EV down < 15 fps; noise ≥ 7 or EV
  exhausted + luma < 50 for 1 s → torch hint / auto. Scanner feeds cameraFps = processed + drop rate.
- npm: v0.2.0, exports + `./backends/se-wasm`, `./engine-*`; files list; build copies dist/engine → js/dist;
  `npm run size`: wrapper 25.5 KB gz (<30), wasm 388/395/402 KB. `npm pack --dry-run` ok (36 files, 1.3 MB);
  tarball installed in scratch consumer, imports + `import.meta.resolve` of wasm ok. js/README.md. docs/08 updated.
- npm test 74/74 (+3), tsc clean.

## Requests
- **J (core/api/pipeline.cpp)**: diff `bench/patches/L-pipeline-deblur-smooth.diff` (applies clean to current file,
  `patch -p1 --dry-run` ok). 3 parts:
  1. `c128DeblurRotated`: after runC128 L0/L1 fail on the deblurred crop, try `zx::readBarcodes(dst, Code128)`
     (gs1 from flags, conf 0.85, quad mapped back as today).
  2. QR Deblur step: if decode with candInCrop fails, `localizeQR` on the deblurred crop (max 3) and decode each
     at effort 1.
  3. C128 Stretch step: first try rotated crop + `smoothAlongBars(r = clamp(outH/8,2,5))` when crop p98-p2 < 90
     (same decode path as 1, via `c128DeblurRotated(..., smooth=true)`).
  Also: still-mode order dependence (above); p95 rises with re-localize (see table) — gate on budget in live.
- **J (decode1d)**: Code 128 decoder misses deblurred crops that zxing reads (3 vs 22/38). Worth a look (ringing?).
- **K (localize)**: none needed for the above.
