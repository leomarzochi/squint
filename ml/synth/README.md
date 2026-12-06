# ml/synth: synthetic QR / Code 128 frames

Owner: agent C. Pure numpy + Pillow + `segno` (BSD-3, `pip3 install --user segno==1.6.1`). Python 3.9.
Inputs: a seed and a condition dict. Outputs: 8-bit grayscale frames and labels. Cost: about 0.2–0.4 s per
640x480 frame on one core (the bench sets use every core).

## Stable API (v1.0)
Run from the repo root, or put the repo root on `sys.path`. `ml/` has no `__init__.py`, so `ml.synth` is a namespace package import.
```python
import numpy as np
from ml.synth import render_sample, CONDITIONS, make_bench_set, random_conditions

rng = np.random.default_rng(1234)
img, labels = render_sample(rng, "code128", CONDITIONS["dark-0.15"], size=(640, 480))
# img: np.uint8[H, W]
# labels: [] for negatives, else [ {
#    "symbology": "qr" | "code128",
#    "text": str,               # raw payload (GS1 FNC1 separators as "\x1d")
#    "text_escaped": str,       # zxing EscapeNonGraphical form ("\x1d" -> "<GS>"); the bench compares this
#    "gs1": bool,
#    "quad": [[x, y]] * 4,      # symbol corners WITHOUT quiet zone: TL, TR, BR, BL in the code's own frame
#                               # (for Code128, TL->TR runs along the scan direction, across the bars)
#    "module_px": float,        # effective pixels per module (QR module / Code128 narrow bar)
#    "angle_deg": float,        # direction of TL->TR in the image (deg, atan2(dy, dx))
#    + "version", "ec" (QR) or "n_modules" (Code128) } ]
```
- `render_sample(rng, symbology, conditions=None, size=(W, H))`: the only randomness source is `rng`, so the same seed gives identical output.
  `conditions` overrides `render.DEFAULTS`. A value may be a scalar, a `(lo, hi)` tuple (sampled uniformly), or a list (sampled by choice).
- `CONDITIONS`: the bucket registry (docs/07). `clean`, `blur-motion-{2,5,8,12}px`, `blur-defocus-{1,2,3}`,
  `glare-{small,large,stripe}`, `contrast-{40,25,15,10}%`, `dark-{0.3,0.15,0.08}`, `small-module-{3,2,1.5,1.2}px`,
  `angle-{0,30,60}`, `curved`, `negatives`. `BENCH_BUCKETS` gives the canonical order.
- `random_conditions(rng, size)`: the training augmentation mix from docs/05 (one or more degradations by probability,
  log-uniform module size down to 0.7 px at 160x120, rotation 0–180°, JPEG q30–90, ...). For agent F.
- `make_bench_set(out_dir, seed=20261126, suite="quick"|"full", workers=None, buckets=None, per_symbology=None)`.
- Lower level: `encode_code128(data, gs1)`, `code128_modules`, `codewords`, `symbol_matrix`, `random_text`, `escape_text`, `DEFAULTS`.

### Condition keys (render.DEFAULTS)
| key | default | meaning |
|---|---|---|
| `module_px` | QR 3–6, C128 2.5–4.5 | px per module at the label center. The code shrinks to fit unless `module_px_fixed` is set |
| `rotation_deg`, `tilt_deg` | ±8, 0–10 | in-plane rotation (random sign; QR also gets random quarter turns, C128 is upside down 30% of the time) and perspective tilt about a random axis |
| `curve_arc_deg` | 0 | cylinder wrap: the arc subtended by the label |
| `contrast`, `paper` | 0.75–0.93, 0.7–0.9 | print contrast signal (paper−ink)/paper and label reflectance |
| `optics_sigma`, `defocus_sigma` | 0.45–0.7, 0 | Gaussian lens blur and extra defocus (px) |
| `motion_px`, `motion_angle_deg` | 0, random | linear motion PSF |
| `ambient`, `illum_gradient`, `vignette` | | uneven illumination |
| `glare`, `glare_peak` | None, 1.2–2.5 | `small` / `large` / `stripe` additive specular light that saturates |
| `exposure`, `full_well_e`, `read_noise_e`, `gain_max` | 1, 600, 2.5, 4 | photon model: electrons = exposure·radiance·full_well; AE gain = min(1/exposure, gain_max) |
| `gamma`, `sharpen`, `jpeg_q` | 2.0–2.4, 0.2–0.5, None | ISP tone, unsharp mask, optional JPEG |
| `negative`, `hard_negatives` | False, 0 | no code; probability of barcode-lookalike clutter |
| `text`, `gs1`, `ec` | random | fixed payload, GS1 flag, QR EC level |

### Rendering and camera model
1. Content goes through the encoders: Code128 sets A/B/C with optimal (DP) switching and SHIFT, mod-103 check, GS1-128 FNC1.
   QR uses segno with a random EC level L/M/Q/H. The symbol is printed on a paper label with fibre noise, ink-density
   variation, a quiet zone (QR 4, C128 10 modules) and optional HRI text.
2. Geometry: pinhole camera (f = 0.75·W), in-plane rotation, tilt, cylinder curvature with Lambert shading. The label is rasterised with
   2–4x supersampling (box filter) and composited onto a procedural background (value noise, wood, fabric, gradients,
   text clutter, shapes, tiles; no dataset downloads).
3. Camera, in this order: optics blur (lens + defocus Gaussian + linear motion PSF via FFT), illumination (gradient,
   vignetting, specular glare), exposure, Poisson shot noise + Gaussian read noise (+ row banding and ISP NR at high gain),
   unsharp mask, clip, gamma, 8-bit quantisation, optional JPEG.

## CLI
```sh
python3 -m ml.synth --bench quick   # -> bench/datasets/synth-quick/  (27 buckets x 2 symbologies x 38 = 2052 images)
python3 -m ml.synth --bench full    # -> bench/datasets/synth-full/   (x 185 = 9990 images)
python3 -m ml.synth --bench quick --contact-sheets bench/report/contact-sheets
python3 -m ml.synth --samples 1000 --size 160x120 --out /tmp/train   # random_conditions + labels.jsonl
```
The bench sets are bit-identical for a given seed (default 20261126), whatever the worker count. Each image's rng is
`SeedSequence([seed, crc32(bucket), sym_id, index])`.

## Bench set layout
```
synth-quick/suite.json                 {"suite","seed","size","buckets":[...],"per_symbology","count"}
synth-quick/<bucket>/manifest.json     {"bucket","conditions","items":[{"file","symbology"|null,"text","text_escaped","quad","module_px",...}]}
synth-quick/<bucket>/{qr,code128,neg}_NNNN.png
```
