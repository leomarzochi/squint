# Scoreboard: ours vs zxing-vanilla

Generated 2026-11-27 20:09 by `bench/report/scoreboard.py` (agent I). Native Intel i7, other agents sharing the CPU: **read the load average next to every timing**.

> Engine: dist/engine 0.2.0 (ABI 2, agent G final, core/api/pipeline.cpp md5 1cc0f15e). Native runs: build/I-native, frozen binary. ours = se_decode_image (still mode: full cascade, NO deadline, so the large p95 is expected and justified); ours-live = se_process_frame with a 30 ms budget (soak).

> Read rates are load-independent. Latency: quick and zxing-samples ran on 1 thread with repeat 3 at load ~3–5; synth-full ran on 3 threads with repeat 1 (read rate only, latency contended).

> Soak: a second 800k ours-live run (seed 20261128) was stopped at 59 min (over the 1 h rule). Its 2 dumped false reads have the same signature as the 200k one: Code128 without a stop pattern, D level 0, raw frame, conf 0.60 (status/I.md).

> Browser replay: headless Chrome 157, desktop i7, crossOriginIsolated, auto variant (simd-mt), load 2→32 during the hard set (other agents). The hard clips (bench/web/clips/hard) are new: moving glare, oscillating motion-blur sweeps, dim + noise.

## Headline

| suite | zxing hard % | ours hard % | Δ pts | buckets below zxing | false ours / zxing | zxing med / p95 ms | ours med / p95 ms |
|---|---|---|---|---|---|---|---|
| quick | 48.9 | 75.6 | +26.7 | 0 | 0 / 0 | 4.30 / 5.68 | 3.43 / 173.50 |
| full | 49.0 | 76.3 | +27.3 | 0 | 0 / 3 | 4.26 / 6.95 | 4.32 / 198.00 |
| zxing-samples | 92.4 | 98.1 | +5.7 | 0 | 0 / 0 | 0.72 / 3.69 | 2.21 / 98.29 |

## quick (2052 images)

ours = `ours`, 2026-11-27T18:57:22, threads 1, repeat 3, loadavg_1m **3.24** · zxing = `zxing-vanilla`, loadavg_1m 5.24

| bucket | n | zxing % | ours % | Δ pts | false ours / zx | zxing med / p95 ms | ours med / p95 ms |
|---|---|---|---|---|---|---|---|
| clean | 76 | 100.0 | 100.0 | +0.0 | 0 / 0 | 3.92 / 4.70 | 2.48 / 3.71 |
| blur-motion-2px | 76 | 100.0 | 100.0 | +0.0 | 0 / 0 | 4.13 / 4.95 | 2.61 / 4.09 |
| blur-motion-5px | 76 | 81.6 | 93.4 | +11.8 | 0 / 0 | 4.08 / 4.86 | 3.21 / 54.59 |
| blur-motion-8px | 76 | 36.8 | 55.3 | +18.4 | 0 / 0 | 4.13 / 4.85 | 33.56 / 325.70 |
| blur-motion-12px | 76 | 10.5 | 35.5 | +25.0 | 0 / 0 | 4.30 / 5.08 | 78.06 / 366.37 |
| blur-defocus-1 | 76 | 100.0 | 100.0 | +0.0 | 0 / 0 | 4.30 / 5.69 | 3.18 / 6.69 |
| blur-defocus-2 | 76 | 22.4 | 57.9 | +35.5 | 0 / 0 | 4.32 / 5.14 | 15.48 / 166.59 |
| blur-defocus-3 | 76 | 1.3 | 13.2 | +11.8 | 0 / 0 | 4.12 / 5.00 | 53.72 / 307.92 |
| glare-small | 76 | 89.5 | 94.7 | +5.3 | 0 / 0 | 4.17 / 5.03 | 4.17 / 18.31 |
| glare-large | 76 | 44.7 | 75.0 | +30.3 | 0 / 0 | 4.02 / 5.16 | 4.11 / 170.55 |
| glare-stripe | 76 | 14.5 | 67.1 | +52.6 | 0 / 0 | 4.05 / 5.28 | 4.50 / 108.45 |
| contrast-40% | 76 | 51.3 | 100.0 | +48.7 | 0 / 0 | 4.34 / 5.38 | 2.58 / 3.90 |
| contrast-25% | 76 | 19.7 | 90.8 | +71.0 | 0 / 0 | 4.26 / 5.05 | 2.88 / 53.23 |
| contrast-15% | 76 | 0.0 | 53.9 | +53.9 | 0 / 0 | 4.36 / 5.70 | 25.65 / 236.45 |
| contrast-10% | 76 | 0.0 | 2.6 | +2.6 | 0 / 0 | 4.65 / 6.33 | 88.44 / 294.70 |
| dark-0.3 | 76 | 100.0 | 100.0 | +0.0 | 0 / 0 | 4.48 / 6.05 | 2.67 / 3.67 |
| dark-0.15 | 76 | 89.5 | 100.0 | +10.5 | 0 / 0 | 4.78 / 5.97 | 2.61 / 3.83 |
| dark-0.08 | 76 | 44.7 | 100.0 | +55.3 | 0 / 0 | 5.52 / 6.21 | 2.37 / 3.47 |
| small-module-3px | 76 | 98.7 | 98.7 | +0.0 | 0 / 0 | 4.45 / 5.53 | 2.40 / 4.64 |
| small-module-2px | 76 | 93.4 | 100.0 | +6.6 | 0 / 0 | 4.75 / 6.96 | 3.18 / 15.81 |
| small-module-1.5px | 76 | 25.0 | 80.3 | +55.3 | 0 / 0 | 4.68 / 5.91 | 5.50 / 153.30 |
| small-module-1.2px | 76 | 1.3 | 19.7 | +18.4 | 0 / 0 | 4.12 / 5.04 | 70.60 / 227.72 |
| angle-0 | 76 | 100.0 | 100.0 | +0.0 | 0 / 0 | 4.12 / 5.45 | 2.64 / 4.50 |
| angle-30 | 76 | 50.0 | 100.0 | +50.0 | 0 / 0 | 4.29 / 4.92 | 2.77 / 4.13 |
| angle-60 | 76 | 50.0 | 98.7 | +48.7 | 0 / 0 | 4.83 / 5.88 | 2.96 / 16.06 |
| curved | 76 | 97.4 | 100.0 | +2.6 | 0 / 0 | 4.20 / 4.95 | 2.53 / 3.58 |
| negatives | 76 | - | - | - | 0 / 0 | 3.96 / 5.30 | 74.02 / 319.64 |
| **HARD** | 1748 | **48.9** | **75.6** | **+26.7** | 0 / 0 | 4.33 / 5.71 | 3.53 / 173.69 |
| **OVERALL** | 2052 | **54.7** | **78.3** | **+23.6** | 0 / 0 | 4.30 / 5.68 | 3.43 / 173.50 |

- P3 gate, ≥ zxing on every bucket: **met**
- P3 gate, +15 pts on hard: **met** (+26.7 pts)
- P4 gate, ≥ 85% on dark-0.15/glare-large/blur-motion-8px: **NOT met** (dark-0.15 100.0%, glare-large 75.0%, blur-motion-8px 55.3%)

## full (9990 images)

ours = `ours`, 2026-11-27T18:59:50, threads 3, repeat 1, loadavg_1m **5.0** · zxing = `zxing-vanilla`, loadavg_1m 8.3

| aggregate | n | zxing % | ours % | Δ pts | false ours / zx | zxing med / p95 ms | ours med / p95 ms |
|---|---|---|---|---|---|---|---|
| **HARD** | 8510 | **49.0** | **76.3** | **+27.3** | 0 / 2 | 4.29 / 7.22 | 4.32 / 197.62 |
| **OVERALL** | 9990 | **54.8** | **79.0** | **+24.2** | 0 / 3 | 4.26 / 6.95 | 4.32 / 198.00 |

- P3 gate, ≥ zxing on every bucket: **met**
- P3 gate, +15 pts on hard: **met** (+27.3 pts)
- P4 gate, ≥ 85% on dark-0.15/glare-large/blur-motion-8px: **NOT met** (dark-0.15 100.0%, glare-large 80.0%, blur-motion-8px 55.1%)

## zxing-samples (204 images)

ours = `ours`, 2026-11-27T18:57:33, threads 1, repeat 3, loadavg_1m **3.21** · zxing = `zxing-vanilla`, loadavg_1m 4.98

| aggregate | n | zxing % | ours % | Δ pts | false ours / zx | zxing med / p95 ms | ours med / p95 ms |
|---|---|---|---|---|---|---|---|
| **HARD** | 204 | **92.4** | **98.1** | **+5.7** | 0 / 0 | 0.72 / 3.69 | 2.21 / 98.29 |
| **OVERALL** | 204 | **92.4** | **98.1** | **+5.7** | 0 / 0 | 0.72 / 3.69 | 2.21 / 98.29 |

- P3 gate, ≥ zxing on every bucket: **met**
- P3 gate, +15 pts on hard: **NOT met** (+5.7 pts)

## False-read soak (generated negatives, `se-bench --soak`)

| engine | frames | clips | size | wrong-content results | false frames | per frame | ms/frame med / p95 | wall | loadavg start / mean / end |
|---|---|---|---|---|---|---|---|---|---|
| `zxing-vanilla` | 200000 | 6667 | 640x360 | **25** | 25 | 0.00013 | 3.88 / 10.86 | 363 s | 9.78 / 26.42 / 9.67 |
| `ours-live` | 200000 | 6667 | 640x360 | **1** | 1 | 5e-06 | 0.12 / 28.96 | 285 s | 27.55 / 22.8 / 17.8 |

False reads for `zxing-vanilla` (first 10):
- clip 2989 frame 1, fake-code128 [fake-code128 bad-check n=6 m=2.88]: code128 `W<EOT><EM>I<DLE>*`
- clip 2989 frame 12, fake-code128 [fake-code128 bad-check n=6 m=2.88]: code128 `W<EOT><EM>I<DLE>*`
- clip 2989 frame 17, fake-code128 [fake-code128 bad-check n=6 m=2.88]: code128 `W<EOT><EM>I<DLE>*`
- clip 4421 frame 4, fake-code128 [fake-code128 bad-check n=14 m=2.61 defocus1]: code128 `dy]ì>$.9u9El`
- clip 4421 frame 8, fake-code128 [fake-code128 bad-check n=14 m=2.61 defocus1]: code128 `dy]ì>$.9u9El`
- clip 4917 frame 4, fake-code128 [fake-code128 bad-check n=8 m=1.50 glare]: code128 ` 2<ETB>5<DC1>CW-`
- clip 4917 frame 5, fake-code128 [fake-code128 bad-check n=8 m=1.50 glare]: code128 ` 2<ETB>5<DC1>CW-`
- clip 4917 frame 6, fake-code128 [fake-code128 bad-check n=8 m=1.50 glare]: code128 ` 2<ETB>5<DC1>CW-`
- clip 4917 frame 7, fake-code128 [fake-code128 bad-check n=8 m=1.50 glare]: code128 ` 2<ETB>5<DC1>CW-`
- clip 4917 frame 9, fake-code128 [fake-code128 bad-check n=8 m=1.50 glare]: code128 ` 2<ETB>5<DC1>CW-`

False reads for `ours-live` (first 1):
- clip 613 frame 2, fake-code128 [fake-code128 no-stop n=10 m=3.11]: code128 `63@_;`

## Browser replay (bench/web, headless Chrome, real worker + WASM)

| clip | se f2fr / TTFR ms / wrong / med ms | zxing f2fr / TTFR ms / wrong / med ms |
|---|---|---|
| code128-clean-drift | 1 / 30 / 0 / 1.3 | 1 / 43 / 0 / 2.4 |
| code128-dim-noise | 1 / 30 / 0 / 0.8 | no read / - / 0 / 5.0 |
| code128-motion-sweep | 7 / 213 / 0 / 20.5 | 8 / 244 / 0 / 4.6 |
| code128-moving-glare | no read / - / 0 / 25.2 | no read / - / 0 / 5.1 |
| code128-tilt-blur-settle | 24 / 779 / 0 / 3.0 | 26 / 843 / 0 / 3.9 |
| qr-clean-drift | 1 / 35 / 0 / 1.4 | 1 / 45 / 0 / 2.4 |
| qr-clean-drift.y4m | 1 / 33 / 0 / 1.6 | 1 / 39 / 0 / 2.4 |
| qr-dark-noise | 1 / 42 / 0 / 1.2 | 1 / 39 / 0 / 2.5 |
| qr-dim-noise-shake | 9 / 290 / 0 / 27.5 | 8 / 253 / 0 / 5.0 |
| qr-dim-noise | 1 / 56 / 0 / 1.1 | 1 / 62 / 0 / 5.1 |
| qr-motion-blur-settle | 19 / 619 / 0 / 0.9 | 19 / 615 / 0 / 2.6 |
| qr-motion-sweep | 9 / 285 / 0 / 34.0 | 7 / 216 / 0 / 4.2 |
| qr-moving-glare | 1 / 63 / 0 / 6.7 | 1 / 43 / 0 / 4.5 |
| qr-small-glare | 1 / 38 / 0 / 0.9 | 1 / 40 / 0 / 2.4 |

- `se`: read 13/14 clips, frames-to-first-read median 1, wrong reads 0
- `zxing`: read 12/14 clips, frames-to-first-read median 1, wrong reads 0

## ML localizer only (`se-bench --ml-only`, quick)

Recall **96.8%** at **0.37 FP/frame** (min_score 0.314, all buckets); negatives 1.03 FP/frame; latency median 15.68 ms / p95 31.48 ms native (loadavg 36.98, threads 2).


## Wave 3, agent L (2026-11-28): preprocess deblur / low-contrast work

All runs are synth-quick (2052 images) with `se_decode_image` (still mode). **L** = the repository build (build/L-native) with the new preprocess kernels and the other agents' current code. It ran on 1 thread with repeat 3 at load 4.0. **L+patch** = the same build plus the proposed pipeline diff `bench/patches/L-pipeline-deblur-smooth.diff` (not yet applied by J). It ran on 2 threads with repeat 1 at load 4.4. G = bench/out/G-ours-quick.json (load 12). False reads were 0 in all runs.

| bucket | G % | L % | L+patch % | G p95 ms | L p95 ms | L+patch p95 ms |
|---|---|---|---|---|---|---|
| blur-motion-5px | 93.4 | 93.4 | 100.0 | 61.5 | 37.8 | 51.1 |
| blur-motion-8px | 55.3 | 59.2 | **84.2** | 306.6 | 303.7 | 332.4 |
| blur-motion-12px | 35.5 | 36.8 | 63.2 | 368.2 | 347.4 | 394.8 |
| blur-defocus-2 | 57.9 | 60.5 | 71.0 | 166.0 | 176.1 | 202.9 |
| blur-defocus-3 | 13.2 | 17.1 | 25.0 | 308.8 | 239.3 | 331.9 |
| glare-large | 75.0 | **84.2** | 84.2 | 171.3 | 114.3 | 164.9 |
| glare-stripe | 67.1 | 67.1 | 67.1 | 122.4 | 132.1 | 165.7 |
| contrast-25% | 90.8 | 90.8 | 92.1 | 57.6 | 47.1 | 65.6 |
| contrast-15% | 53.9 | 53.9 | 61.8 | 268.3 | 257.5 | 386.7 |
| contrast-10% | 2.6 | 2.6 | 23.7 | 305.9 | 317.6 | 418.7 |
| small-module-1.5px | 80.3 | 84.2 | 84.2 | 210.3 | 160.9 | 193.6 |
| small-module-1.2px | 19.7 | 18.4 | 19.7 | 280.7 | 227.4 | 305.1 |
| **HARD** | **75.6** | **76.6** | **81.3** | 188.5 | 176.5 | 223.9 |
| **OVERALL** | **78.3** | **79.2** | **83.4** | 203.4 | 177.0 | 222.9 |

The buckets not listed are unchanged in read rate. The glare-large gain in the L column comes from the other agents' changes, not from preprocessing (the mask sweep showed no gain). The P4 gate (≥ 85% on dark-0.15, glare-large and blur-motion-8px) is still not met: dark-0.15 is at 100%, while glare-large and blur-motion-8px (with the patch) are both at 84.2%, one image short. Against G, the L column has no read-rate drop above 2 points (small-1.2px is −1.3, one image). Its p95 is up by more than 5% on blur-defocus-2 (+6%) and glare-stripe (+8%), from the new PSF sweep inside the still-mode deblur step, which has no deadline. This is justified as before. dark-0.3 (3.5 → 3.7 ms) is timer noise.
