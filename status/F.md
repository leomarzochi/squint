# Agent F: ML localizer (P5.2–P5.4)

Status: **done (v1)**. Python training/QAT/export/integer reference, C++ int8 runtime (scalar + WASM SIMD), and the
bit-exact parity test are in place. Trained on **ml/synth + my fallback generator**. Evaluated on the
`bench/datasets/synth-quick` hold-out, which was never trained on.

## Architecture (`ml/localizer/model.py`, ARCH_V1)
Input 1x120x160 uint8, normalized in-graph as (u8-128)/128. Output stride 8 → 15x20x5 = [none, 1D, 2D] logits, sin2θ, cos2θ.
```
stem conv3x3 s2 1→16 ReLU6                       60x80
dw3x3 s1 + pw 16→24                              60x80
dw3x3 s2 + pw 24→32                              30x40
dw3x3 s1 + pw 32→32 (+res)
dw3x3 s2 + pw 32→64                              15x20
dw3x3 s1 + pw 64→64 (+res)
dw3x3 d2 + pw 64→96
dw3x3 d2 + pw 96→96 (+res)
head pw 96→5 (int32 out)
```
**28.0k params, 13.27 M MAC.** This is below the 60–120k params in the spec. I sized it for the latency target
(≤ 6 ms on A53, ~1–1.5 ms WASM on this Mac): every extra param at stride 8 costs 300 MAC. Recall on the hold-out
is not limited by capacity except for sub-pixel modules (see gaps).

## Data
| set | source | n | use |
|---|---|---|---|
| train_fb_s0..5 | `ml/localizer/fallback_data.py` (segno QR, random Code128-like bars, procedural clutter, stripes/checker/text hard negatives, blur/glare/dark/low-contrast/JPEG) | 60k | stage 1 + 2 |
| train_syn_s0..2 | `ml/synth` v1.0 `random_conditions` (module px widened to 1.6–16 @640), plus 12% `negatives`; rendered 640x480 → 4x box → 160x120 | 30k | stage 2 + QAT |
| val_syn | ml/synth, seed 99, training mix | 1.5k | operating-point tuning only |
| eval_fb | fallback, per condition | 1.8k | eval |
| bench_synth-quick | agent C's bench set (27 buckets, 2052 frames) | 2052 | **hold-out eval only** |

Everything is synthetic (segno BSD-3, procedural backgrounds), so there are no licensing questions. Caches live in `ml/data/` (gitignored).
Labels: a cell's class is set when >30% of it is covered by a code (the cell at the code centre is always positive), cells with 0–30% coverage are ignored, and θ is set on 1D cells.

## Training (seeds fixed; `ml/localizer/run_v1.sh`)
- Stage 1: fp32, fallback data only, 2500 steps × 64, AdamW lr 3e-3, cosine, focal γ=2 + masked L1 on (sin2θ, cos2θ).
- Stage 2: fallback + synth, 1400 steps, lr 1.5e-3, fresh cosine.
- QAT: BN folded, 40 calibration batches, 400 steps lr 4e-4, observers frozen at 50%.
- Compute: about 4.0k optimizer steps (~255k images) at 4–6 torch threads. With an unloaded CPU that is ≈ 50–60 min
  of training plus ≈ 15 min of data generation. Wall time was longer because the machine was overloaded (load 50–130) and the run was paused at the usage limit.

## Quantization / export
- int8 per-channel symmetric weights. Activations are uint8 with zero-point 0 and s = range/255 (range = EMA max, ≤ 6), so ReLU6 is the requant clamp [0,255]. Bias is int32.
- Requant is `clamp((acc*m[c] + 2^(S-1)) >> S, 0, 255)` with an int64 product and one shift S per layer (36–37). Residual add is int32 `(a*ma + b*mb + r) >> S`. The head stays int32 and is dequantized in post-processing.
- `export.py` writes `core/ml/weights_v1.h` (packed arrays plus a layer table, with kDefaultCellThreshold 0.25 and kDefaultMinScore 0.314), `ml/localizer/model_v1.json` (metadata, input norm, layer list, scales) and `model_v1_weights.npz` (canonical int tensors).
- **Weights: 33.1 KB** (int8 weights + int32 bias + multipliers). The header is 48 KB gzipped as source text.
- `reference_infer.py` is pure NumPy and integer-only.

## Recall at ≤ 0.5 FP/frame (fp32 vs int8)
Operating point: cell threshold 0.25. The score threshold is picked on **val_syn** (0.314 for both models) and then applied unchanged.
Matching rule: a GT code is recalled if one candidate covers ≥ 50% of its visible area. A candidate is an FP if < 30% of it lies on a code.

**Hold-out `bench/datasets/synth-quick` (never trained on):**
| condition | GT | recall fp32 | recall int8 | FP/frame fp32 | FP/frame int8 |
|---|---|---|---|---|---|
| clean | 76 | 100.0% | 100.0% | 0.132 | 0.118 |
| blur (motion 2–12 px, defocus 1–3) | 532 | 99.8% | 99.8% | 0.282 | 0.248 |
| glare (small/large/stripe) | 228 | 97.8% | 97.8% | 0.447 | 0.364 |
| dark (0.3/0.15/0.08) | 228 | 99.6% | 99.6% | 0.303 | 0.298 |
| small (module 3/2/1.5/1.2 px @640) | 304 | 82.2% | 82.9% | 0.480 | 0.510 |
| contrast (40–10%) | 304 | 97.0% | 97.7% | 0.342 | 0.336 |
| angle / curved | 304 | 100.0% | 100.0% | ~0.40 | ~0.38 |
| negatives | 0 | – | – | 0.961 | 0.934 |
| **all** | 1976 | **96.5%** | **96.7%** | 0.378 | 0.358 |

Small by bucket (int8): 3 px 98.7%, 2 px 97.4%, 1.5 px 78.9%, 1.2 px 56.6%. Glare-stripe 93.4%, contrast-10% 92.1%.
Fallback eval set (`eval_fb`), int8: clean 99.4, blur 98.5, glare 98.8, dark 99.1, small 94.2, all 98.0% at 0.34 FP/frame.
The full tables, including per bucket and val_syn, are in `ml/runs/v1/final_eval.md` / `.json`. Stage 1 (fallback data only) scored 91.6% on the hold-out, so the synth data mattered.

## C++ runtime (`core/ml/`)
- Kernels: `conv3x3s2c1` (uint8 input, tap-pair `i32x4.dot_i16x8_s`), `dwconv3x3` (s1/s2, d1/d2; two taps byte-interleaved → `dot_i16x8_s`, branch-free interior), `conv1x1` (int8 GEMM, 8 oc × 4 px register blocking, `load16_splat` + `dot_i16x8_s`; uint8 and int32 outputs), `residualAdd`, and requant (`u64x2.extmul` + logical shift on max(acc,0), which is bit-identical to the signed int64 formula and avoids the `i64x2.shr_s` that x86 has to emulate).
- Every kernel has a scalar reference and a SIMD path under `#if defined(__wasm_simd128__)`. Layout is NHWC with channels padded to 8. Three ping-pong buffers live in the caller's scratch (**355 KB**, `localizerScratchBytes()`, any alignment), and there is **no heap allocation** (checked by an operator-new counter in the test).
- API: `runLocalizer(in160x120, scaleToFullX, scaleToFullY, out, maxOut, scratch, bytes)`, which returns a count or -1. There is also `runLocalizerGraph` (int32 head), `localizerPostprocess`, `LocalizerParams`, and `resizeTo160x120` (area average, 16.16 fixed point).
- Post-processing: softmax, cells with p_code > 0.25, 8-connected components, and probability-weighted moments. The 1D axis comes from the mean predicted 2θ, the 2D axis from PCA (axis-aligned when isotropic). Half extent is ½√(12·var+64). The output is a quad TL,TR,BR,BL with p0→p1 as the scan direction, kind, score (mean p_code) and angleRad, all in full-res coordinates.

## Parity
`test_ml`: **24/24 saved frames bit-exact** against reference_infer.py (int32 head), for both the default path and the forced-scalar path, in the native build and in wasm-simd-st under node. The frames are 18 hold-out bench frames plus 6 edge cases (0/255/128/noise/checker/stripes), stored in `core/tests/data/ml/parity_*_v1.*`. Kernel tests check every kernel against naive canonical convolutions (which also verifies the packing) and SIMD against scalar, over stride, dilation, channel and tail shapes.
Both builds pass with no warnings at -Wall -Wextra (`build/F-native`, `build/F-wasm`, `-DSE_MODULES="common;ml"`).

## Timings at 160x120 (CNN + post-processing, `ml_bench`, i7 Mac with system load ~5–7)
| build | median | min |
|---|---|---|
| wasm-simd-st (node 20) | **1.37 ms** | 1.35 ms |
| wasm scalar path | 7.9 ms | 7.5 ms |
| native scalar (clang -O3, no SIMDe) | 7.7 ms | 6.5 ms |

The SIMD profile is about 60% pointwise, 30% depthwise and 10% stem. Cortex-A53 is not measured (owner device pass). Assuming the usual 4–5x gap to this Mac, it would be ≈ 5.5–7 ms, at the edge of the 6 ms budget. If the device misses it, the first lever is dropping the last residual block (−3 M MAC).

## Known gaps / notes
- Codes with modules below 1.5 px at 640x480 (about 0.4 px at 160x120) are only partly found (57–79%). That is a resolution limit; the classic finders or a higher-res tier should cover them.
- The FP rate on synth `negatives` is about 0.93/frame (lookalike clutter). It averages out over the mix, but a negative-heavy real-world scene would see more. A real-frame hold-out (P5 gate) does not exist yet.
- Native builds use the scalar path only. `core/simd/simd.h` (SIMDe mapping) belongs to another module, and I use `<wasm_simd128.h>` directly so `common;ml` builds standalone.
- `resizeTo160x120` duplicates frame ops (`core/frame/frame_ops.h` downsampleTo, agent A). I kept the local copy to stay standalone; the integration (P5.5) can switch to it. Non-4:3 frames are squashed; candidates are still mapped back correctly with the per-axis scales.
- I did not use the shared Arena: the caller passes the scratch, so an arena slice works directly.
- Integration (P5.5: union with the classic finders, cadence) is not done.

## Requests
- Bench CLI owner: add `--ml-only` calling `se::ml::runLocalizer` (scratch from `localizerScratchBytes()`).
- Owner: run `ml_bench.js` on the tier-low devices.
