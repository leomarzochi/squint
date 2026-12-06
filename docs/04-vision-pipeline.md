# 04: Vision pipeline

[← Index](../README.md)

This doc carries the read-rate work. Every technique lists its inputs, its cost target on tier-low, and when it is triggered.

## 1. Frame stats (`preprocess/stats`): ≤ 1 ms
On a 1/4 downsample (320x180):
- `meanLuma`, the p2/p50/p98 percentiles (from a 256-bin histogram)
- `noiseSigma` = 1.4826 · median(|Laplacian|) (Immerkær-style estimate)
- `saturatedRatio` = fraction with Y ≥ 245
- `sharpness` = variance of the Laplacian

These values select the cascade entry point and the parameters (§7).

## 2. Localization (`localize/`)
### 2a. ML heatmap (primary): see [05](05-ml-localizer.md)
Output on a stride-8 grid: P(1D), P(2D), and the 1D orientation. Threshold the grid, take connected components, and fit an oriented rectangle to each component (PCA on the cell coordinates weighted by probability).

### 2b. Classic 1D finder (fallback and complement): ≤ 3 ms
- Sobel gradients on the 1/2 downsample. Compute the structure tensor `J = [Σgx², Σgxgy; Σgxgy, Σgy²]` per 16x16 block.
- Coherence `c = ((λ1-λ2)/(λ1+λ2))²`, with energy `E = λ1+λ2`.
- A block is a 1D candidate if `c > 0.6` and `E > k·noiseSigma²`.
- Merge neighboring candidate blocks with similar orientation (±10°) into oriented rectangles. Extend each rectangle along the bar direction until the energy drops (to find the quiet zones).

### 2c. QR finder patterns: ≤ 3 ms
Scan rows on the 1/2 downsample, with a local threshold (mean of a 15x15 window via the integral image). Look for runs with the ratio 1:1:3:1:1 at ±50% tolerance. Cross-check vertically and diagonally, then cluster. Group triples into right isoceles configurations. Also accept **2 finders** plus an inferred third, for partial glare.

### 2d. DataMatrix L-finder
Use the gradient-coherence blocks with two dominant orthogonal orientations. Look for a solid L edge plus an alternating timing pattern on the opposite sides.

### 2e. Candidate ranking
`score = p_ml · area_weight · (1 + 0.5·track_bonus)`. Drop candidates that overlap a decoded track by IoU above 0.5. Keep the top N, where N comes from the tier (4/6/8).

## 3. Small codes: "detect small, decode big"
- Map the candidate's quad to **full-resolution** coordinates and crop with rotation (`frame/cropRotated`, bilinear), aligning the bars horizontally for 1D. Pad by 10% for the quiet zone.
- Estimate the module or bar size from the gradient autocorrelation, or from the finder size for QR.
- If the module is **under 2.0 px**: bicubic 2x upsample of the crop (crop only, so it is cheap). Under 1.2 px, also run sub-pixel 1D decoding (§6a) directly, since it can work down to about 1 px per narrow bar.
- On tier-high, request a 1080p stream. On tier-low, use the camera zoom (03).

## 4. Low contrast and low light (`preprocess/`)
Applied to **ROI crops only**, except the stats step.
| Step | When | Cost | Notes |
|---|---|---|---|
| Percentile stretch | contrast `(p98-p2) < 80` | tiny | map p2→0, p98→255 within the ROI |
| Gamma lift | `meanLuma < 60` | LUT | γ = 0.6–0.8 |
| CLAHE-lite | contrast < 50 or uneven lighting | ~1 ms/ROI | 8x8 tiles, clip limit 2.5, bilinear between tiles |
| Temporal denoise | `noiseSigma > 6` and track motion < 1.5 px/frame | ~0.5 ms/ROI | average the last 3–4 registered ROI crops (registration = track translation plus a 1D/2D phase-correlation refine) → σ/√N |
| Sauvola/Wolf threshold | for the 2D sampler and the fallback 1D | ~1 ms/ROI | integral + squared integral, window ≈ 2–3 modules, `k ∈ {0.2, 0.34, 0.5}` tried in cascade, k scaled up with noise |

## 5. Glare (`preprocess/glare`)
- Mask = Y ≥ 245, dilated by 2 px, plus a "blooming" ring where the gradient is high next to saturation.
- **1D:** extract **many scanlines** (8–16) across the ROI height, and skip the masked spans. Each scanline gives a partial decode (character-level for Code128/39, digit-level for EAN with the left/right guard as anchors). **Stitch** the partial reads by voting per symbol position. The checksum validates the result.
- **2D:** after sampling, modules with more than 30% masked pixels are marked as **erasures**. Map module erasures to codeword erasures (QR, DM placement). Call the RS decoder with the erasure positions (patched zxing, see 01 ADR-2): it can correct `2e + E ≤ n − k`.
- **Multi-frame:** glare moves as the hand moves. Keep, per track, a per-codeword accumulator `(sum of soft values, count)`. Each new frame adds its confident non-erased codewords. Re-run RS on the fused codewords. This is the main tool for glossy labels.

## 6. Blur
### 6a. Grayscale sub-pixel 1D reader (`decode1d/`): always on
- Profile = average of 3–5 adjacent rows of the rotated crop (noise averaging along the bars).
- Smooth with a Gaussian (σ from the sharpness estimate). Derivative. Find the extrema above a noise-adaptive threshold. **Parabolic interpolation** gives sub-pixel edge positions.
- Element widths are the differences between edges. Normalize them with the module estimate from the guard patterns or start/stop characters.
- **Beam search / Viterbi** over the symbol sequence. Each symbol's score is the distance between the measured widths and the table patterns (`edge-to-similar-edge` distances for EAN/Code128, which tolerate ink spread). Keep the top 5 hypotheses and validate them with the checksum.
- **Missing-edge recovery:** when blur merges two narrow bars, allow the hypothesis "a merged pair" in the beam, at a penalty.

### 6b. Motion-deblur (`preprocess/deblur`): cascade level 4+
- PSF estimate: the motion direction comes from the gradient anisotropy on the ROI, or from the track velocity. The length L comes from the first zero of the 1D power spectrum along that direction. A linear PSF is assumed.
- Only when blur runs **along** the scan direction (it hurts 1D) or for 2D: a 1D **Wiener deconvolution** along the motion direction, FFT per row (radix-2, with sizes padded to 256/512) and `SNR` from `noiseSigma`. Cost ≤ 2 ms per 256x128 ROI.
- Defocus: Gaussian PSF with σ from the edge-width estimate, plus Wiener. Try it only if 6a fails.

### 6c. 2D soft sampling (`decode2d/`)
- Fit the grid: finder centers, then alignment patterns (QR v≥2), then the timing patterns. Use a homography plus a per-row/column correction from the timing pattern (this handles mild curvature).
- Sample each module center with a **bilinear 3x3 weighted** footprint (sized 0.5 module) → value v.
- Local threshold: the mean of the module values in a 5x5-module neighborhood. Soft bit `s = (t - v)/contrast ∈ [-1,1]`.
- `|s| < 0.15` is a low-confidence module; such modules can become erasures when too many errors exist.
- Hard decode first. On RS failure, mark the lowest-confidence codewords as erasures (sorted, up to the EC capacity) and retry. Then fall back to fusion (§5).

## 7. Decode cascade per ROI (`sched/cascade`)
| Level | Step | Typical cost |
|---|---|---|
| 0 | raw grayscale decode (1D sub-pixel / 2D soft sample) | 1–2 ms |
| 1 | percentile stretch + gamma | +0.3 ms |
| 2 | CLAHE-lite | +1 ms |
| 3 | adaptive-threshold variants (k sweep), multi-scanline stitching | +1–2 ms |
| 4 | 2x upsample (if the module is small) | +1–2 ms |
| 5 | Wiener deblur (motion / defocus) | +2 ms |
| 6 | temporal denoise + multi-frame fusion | +1 ms |

The stats choose the **entry level**. For example, very dark plus noisy starts at 1 and enables 6 early; sharpness under a threshold enables 5 early. The level that last succeeded on a track is tried first next time.

## 8. Confirmation and dedupe (`track/`)
- Strong symbologies (EAN/UPC with checksum, Code128, QR, DM, Aztec, PDF417): emit on the first valid read.
- Weak ones (Code39 without a check digit, ITF, Codabar, Code93 under 4 chars): require **2 identical reads within 500 ms**, from different frames.
- Minimum length per symbology (configurable). Reject reads whose quiet zone fails for 1D when the confidence is low.
- Dedupe per track ID, plus a `(symbology, text)` cool-down (default 1500 ms, configurable, 0 = continuous).

## 9. Tracker
Per track: the quad corners with a constant-velocity Kalman filter, `lastDecodedLevel`, the fusion accumulators, the PSF estimate, and `missCount`. Association is greedy IoU on the predicted quad. A track is dropped after 10 missed frames. Tracks give the fast path [A] and motion estimates for the deblur.
