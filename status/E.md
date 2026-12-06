# Agent E (2D: QR) — status

Scope done: **P3.3** finder localizer, **P3.8** grid fit + soft sampling, **P4.3** zxing patch, the 2D parts of
**P4.4** (glare erasures) and **P4.5** (multi-frame fusion). Everything lives in `core/decode2d/` (see its README).
No commits were made.

Build and test (my own dirs):
```sh
cmake --preset native-release -B build/E-native -DSE_MODULES="common;decode2d" && cmake --build build/E-native -j4
ctest --test-dir build/E-native                 # test_common + test_decode2d: 9 cases, 168 assertions, pass
cmake --preset wasm-simd-st -B build/E-wasm -DSE_MODULES="common;decode2d" && cmake --build build/E-wasm -j4
ctest --test-dir build/E-wasm                   # same tests under node (simd-st): pass; 0 warnings at -Wall -Wextra
build/E-native/core/decode2d/qr_bench [--n 100] [--neg 2000] [--no-perf|--perf-only] [--cond substr] [--list file.tsv]
```

## API
```cpp
// qr_finder.h  (P3.3)
size_t localizeQRScratchBytes(int w, int h);            // ~1.2 MB at 640x360
int    localizeQR(const se::ImageView& img, float scaleToFull, se::Candidate* out, int maxOut,
                  uint8_t* scratch, size_t scratchBytes);  // Matrix2D, full-res quad TL,TR,BR,BL, moduleEstimatePx
bool   qr::findFinderNear(img, px, py, moduleEst, radiusMod, qr::FinderHit*);   // local refine (used by decodeQR)
int    qr::timingRunDim(img, a, b, mA, mB, dimEst, float* score);              // dim from timing-pattern runs

// qr_sampler.h  (P3.8)
bool sampleQrGrid(frame, const QrFinderTriple&, int version, const QrSampleParams&, scratch, bytes, QrGrid*);
//   QrSampleParams: effort, glareMask, autoGlare, footprint (0.5 module), sharpen (module-grid deblur), brShiftU/V
//   QrGrid: H (module->pixel), soft int8[dim*dim] (>0 dark, s*127), erased[dim*dim], contrast, alignFound, timing*

// qr_decode.h
struct QrOptions { int effort; bool (*timeUp)(void*); void* timeUpCtx; int minSlack = 3; bool autoGlare = true; };
size_t decodeQRScratchBytes(int maxVersion = 40);       // ~0.4 MB for v40
se::DecodeResult decodeQR(const se::ImageView& frame, const se::Candidate& c, const QrOptions& opt,
                          const uint8_t* glareMask /* same layout as frame, or null */,
                          uint8_t* scratch, size_t scratchBytes, QrSoftCodewords* softOut = nullptr);
struct QrSoftCodewords { version, ecLevel, mask, mirrored, numCodewords, formatQuality, quad,
                         int8 bits[1085*8] /* per codeword bit, unmasked, >0 = 1 */, uint8 erased[1085]; };
class QrFusionAccumulator { void reset(); bool add(const QrSoftCodewords&); DecodeResult tryDecode(const QrOptions&) const;
                            int frames() const; };   // keyed by version+EC+mask, v <= 20, ~26 KB, no heap
Status qr::decodeCodewords(version, ecLevel, mirrored, raw, conf, forcedErased, opt, DecodeResult*, int* ecUsed);
```
Effort levels: **0** = one orientation (two when only 2 finders), version from timing-pattern run count +
finder geometry + version info (v≥7), hard RS then erasure retries. **1** = + version ±1, wider BR alignment search,
BR-anchor search for codes without an alignment pattern (v1), re-sampling variants (footprint 0.3; module-grid
deblur β 0.8 / 1.6). **2** = + all 4 quad rotations and a wider finder search (for ML-localizer quads).
`timeUp` is checked between attempts (returns `Status::OutOfBudget`).

Decode path: finder refinement at the quad corners → orientation hypotheses → per version: grid fit (3 finders,
perspective guess from per-finder module sizes, NCC alignment search; all alignment patterns + LS homography + IDW
residual field for v≥7; timing per-row/column offsets) → 3x3 bilinear 0.5-module footprint → 7x7-module
light/dark class threshold → soft format decode on the grid **and its transpose** (mirror) → version info →
codewords through the placement map (conf = weakest bit) → per block: hard RS (zxing acceptance) → glare erasures →
least-confident codewords as erasures in 3 steps, **accepted only if 2e+E ≤ n−k−minSlack (3)** → zxing bit stream.

## Read rate vs zxing (QR only), synthetic, 640x360 frames
`qr_bench --n 100 --neg 2000`, random v1–6 (+ random EC/mask/rotation/position/clutter), seeded. zxing =
`ReadBarcodes` with `formats=QRCode, tryHarder=true` on the same image. Ours = `localizeQR` on the full frame
(scale 1) then `decodeQR` on up to 6 candidates; L1 is run only where L0 failed. Glare buckets get a mask
(Y ≥ 245 dilated 2 px); all others get none (auto-glare on).

| condition | N | zxing | ours L0 | ours L1 | wrong (zx/ours) |
|---|---|---|---|---|---|
| clean (4 px) | 100 | 100.0% | 100.0% | 100.0% | 0 / 0 |
| module 3 px | 100 | 100.0% | 100.0% | 100.0% | 0 / 0 |
| module 2 px | 100 | 96.0% | 94.0% | 95.0% | 0 / 0 |
| module 1.5 px | 100 | 65.0% | 56.0% | 58.0% | 0 / 0 |
| perspective (tilt 0.3) | 100 | 80.0% | 76.0% | **82.0%** | 0 / 0 |
| motion blur 2 px | 100 | 100.0% | 100.0% | 100.0% | 0 / 0 |
| motion blur 4 px | 100 | 100.0% | 100.0% | 100.0% | 0 / 0 |
| motion blur 6 px | 100 | 75.0% | 93.0% | **93.0%** | 0 / 0 |
| motion blur 8 px | 100 | 3.0% | 21.0% | **33.0%** | 0 / 0 |
| motion blur 8 px, 6 px modules | 100 | 100.0% | 100.0% | 100.0% | 0 / 0 |
| defocus σ 1 | 100 | 100.0% | 100.0% | 100.0% | 0 / 0 |
| defocus σ 2 | 100 | 98.0% | 100.0% | 100.0% | 0 / 0 |
| defocus σ 3 | 100 | 57.0% | 31.0% | **86.0%** | 0 / 0 |
| contrast 40% | 100 | 100.0% | 100.0% | 100.0% | 0 / 0 |
| contrast 25% | 100 | 100.0% | 100.0% | 100.0% | 0 / 0 |
| contrast 15% | 100 | 96.0% | 100.0% | **100.0%** | 0 / 0 |
| contrast 10% | 100 | 85.0% | 100.0% | **100.0%** | 0 / 0 |
| dark + noise (×0.18, photon + read noise) | 100 | 86.0% | 100.0% | **100.0%** | 0 / 0 |
| glare over a finder | 100 | 0.0% | 92.0% | **92.0%** | 0 / 0 |
| glare over 15% of the data area | 100 | 4.0% | 39.0% | **39.0%** | 0 / 0 |
| mild curvature (R = 25 modules) | 100 | 69.0% | 87.0% | **87.0%** | 0 / 0 |
| blur 4 px + contrast 25% | 100 | 99.0% | 100.0% | 100.0% | 0 / 0 |
| **hard buckets (all 17)** | 1700 | **71.4%** | | **86.2%** | 0 / 0 |

We beat zxing on every hard bucket except **1.5 px modules** (58 vs 65) and **2 px** (95 vs 96, 1 image).
"Glare over 15% of data" is near the single-frame capacity limit by construction (the saturated core + shoulder +
mask dilation touches ~25–50% of the codewords; only Q/H codes can recover): this is what fusion is for.

### Agent C's bench set (bench/datasets/synth-quick, QR entries only, 640x480 PNG → PGM, same harness)
| bucket | N | zxing | ours | | bucket | N | zxing | ours |
|---|---|---|---|---|---|---|---|---|
| clean | 38 | 100.0 | 97.4 | | contrast-40% | 38 | 100.0 | 94.7 |
| angle-0 | 38 | 100.0 | 94.7 | | contrast-25% | 38 | 36.8 | **92.1** |
| angle-30 | 38 | 100.0 | 97.4 | | contrast-15% | 38 | 0.0 | **47.4** |
| angle-60 | 38 | 100.0 | 97.4 | | contrast-10% | 38 | 0.0 | 0.0 |
| blur-defocus-1 | 38 | 100.0 | 97.4 | | dark-0.3 | 38 | 100.0 | 94.7 |
| blur-defocus-2 | 38 | 34.2 | **63.2** | | dark-0.15 | 38 | 100.0 | 100.0 |
| blur-defocus-3 | 38 | 0.0 | **7.9** | | dark-0.08 | 38 | 84.2 | **100.0** |
| blur-motion-2px | 38 | 100.0 | 100.0 | | glare-small | 38 | 78.9 | **89.5** |
| blur-motion-5px | 38 | 92.1 | **94.7** | | glare-large | 38 | 21.1 | **55.3** |
| blur-motion-8px | 38 | 26.3 | **36.8** | | glare-stripe | 38 | 10.5 | **47.4** |
| blur-motion-12px | 38 | 0.0 | **5.3** | | small-module-1.2px | 38 | 0.0 | 0.0 |
| curved | 38 | 97.4 | **100.0** | | small-module-1.5px | 38 | 7.9 | **65.8** |
| small-module-3px | 38 | 100.0 | 100.0 | | small-module-2px | 38 | 89.5 | **97.4** |
| negatives | 76 | 0 false | 0 false | | **hard (C's definition)** | 874 | **55.6** | **68.9** |

The zxing column is identical to the `QR %` column of agent C's zxing-vanilla baseline in status/C.md
(bench/report/baselines/zxing-vanilla-quick.json), so the comparison is against the official scoreboard.
C's baseline QR hard aggregate is not listed separately; on the same 874 hard QR images zxing gets 55.6%, ours 68.9%.
Zero wrong reads for both engines. Ours loses 1–2 images on several easy buckets (clean, angle-*, contrast-40,
dark-0.3): see gaps. (On this set the glare mask is computed from the image for every bucket; the decoder now
ignores mask hits whose 3x3-module neighbourhood still contains clearly dark modules, i.e. overexposed paper.)

## False reads
- **2000 negatives** (`qr_bench --neg 2000`, 6 types: clutter, rotated grids/checkerboards, random binary module
  fields, **fake QRs with real finders + timing and random data/format bits**, text strokes, real QRs with 35% of
  the modules flipped): **0 wrong-content results** (zxing 0). Neither engine read any of the 333 flipped QRs.
- **0 wrong results on all 2200 positive images** above and on agent C's 1064 QR/negative images.
- Safety measures: erasure retries need 3 spare parity symbols (`minSlack`), the format needs ≤6 bit errors over
  both copies (a single 15-bit copy is trusted only if the other is erased), triples need two agreeing timing
  patterns. RS test: 4000 beyond-capacity blocks, 0 silent miscorrections at slack ≥ 3.

## Multi-frame fusion (P4.5)
`test_decode2d` "multi-frame fusion decodes when no single glared frame does": v5-L (26 EC / 134 codewords),
5 px modules, the same scene rendered 3 times with an 18%-area saturating glare blob at a different spot each
time (module coords (11,27), (27,11), (27,27): no module is glared in all 3). Each frame alone: `decodeQR`
(effort 1, with glare mask) fails and zxing reads nothing. `QrFusionAccumulator::add` ×3 → `tryDecode()` returns
the correct text. Fusion sums per-bit soft values of non-erased codewords; codewords never seen clean become erasures.

## Timings (`qr_bench --perf-only`; 30 scenes per version, 640x360, v1–6 at 4 px modules, v7–10 at 3 px)
The machine was shared with agents A and D: **load average 6–10 on 8 threads** during every measurement below,
so these are upper bounds (earlier numbers taken at load ~9–10 were about 1.5x higher for the same code).

| version | localizeQR native (ms) | localizeQR WASM simd-st/node (ms) | decodeQR L0 native (ms) | decodeQR L0 WASM (ms) |
|---|---|---|---|---|
| v1 | 2.12 | 3.56 | 0.23 | 0.34 |
| v2 | 2.17 | 3.30 | 0.38 | 0.46 |
| v3 | 2.28 | 3.13 | 0.50 | 0.55 |
| v4 | 2.33 | 3.04 | 0.62 | 0.65 |
| v5 | 2.16 | 2.87 | 0.76 | 0.78 |
| v6 | 2.24 | 3.03 | 0.90 | 0.93 |
| v7 | 2.32 | 3.16 | 1.20 | 1.32 |
| v8 | 2.30 | 3.06 | 1.40 | 1.49 |
| v9 | 2.15 | 3.04 | 1.53 | 1.69 |
| v10 | 2.13 | 3.15 | 1.66 | 1.93 |
| mean | **2.22** | **3.13** | | |

Against the on-phone targets (≈4–6x this Mac): the **finder (2.2 ms native → ~9–13 ms on phone) misses the 3 ms
target by ~4x**; **decode at L0 meets ≤4 ms for v1–v4** (0.2–0.6 ms native) and is borderline above v5 (1.7 ms at
v10). Note that localizeQR here runs on the 640x360 *full* frame at pyramid levels 1 and 1/2; the plan's 1/2
downsample of 720p is the same size. Profile: binarize (integral + block ranges + 15x15 compare) ~45%, row scan +
cross-checks ~45%, triple timing checks ~10%. No SIMD kernels yet (scalar, autovectorised only).

## zxing patches (third_party/PATCHES.md, row E-1)
- `QRDecoder.h/.cpp`: `QRCode::DecodeBitStreamModel2(dataBytes, version, ecLevel, mirrored)` (public wrapper of
  the file-static `DecodeBitStream`) and `QRCode::DecodeWithErasures(BitMatrix, erasureFlags, n, &ecUsed)`.
  Guarded by `#ifndef ZXING_SE_NO_PATCHES` + `[web-scan-engine patch E-1]` markers, ~85 added lines.
- **RS with known erasures needed no patch**: v3.2.0's librscpp `decode()` already does the erasure locator +
  Forney (2e + E ≤ n−k). Verified at the capacity boundary in `tests/test_rs.cpp` (8 block shapes up to 153/123,
  E from 0 to n−k−2 with the maximal number of errors, 40 random trials each: all exact) and through the
  BitMatrix entry point (`DecodeWithErasures` decodes v2/v5/v7-M with n−k−3 erased+corrupted codewords per block;
  the same damage without flags fails).
- zxing allocates in our path: `ReedSolomonDecode` (librscpp `std::vector`s per block) and the bit-stream decoder
  (`ByteArray`, `Content`, `std::string`). Everything in `core/decode2d` itself is allocation-free (caller scratch,
  fixed arrays).

## Known gaps / next steps
1. **Finder speed** ~4x over the phone budget: SIMD binarize (row-wise integral deltas, the compare is trivially
   vectorisable), run-length extraction with SIMD transition masks, and skipping flat 8x8 blocks in the scan.
2. **Small modules (1.2–1.5 px)**: finder recall is the limit (cross-check runs of 1–2 px). Options: run the
   finder on a 2x bicubic upsample of an ML/structure-tensor ROI (docs/04 §3, agent P3.5's crop), or a
   correlation-based finder for tiny codes.
3. A few single-image losses on easy buckets (C's clean/angle-0/contrast-40/dark-0.3, ~1–2 of 38 each): mostly
   finder-centre bias on rotated finders and v1 codes without an alignment pattern; worth a dump-and-look pass.
4. Perspective of v1 codes (no alignment pattern) is only constrained by finder module sizes + BR-anchor search.
5. Stack: the deepest decode path uses ~45 KB of stack (`searchAlign` patch 15 KB + score 7 KB, timing profiles
   ~10 KB). It passes under Emscripten's 64 KB default (a 16 KB larger variant overflowed, so the margin is small);
   with the planned `STACK_SIZE=1MB` it is fine. Moving these buffers to scratch is a cheap follow-up.
6. Decode cost grows with version (7x7 threshold neighbourhood is O(49·dim²) and IDW is O(controls·dim²)):
   integral-image versions would make v10 ~2x faster.
7. "p" misdecode-protection codewords of v1–v3 (ISO 18004 Table 9) are not subtracted from the erasure capacity;
   `minSlack = 3` covers them in practice.
8. Fusion only handles v ≤ 20 (fixed 26 KB accumulator); key mismatch replaces the accumulator only while it
   holds ≤ 1 frame.
9. Version info is decoded softly but only used to pick the version; the module-size based estimate can still be
   off by >1 for v ≥ 7 when the timing count fails (then effort 1's ±1 search is needed).

## Test data
`core/tests/data/decode2d/`: 22 golden 640x360 PGMs (one per bench condition, generated by
`QRFIXTURES=<dir> qr_bench`, kept only if we decode them) + `expected.tsv` (file, glare-mask flag, hex text,
condition); test "golden fixed images" requires all of them to decode to the exact text (native and WASM).
Synthetic sets are rendered by the test encoder (`tests/qr_synth.cpp`, byte mode v1–40, verified against zxing
for v1–12 × all EC levels) instead of copying zxing's sample photos.

## Helpers duplicated locally (dedupe later)
Integral image + 8x8 block min/max + dilation (qr_finder.cpp), bilinear sampler and homography/DLT
(qr_geom.h), Y ≥ 245 glare mask (tests only, qr_synth.cpp).

## Requests
- **Agent A / root CMake**: my zxing bridge TUs (`qr_zxing_bridge.cpp`, `tests/zx_ref.cpp`) use
  `${SE_ZXING_EH_FLAGS} -fcxx-exceptions` in WASM (same as core/api). Please keep that variable stable.
- **Preprocess owner (glare)**: a glare mask that excludes overexposed-but-structured paper would save the decoder's
  neighbourhood check; the decoder currently tolerates masks that flag white paper.
- **Coordinator / track owner**: wave-2 integration should keep one `QrFusionAccumulator` per track and pass
  `decodeQR(..., &soft)` results into it each frame; call `tryDecode()` when single-frame decode fails.
- No changes to `core/common/types.h` were needed.
