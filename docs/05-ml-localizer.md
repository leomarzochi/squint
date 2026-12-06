# 05: ML localizer

[← Index](../README.md)

## Purpose
Find candidate code regions **robustly under blur, glare, low light and clutter**, in at most 6 ms on a Cortex-A53, so that the expensive decoding runs only where codes are. The ML does **not** decode. The classic finders (04 §2b–d) stay on as fallback and complement.

## Model
- Input: `1x1x120x160` uint8 grayscale (a 192x144 variant for tier-high), normalized in-graph (zero-point 128).
- Backbone (example; tune in P5):
  ```
  conv3x3 s2 1→16, ReLU6                     (60x80)
  dw3x3 s1 + pw 16→24, ReLU6
  dw3x3 s2 + pw 24→32, ReLU6                 (30x40)
  dw3x3 s1 + pw 32→32, ReLU6 (+residual)
  dw3x3 s2 + pw 32→48, ReLU6                 (15x20)  ← stride 8
  dw3x3 dilation2 + pw 48→48, ReLU6 (+res)   (context for large codes)
  head pw 48→5: [none, 1D, 2D] logits + [sin2θ, cos2θ]
  ```
- Around 60–120k params, about 25–40 MMAC, int8 per-channel weights and int8 activations, with int32 accumulators.

## Training data (`ml/synth/`)
- **Synthetic** (bulk, about 200k images): render codes with zxing-cpp's writer or bwip-js across all target symbologies, random content and sizes. Warp them with a perspective plus a mild cylinder curve. Composite them onto background crops from permissively licensed sets (check the licenses: e.g. OpenImages CC-BY subsets).
- **Augmentations** (one or more per image, by probability):
  - linear motion blur (L 0–15 px, any angle); defocus (σ 0–3)
  - specular glare: elliptical saturated blobs with a soft falloff, and stripe reflections
  - low light: scale intensity by 0.05–0.4, add Poisson shot noise plus Gaussian read noise, then gamma and 8-bit quantization (camera-like)
  - low contrast (print contrast 10–40%), uneven illumination gradients, JPEG q 30–90
  - scale: code area 0.1%–40% of the frame; 1D bar width down to 0.7 px at 160x120
- **Real:** at least 2k frames recorded with the demo's "record" mode on the 3 benchmark phones, labeled with quads (a semi-automatic tool: decode with the full-res pipeline plus manual fixes).
- Hold-out: the real clips from 07 are **never** used for training.

## Labels and loss
- For each grid cell: the class from the fraction of the cell inside the code quad (above 30% → that class). Orientation is set for 1D cells only.
- Loss: focal loss (γ = 2) on the class, plus L1 on (sin2θ, cos2θ) masked to 1D cells.

## Training pipeline (`ml/`)
1. `train.py`: PyTorch fp32, AdamW, cosine schedule, about 60 epochs.
2. `qat.py`: quantization-aware fine-tune, per-channel symmetric weights and asymmetric activations, 10 epochs.
3. `export.py`: fold the BN, write `core/ml/weights_v{N}.h` (int8 arrays plus int32 bias, with requant multipliers/shifts as fixed-point) and `model_v{N}.json` (metadata).
4. `reference_infer.py`: a NumPy integer-exact reference. The C++ output must match it **bit-exactly**, with ≤ 1 LSB tolerance after the head.

Metrics to report: recall of code regions at a fixed false-positive rate per bucket (blur/glare/dark/small), plus latency.

## Inference runtime (`core/ml/`)
- Kernels (each with a scalar reference and tests):
  - `conv3x3_s2_c1` (first layer, uint8 input)
  - `dwconv3x3` (s1/s2, dilation 1/2)
  - `conv1x1` int8 GEMM: pack the weights to 16-channel blocks, use `i16x8.extmul` + `i32x4.dot_i16x8_s`
  - requantize (fixed-point multiply + shift + clamp), ReLU6 fused into the requant clamp, residual add
- Layout: NHWC, channels padded to a multiple of 8. Use tiling so that one row band fits in about 32 KB.
- The arena holds the activations: ping-pong buffers, preallocated, and no allocation at inference time.
- Target on tier-low WASM SIMD: **≤ 6 ms** at 160x120. Measure it in `bench/cli --ml-only`.

## Integration
- The localizer runs every frame when tracks are not covering the scene, and every 3rd frame otherwise. The cadence is configurable.
- Fusion with the classic finders: the union of candidates, deduped by IoU. The ML score is used for ranking. QR finder evidence boosts 2D candidates.
- An optional WebGPU backend (P6+) uses the same weights format.
