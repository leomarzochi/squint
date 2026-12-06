# status/D: 1D localizer + grayscale Code 128 reader (P3.2, P3.7, 1D part of P4.4)

The deliverables work. Native and `wasm-simd-st` builds have no warnings at `-Wall -Wextra`, and ctest passes on
both (3/3, WASM under node).

## Results
- **Read rates:** the reader ties or beats zxing on every condition of my generator (n=100 each). It beats
  zxing on every Code128 bucket of agent C's synth-quick except three, where it trails by 2–8 points (see below).
- **False reads:**
  - 0 on 2000 random negatives.
  - 0 on 76 synth-quick negatives.
  - 0 wrong reads on the ~4400 generated positives (2200 images, each read through the GT candidate and through
    the localizer).
  - 0 wrong reads on 988 synth-quick Code128 images.
- **Timings:** the localizer takes 0.67 ms at 640x360 native, and a clean decode 0.08 ms. A level-0 decode that
  fails on a hard frame costs 0.9–2 ms, about 2–3x over the on-phone budget (see "Known gaps").

## API
```cpp
// core/localize/linear1d.h
size_t localizeLinearScratchBytes(int w, int h);                 // 158 KB @640x360, 52 KB @320x180
int localizeLinear(const ImageView& small, float scaleToFull, float noiseSigma, Candidate* out, int maxOut,
                   uint8_t* scratch, size_t scratchBytes, const LinearLocalizerParams* params = nullptr);
// returns the count (sorted by score), -1 if the scratch is too small. Quads in full res (box-downsample mapping).

// core/decode1d/code128.h
struct Code128Options { int numScanlines=10, beamWidth=8, rowsPerLine=5, level=0, templateLines=3;
  float blurSigmaPx=0, noiseSigma=0, marginFrac=0.25, quietZoneModules=5;
  bool allowMerged, midLevelEdges, tryBothDirections, stitch, gs1Prefix /*"]C1"*/ = true;
  bool (*timeUp)(void*)=nullptr; void* timeUpCtx=nullptr; };
size_t decodeCode128ScratchBytes(const Code128Options&);        // 266 KB with defaults
DecodeResult decodeCode128(const ImageView& frame, const Candidate& c, const Code128Options& opt,
                           const uint8_t* glareMask /*nullable, frame geometry+stride*/,
                           uint8_t* scratch, size_t scratchBytes, Code128Info* info = nullptr);
```
- **Levels.** Each one is one cascade step, so the scheduler calls 0, then 1:
  - **0 = edge stage, one smoothing scale.** Scanlines (each a mean of 5 rows) are sampled bilinearly straight
    from the full-res frame. A DoG gives extrema above a noise-adaptive threshold, with parabolic sub-pixel
    refinement. Each edge is then moved to its local mid-level crossing, which removes the blur bias on narrow
    elements. Then a beam over symbols scored by e2e distances, with merged-narrow-element hypotheses, both
    directions, start- and stop-anchored passes, and per-position vote stitching. The glare mask is advisory:
    lines that touch glare are decoded with the masked spans skipped and again with the mask ignored.
  - **1 = model-based blur stage.** The profile is fitted as `a + c·(bars ⊗ Gauss ⊗ box)`: extent, N and start
    code first, then the kernel and edge shifts, then a least-squares fit of every symbol against all 103
    candidates.
  - **2 = both, with two smoothing scales.**
- **Status values:** Ok, NotFound, ChecksumFailed, OutOfBudget (`timeUp`), InvalidArgument, OutOfMemory.
- **`Code128Info`:** gs1, readerInit, strict, stitched, acceptPath, linesFull, codes[].
- **Text:** code sets A/B/C, SHIFT, FNC4 (Latin-1 is output as UTF-8), FNC1. For GS1 the text is prefixed with
  "]C1" and later FNC1s become GS; `gs1Prefix=false` drops the prefix.
- **False-read policy:**
  - Only the cheapest completion of a pass may be accepted. The checksum verifies it and never picks among
    alternatives; this was the source of every wrong read seen during development.
  - A single-line read must be strict (every e2e within 0.35 module, no merges or alternatives).
  - Soft reads need both edge estimators to agree (their blur biases have opposite signs), or ≥ 2 lines with
    per-symbol margins ≥ 0.8.
  - Stitching needs ≥ 2 lines per position and a 2x vote margin.
  - Model-based reads need ≥ 2 agreeing lines with residual margins ≥ 25 noise variances.

## Read rates on my generator (1280x720, n=100 per condition, cascade 0→1)
Generator: `core/decode1d/tests/code128_gen.cpp`. It renders analytically with 3x3 supersampling and blurs the
1D profile with a Gaussian (defocus) or a box (motion along the scan), plus noise, shading and glare. Payloads
are 6–16 chars, angle ±5° unless fixed, and module 2 px unless noted (3 px for the blur rows).
- **GT-cand:** decoder with the true quad.
- **e2e:** 2x box downsample → `localizeLinear` → top-4 candidates → decoder.
- **zxing:** `ReadBarcodes` on the full frame (Code128 only, tryHarder + tryRotate).
- **wrong:** decoded with the wrong text (GT and e2e together).
- **\*** marks a hard condition.

| condition | GT-cand | e2e | zxing | wrong | dec ms (avg) |
|---|---|---|---|---|---|
| clean | 100% | 100% | 100% | 0 | 0.09 |
| module 1.2 px * | 100% | 94% | 3% | 0 | 2.2 |
| module 1.5 px * | 100% | 99% | 98% | 0 | 0.11 |
| module 2 / 3 px | 100% / 100% | 100% / 100% | 100% / 100% | 0 | 0.1 |
| motion 2 px * | 100% | 100% | 100% | 0 | 0.11 |
| motion 4 px * | 100% | 100% | 100% | 0 | 0.9 |
| motion 6 px * | 87% | 100% | 1% | 0 | 5.2 |
| motion 8 px * | 89% | 99% | 0% | 0 | 4.6 |
| defocus σ1 * | 100% | 100% | 100% | 0 | 0.13 |
| defocus σ2 * | 100% | 100% | 19% | 0 | 4.9 |
| defocus σ3 * | 88% | 100% | 0% | 0 | 6.8 |
| contrast 10% (+noise 2) * | 100% | 100% | 60% | 0 | 0.08 |
| contrast 20% / 40% * | 100% / 100% | 100% / 100% | 100% / 100% | 0 | 0.1 |
| dark (paper 45, ink 20) + noise 5 * | 100% | 100% | 0% | 0 | 0.14 |
| glare blob, 20% of code area * | 99% | 98% | 50% | 0 | 0.75 |
| angle 0 / 90 / 180 | 100% | 100% | 100% | 0 | 0.1 |
| angle 30 * | 100% | 99% | 0% | 0 | 0.12 |
| angle 60 * | 100% | 100% | 0% | 0 | 0.13 |

Notes on the table:
- **Ties:** the tied hard conditions (motion 2/4, defocus 1, contrast 20/40, module 1.5) are all at 100% vs
  ≥ 98%, so they cannot be beaten.
- **GT lower than e2e on blur:** the localizer's quad includes the label margin. Some blur GT-candidate failures
  are the model stage's extent search with an exact module estimate (the search bounds are tuned for the
  localizer's high estimates).
- **Glare:** a round saturated blob (diameter ≈ bar height, random ±30% vertical offset) with a halo. The mask
  is Y ≥ 245 dilated by 2 px (computed in the test, because preprocess/glare belongs to another agent).

## Agent C's synth-quick, Code128 entries (640x480, 38 per bucket)
- **Driver:** `core/decode1d/tests/synth_to_pgm.py` converts the PNGs to PGM, then `bench_decode1d synth list.tsv`
  runs the decoder.
- **Baseline:** the zxing column is agent C's zxing-vanilla Code128 baseline from status/C.md.
- **Text comparison:** "]C1" and GS are stripped on both sides.

| bucket | GT-cand | e2e | zxing (C baseline) |
|---|---|---|---|
| clean | 100% | 100% | 100% |
| blur-motion 2 / 5 / 8 / 12 px | 100 / 79 / 58 / 37% | 100 / 79 / 55 / 37% | 100 / 71 / 47 / 21% |
| blur-defocus 1 / 2 / 3 | 100 / 37 / 13% | 100 / 45 / 13% | 100 / 10.5 / 2.6% |
| glare small / large / stripe | 100 / 95 / 87% | **95** / 97 / 79% | 100 / 68 / 18% |
| contrast 40 / 25 / 15 / 10% | 100 / 100 / 76 / 16% | 95 / 97 / 63 / 0% | 2.6 / 2.6 / 0 / 0% |
| dark 0.3 / 0.15 / 0.08 | 100 / 100 / 100% | 100 / 100 / 100% | 100 / 79 / 5.3% |
| small-module 3 / 2 / 1.5 / 1.2 px | **97** / 100 / 92 / 39% | **95** / **89** / 53 / 29% | 97.4 / 97.4 / 42 / 2.6% |
| angle 0 / 30 / 60 | 100 / 97 / 97% | 100 / 100 / 95% | 100 / 0 / 0% |
| curved | 100% | 100% | 97.4% |
| **all 988 Code128** | **81.6%** | **77.5%** | **48.7%** (mean over the 26 equal-size buckets) |
| wrong reads / negatives (76) false | 0 / 0 | 0 / 0 | 0 |

The bold cells are where I trail zxing: glare-small e2e, small-module-3px (by one image) and small-module-2px
e2e. These are localizer misses on the 320x240 downsample of the 640x480 frames, so a 1/2 downsample is too
coarse for these frame sizes.

## False reads (`bench_decode1d neg 2000`, cascade 0→1, final binary)
| negatives (1280x720) | n | false e2e (localizer + reader) | false forced (reader on the pattern's quad) | zxing false |
|---|---|---|---|---|
| noise fields / blobs | 500 | 0 | - | 0 |
| text-like strokes | 500 | 0 | - | 0 |
| random bar patterns with quiet zones, blur, noise | 500 | 0 | 0 | 0 |
| gratings / periodic stripes | 500 | 0 | 0 | 0 |

There were 1.49 candidates per negative frame.

## Timings (Intel i7 Mac, min of 2 runs, load average 2–4)
| | native | wasm-simd-st (node) |
|---|---|---|
| localizeLinear 320x180 | 0.21 ms | 0.29 ms |
| localizeLinear 640x360 | 0.67 ms | 0.63 ms |
| decode, clean candidate, level 0 | 0.08 ms | 0.14 ms |
| decode, defocus σ2 (fails at level 0) | 2.0 ms | 2.5 ms |
| decode, defocus σ2, level 1 (reads) | 2.9 ms | 3.6 ms |
| decode, glare (reads at level 0) | 0.9 ms | 1.3 ms |
| decode, glare at level 1 (fails, wasted) | 7.1 ms | 8.3 ms |
| decode, negative candidate, levels 0+1 | 7.3 ms | 11.2 ms |

Against the targets (on-phone ≈ 4–6x these numbers):
- **Localizer:** about 1.2–1.7 ms on-phone at 320x180 and 2.5–4 ms at 640x360. At 640x360 that is borderline
  against ≤ 3 ms.
- **Decode, level 0:** a successful read is well under 3 ms on-phone. A level-0 attempt that fails on a hard
  frame (0.9–2 ms native) is about 2–3x over budget. Mitigations: `numScanlines` (8 lines cuts ~20%), `timeUp`,
  and the early exit after 4 lines with no anchor.
- **Decode, level 1:** 3–7 ms native, which exceeds one ≤ 3 ms cascade step. It needs to be split or sped up.

**SIMD:** the Sobel/tensor cell kernel and the DoG filter have `__wasm_simd128__` paths and bit-exact scalar
references. The parity tests (`cell tensors SIMD/scalar parity`, `DoG filter SIMD/scalar parity`) pass under node.

## Tests (`ctest`: test_localize, test_decode1d)
- **Encoder and text:** the encoder round trip, GS1 "]C1" handling, SHIFT and code set A control characters.
- **Parity:** both SIMD kernels, as above.
- **Errors and deadline:** `timeUp` → OutOfBudget, too-small scratch → OutOfMemory or -1.
- **Localizer:** angle, extent and center on rotated codes and on fixtures.
- **Fixtures:** 10 decoder fixtures in `core/tests/data/decode1d/`: clean, defocus σ2, motion 6, glare, angle 30,
  dark + noise, 1.2 px, 10% contrast, 180° and a negative. Each is checked with the GT candidate and end to end.
  There are 2 localizer fixtures in `core/tests/data/localize/`. Regenerate them all with `bench_decode1d fixtures`.
- **Regression:** a quick read-rate check on 8 hard conditions (no wrong reads, minimum rates) and 200 negatives
  (0 false).
- **Bench commands:** `bench_decode1d rates [n] [zx] [filter] [level] | neg [n] | timing | synth list.tsv |
  locdiag | one | fx | loop`.

## Known gaps
1. **Level-1 cost:** 3–7 ms native per candidate, and it runs even when glare made level 0 fail, where it is
   wasted. The scheduler should skip level 1 when the frame is sharp, or it should be split into steps (extent
   search, then symbols).
2. **Failing level-0 cost** on hard frames: see the timings.
3. **Low contrast ≤ 15% on synth-quick:** the e2e rate (0–63%) is limited by the localizer's energy gates, and the
   GT rate at 10% (16%) by the edge stage under noise. CLAHE / stretch from agent B's preprocess would help.
4. **Heavy blur on synth-quick** (defocus 3, motion 12): 13–37%. Their codes are smaller relative to the blur than
   mine. The model stage needs a wider kernel grid, and a deblur would help (P4.7).
5. **Small modules (≤ 2 px) on 640x480 frames:** localizer misses. Run the localizer on the full frame, or use a
   finer block grid, when frames are small.
6. **Untested features:** the generator has no perspective, curvature (synth "curved" passes) or inverted codes.
   Inverted (light-on-dark) codes are not supported.
7. **Static state:** the kernel cache uses `static thread_local` arrays (128 KB) and function-local static tables.
   There is no heap use per call, but this was not verified with agent A's malloc counter (I don't depend on
   core/mem).

## Requests / dedupe notes
- **Duplicated helpers for later dedupe:**
  - in the tests: 2x box downsample, Immerkaer noise and the glare mask (`tests/harness.cpp`), duplicating
    core/frame and core/preprocess;
  - in the localizer: Sobel and bilinear sampling;
  - in the decoder: bilinear sampling.
  Moving the SIMD code to `core/simd/simd.h` (agent A) would be the next step.
- **types.h:** no change needed. A `DecodeResult` flag for GS1 / symbology identifier would be nicer than the "]C1"
  text prefix (currently in `Code128Info`).
- **Scheduler (agent E):** call level 0, then level 1. Pass `FrameStats.noiseSigma` (full-res) as
  `opt.noiseSigma`, and `timeUp` from `Scheduler::timeLeft()`.
- **Bench / CLI (agent C):** zxing `text()` with control characters seems to differ from the manifest text in my
  harness (clean 82% locally vs 100% in C's run). C's escaping is the reference.
