# localize/

**linear1d** (`linear1d.{h,cpp}`): the classic structure-tensor 1D localizer (docs/04 §2b, P3.2).

- **Input:** the downsampled Y8 frame (usually the 1/2 downsample, 640x360) plus its noise sigma.
- **Output:** up to `maxOut` `se::Candidate`s in full-res coordinates: oriented quad (p0→p1 along the scan
  direction, bars along p0→p3), `angleRad`, `moduleEstimatePx` (rough, often 1.5–2x high under blur) and `score`.
- **Memory:** caller scratch, `localizeLinearScratchBytes(w, h)` (158 KB at 640x360, 52 KB at 320x180). No heap allocation.
- **Steps:** Sobel and 8x8-cell tensor sums (SIMD under `__wasm_simd128__`, bit-exact scalar reference). Then 16x16
  blocks at stride 8 with 12σ² noise subtraction, and coherence/energy gates. Then 8-connected components with
  consistent orientation, and a merge of collinear fragments (e.g. split by glare). Then angle refinement by
  cross-correlating two parallel lines, quiet-zone extension along the scan direction, bar-height extent, and an
  edge-count filter (≥ 8 alternating edges; this rejects label borders and other step edges). Long, short-barred
  components also get an axis fit (agent W). Under steep perspective the bars are sheared against the code axis, so a
  scan along the bar normal drifts off the bars. The fit measures the bar-extent centre in 4 segments, fits a line
  through them, and turns the scan direction onto the code axis when it is straight and tilted 3–25°. The ends and bar extent are then measured again along
  the new axis (along the old bar normal they stopped short of the narrow-module end). Images of 1280x720 and
  larger (the pipeline's full-res fallback) refine the best 16 components instead of 12.
- **Dense band** (`detail::g_linearBand`, on): a sparse component (fill below 0.4, at least 24 blocks) keeps only its
  densest band across the bars, so parallel edges joined to a code do not inflate its box.
- **Cost (native Mac, i7):** about 0.3 ms at 320x180 and 0.6–0.9 ms at 640x360. For tier-low phones, assume 4–6x.
