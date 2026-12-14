# Scoreboard: ours vs zxing-vanilla

Generated 2026-12-08 14:26 by `bench/report/scoreboard.py` (agent I). Native Intel i7, other agents sharing the CPU: **read the load average next to every timing**.

> Engine: current tree (2026-12-08, after W; ours column refreshed by agent Z). Native runs: build/Z-native (native-release, SE_MODULES=all). zxing-vanilla and comparator columns are older frozen baselines. ours = se_decode_image (still mode: full cascade, NO deadline, so the large p95 is expected and justified); ours-live = se_process_frame with a 30 ms budget (soak).

> Read rates are load-independent. Latency (2026-12-08 refresh, machine shared with other agents, load 5-20, p95 noise between identical runs is 2x): quick = best of 3 same-binary runs (build/Z-native); zxing-samples load 8.6, 1 thread repeat 3; synth-full 3 threads repeat 1 at load 5 (read rate only). Real-clip table: every frame as a still, comparators in headless Chrome main thread.

> Soak: a second 800k ours-live run (seed 20261128) was stopped at 59 min (over the 1 h rule). Its 2 dumped false reads have the same signature as the 200k one: Code128 without a stop pattern, D level 0, raw frame, conf 0.60 (status/I.md).

> Browser replay: headless Chrome 157, desktop i7, crossOriginIsolated, auto variant (simd-mt), load 2→32 during the hard set (other agents). The hard clips (bench/web/clips/hard) are new: moving glare, oscillating motion-blur sweeps, dim + noise.

## Headline

| suite | zxing hard % | ours hard % | Δ pts | buckets below zxing | false ours / zxing | zxing med / p95 ms | ours med / p95 ms |
|---|---|---|---|---|---|---|---|
| quick | 48.9 | 81.8 | +33.0 | 0 | 0 / 0 | 4.30 / 5.68 | 3.84 / 217.81 |
| full | 49.0 | 81.6 | +32.6 | 0 | 0 / 3 | 4.26 / 6.95 | 4.08 / 202.17 |
| zxing-samples | 92.4 | 98.7 | +6.3 | 0 | 0 / 0 | 0.72 / 3.69 | 4.47 / 423.03 |

## quick (2052 images)

ours = `ours`, 2026-12-08T13:59:47, threads 1, repeat 3, loadavg_1m **20.36** · zxing = `zxing-vanilla`, loadavg_1m 5.24

| bucket | n | zxing % | ours % | Δ pts | false ours / zx | zxing med / p95 ms | ours med / p95 ms |
|---|---|---|---|---|---|---|---|
| clean | 76 | 100.0 | 100.0 | +0.0 | 0 / 0 | 3.92 / 4.70 | 3.01 / 5.07 |
| blur-motion-2px | 76 | 100.0 | 100.0 | +0.0 | 0 / 0 | 4.13 / 4.95 | 2.99 / 5.16 |
| blur-motion-5px | 76 | 81.6 | 100.0 | +18.4 | 0 / 0 | 4.08 / 4.86 | 3.65 / 47.16 |
| blur-motion-8px | 76 | 36.8 | 85.5 | +48.7 | 0 / 0 | 4.13 / 4.85 | 42.73 / 287.66 |
| blur-motion-12px | 76 | 10.5 | 65.8 | +55.3 | 0 / 0 | 4.30 / 5.08 | 70.55 / 289.87 |
| blur-defocus-1 | 76 | 100.0 | 100.0 | +0.0 | 0 / 0 | 4.30 / 5.69 | 2.80 / 4.34 |
| blur-defocus-2 | 76 | 22.4 | 71.0 | +48.7 | 0 / 0 | 4.32 / 5.14 | 16.53 / 336.49 |
| blur-defocus-3 | 76 | 1.3 | 25.0 | +23.7 | 0 / 0 | 4.12 / 5.00 | 68.44 / 263.10 |
| glare-small | 76 | 89.5 | 94.7 | +5.3 | 0 / 0 | 4.17 / 5.03 | 4.08 / 37.96 |
| glare-large | 76 | 44.7 | 86.8 | +42.1 | 0 / 0 | 4.02 / 5.16 | 4.41 / 200.18 |
| glare-stripe | 76 | 14.5 | 71.0 | +56.6 | 0 / 0 | 4.05 / 5.28 | 6.41 / 176.79 |
| contrast-40% | 76 | 51.3 | 100.0 | +48.7 | 0 / 0 | 4.34 / 5.38 | 3.03 / 4.79 |
| contrast-25% | 76 | 19.7 | 92.1 | +72.4 | 0 / 0 | 4.26 / 5.05 | 4.51 / 65.82 |
| contrast-15% | 76 | 0.0 | 64.5 | +64.5 | 0 / 0 | 4.36 / 5.70 | 38.44 / 380.81 |
| contrast-10% | 76 | 0.0 | 23.7 | +23.7 | 0 / 0 | 4.65 / 6.33 | 88.55 / 301.52 |
| dark-0.3 | 76 | 100.0 | 100.0 | +0.0 | 0 / 0 | 4.48 / 6.05 | 2.36 / 3.56 |
| dark-0.15 | 76 | 89.5 | 100.0 | +10.5 | 0 / 0 | 4.78 / 5.97 | 2.41 / 3.62 |
| dark-0.08 | 76 | 44.7 | 100.0 | +55.3 | 0 / 0 | 5.52 / 6.21 | 2.30 / 3.29 |
| small-module-3px | 76 | 98.7 | 98.7 | +0.0 | 0 / 0 | 4.45 / 5.53 | 2.57 / 4.99 |
| small-module-2px | 76 | 93.4 | 100.0 | +6.6 | 0 / 0 | 4.75 / 6.96 | 2.81 / 5.26 |
| small-module-1.5px | 76 | 25.0 | 84.2 | +59.2 | 0 / 0 | 4.68 / 5.91 | 6.03 / 176.80 |
| small-module-1.2px | 76 | 1.3 | 18.4 | +17.1 | 0 / 0 | 4.12 / 5.04 | 99.73 / 533.39 |
| angle-0 | 76 | 100.0 | 100.0 | +0.0 | 0 / 0 | 4.12 / 5.45 | 3.27 / 6.70 |
| angle-30 | 76 | 50.0 | 100.0 | +50.0 | 0 / 0 | 4.29 / 4.92 | 3.33 / 5.15 |
| angle-60 | 76 | 50.0 | 98.7 | +48.7 | 0 / 0 | 4.83 / 5.88 | 3.48 / 20.93 |
| curved | 76 | 97.4 | 100.0 | +2.6 | 0 / 0 | 4.20 / 4.95 | 2.94 / 4.48 |
| negatives | 76 | - | - | - | 0 / 0 | 3.96 / 5.30 | 69.72 / 371.01 |
| **HARD** | 1748 | **48.9** | **81.8** | **+33.0** | 0 / 0 | 4.33 / 5.71 | 3.96 / 221.71 |
| **OVERALL** | 2052 | **54.7** | **83.9** | **+29.1** | 0 / 0 | 4.30 / 5.68 | 3.84 / 217.81 |

- P3 gate, ≥ zxing on every bucket: **met**
- P3 gate, +15 pts on hard: **met** (+33.0 pts)
- P4 gate, ≥ 85% on dark-0.15/glare-large/blur-motion-8px: **met** (dark-0.15 100.0%, glare-large 86.8%, blur-motion-8px 85.5%)

## Comparators on quick (read rate %, per symbology)

Open-source engines only. **n/a** = engine does not decode that symbology (not counted as a miss). Hard = every bucket except clean, angle-0, small-module-3px, negatives.

### QR

| bucket | ours | zxing-vanilla | zbar-wasm | zxing-wasm | jsqr | quagga2 |
|---|---|---|---|---|---|---|
| clean | 100.0 | 100.0 | 100.0 | 100.0 | 13.2 | n/a |
| blur-motion-2px | 100.0 | 100.0 | 94.7 | 100.0 | 10.5 | n/a |
| blur-motion-5px | 100.0 | 92.1 | 21.1 | 92.1 | 0.0 | n/a |
| blur-motion-8px | 92.1 | 26.3 | 0.0 | 26.3 | 0.0 | n/a |
| blur-motion-12px | 73.7 | 0.0 | 0.0 | 0.0 | 0.0 | n/a |
| blur-defocus-1 | 100.0 | 100.0 | 81.6 | 100.0 | 10.5 | n/a |
| blur-defocus-2 | 73.7 | 34.2 | 2.6 | 34.2 | 0.0 | n/a |
| blur-defocus-3 | 21.1 | 0.0 | 0.0 | 0.0 | 0.0 | n/a |
| glare-small | 89.5 | 78.9 | 86.8 | 78.9 | 23.7 | n/a |
| glare-large | 73.7 | 21.1 | 21.1 | 21.1 | 0.0 | n/a |
| glare-stripe | 60.5 | 10.5 | 18.4 | 10.5 | 2.6 | n/a |
| contrast-40% | 100.0 | 100.0 | 10.5 | 100.0 | 5.3 | n/a |
| contrast-25% | 100.0 | 36.8 | 0.0 | 36.8 | 0.0 | n/a |
| contrast-15% | 47.4 | 0.0 | 0.0 | 0.0 | 0.0 | n/a |
| contrast-10% | 2.6 | 0.0 | 0.0 | 0.0 | 0.0 | n/a |
| dark-0.3 | 100.0 | 100.0 | 89.5 | 100.0 | 28.9 | n/a |
| dark-0.15 | 100.0 | 100.0 | 26.3 | 100.0 | 15.8 | n/a |
| dark-0.08 | 100.0 | 84.2 | 0.0 | 84.2 | 0.0 | n/a |
| small-module-3px | 100.0 | 100.0 | 94.7 | 100.0 | 7.9 | n/a |
| small-module-2px | 100.0 | 89.5 | 55.3 | 89.5 | 5.3 | n/a |
| small-module-1.5px | 78.9 | 7.9 | 0.0 | 7.9 | 0.0 | n/a |
| small-module-1.2px | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 | n/a |
| angle-0 | 100.0 | 100.0 | 100.0 | 100.0 | 18.4 | n/a |
| angle-30 | 100.0 | 100.0 | 86.8 | 100.0 | 42.1 | n/a |
| angle-60 | 100.0 | 100.0 | 89.5 | 100.0 | 39.5 | n/a |
| curved | 100.0 | 97.4 | 94.7 | 97.4 | 18.4 | n/a |
| **hard** | **78.8** | **55.6** | **33.9** | **55.6** | **8.8** | **n/a** |

### Code 128

| bucket | ours | zxing-vanilla | zbar-wasm | zxing-wasm | jsqr | quagga2 |
|---|---|---|---|---|---|---|
| clean | 100.0 | 100.0 | 13.2 | 100.0 | n/a | 28.9 |
| blur-motion-2px | 100.0 | 100.0 | 2.6 | 100.0 | n/a | 13.2 |
| blur-motion-5px | 100.0 | 71.1 | 0.0 | 71.1 | n/a | 10.5 |
| blur-motion-8px | 78.9 | 47.4 | 0.0 | 47.4 | n/a | 10.5 |
| blur-motion-12px | 57.9 | 21.1 | 0.0 | 21.1 | n/a | 0.0 |
| blur-defocus-1 | 100.0 | 100.0 | 0.0 | 100.0 | n/a | 21.1 |
| blur-defocus-2 | 68.4 | 10.5 | 0.0 | 10.5 | n/a | 0.0 |
| blur-defocus-3 | 28.9 | 2.6 | 0.0 | 2.6 | n/a | 0.0 |
| glare-small | 100.0 | 100.0 | 2.6 | 100.0 | n/a | 21.1 |
| glare-large | 100.0 | 68.4 | 10.5 | 68.4 | n/a | 10.5 |
| glare-stripe | 81.6 | 18.4 | 13.2 | 18.4 | n/a | 10.5 |
| contrast-40% | 100.0 | 2.6 | 0.0 | 2.6 | n/a | 0.0 |
| contrast-25% | 84.2 | 2.6 | 0.0 | 2.6 | n/a | 0.0 |
| contrast-15% | 81.6 | 0.0 | 0.0 | 0.0 | n/a | 0.0 |
| contrast-10% | 44.7 | 0.0 | 0.0 | 0.0 | n/a | 0.0 |
| dark-0.3 | 100.0 | 100.0 | 5.3 | 100.0 | n/a | 13.2 |
| dark-0.15 | 100.0 | 78.9 | 0.0 | 78.9 | n/a | 0.0 |
| dark-0.08 | 100.0 | 5.3 | 0.0 | 5.3 | n/a | 0.0 |
| small-module-3px | 97.4 | 97.4 | 10.5 | 97.4 | n/a | 31.6 |
| small-module-2px | 100.0 | 97.4 | 42.1 | 97.4 | n/a | 23.7 |
| small-module-1.5px | 89.5 | 42.1 | 34.2 | 42.1 | n/a | 2.6 |
| small-module-1.2px | 36.8 | 2.6 | 2.6 | 2.6 | n/a | 0.0 |
| angle-0 | 100.0 | 100.0 | 21.1 | 100.0 | n/a | 15.8 |
| angle-30 | 100.0 | 0.0 | 0.0 | 0.0 | n/a | 10.5 |
| angle-60 | 97.4 | 0.0 | 0.0 | 0.0 | n/a | 10.5 |
| curved | 100.0 | 97.4 | 26.3 | 97.4 | n/a | 7.9 |
| **hard** | **84.8** | **42.1** | **6.1** | **42.1** | **n/a** | **7.2** |

### Totals

| engine | supports | QR hard % | C128 hard % | false reads (all images) | ms median / p95 | loadavg_1m |
|---|---|---|---|---|---|---|
| ours | qr+code128 | 78.8 | 84.8 | 0 | 3.84 / 217.81 | 20.36 |
| zxing-vanilla | qr+code128 | 55.6 | 42.1 | 0 | 4.30 / 5.68 | 5.24 |
| zbar-wasm | qr+code128 | 33.9 | 6.1 | 1 | 30.70 / 33.55 | 16.96 |
| zxing-wasm | qr+code128 | 55.6 | 42.1 | 0 | 7.50 / 11.60 | 5.7 |
| jsqr | qr | 8.8 | n/a | 0 | 605.95 / 1047.40 | 46.69 |
| quagga2 | code128 | n/a | 7.2 | 28 | 65.80 / 126.45 | 43.61 |

Timings are not comparable across engines: `ours` and `zxing-vanilla` are native C++ (1 thread, fastest of 3); the comparators run as WASM/JS on the headless Chrome main thread (see each baseline's `repeat` and `loadavg_1m`; the machine was shared with ML training, so read rates are the reliable column).

## full (9990 images)

ours = `ours`, 2026-12-08T14:25:35, threads 3, repeat 1, loadavg_1m **4.98** · zxing = `zxing-vanilla`, loadavg_1m 8.3

| aggregate | n | zxing % | ours % | Δ pts | false ours / zx | zxing med / p95 ms | ours med / p95 ms |
|---|---|---|---|---|---|---|---|
| **HARD** | 8510 | **49.0** | **81.6** | **+32.6** | 0 / 2 | 4.29 / 7.22 | 4.17 / 191.22 |
| **OVERALL** | 9990 | **54.8** | **83.7** | **+28.9** | 0 / 3 | 4.26 / 6.95 | 4.08 / 202.17 |

- P3 gate, ≥ zxing on every bucket: **met**
- P3 gate, +15 pts on hard: **met** (+32.6 pts)
- P4 gate, ≥ 85% on dark-0.15/glare-large/blur-motion-8px: **NOT met** (dark-0.15 100.0%, glare-large 87.3%, blur-motion-8px 81.3%)

## zxing-samples (204 images)

ours = `ours`, 2026-12-08T14:18:17, threads 1, repeat 3, loadavg_1m **8.55** · zxing = `zxing-vanilla`, loadavg_1m 4.98

| aggregate | n | zxing % | ours % | Δ pts | false ours / zx | zxing med / p95 ms | ours med / p95 ms |
|---|---|---|---|---|---|---|---|
| **HARD** | 204 | **92.4** | **98.7** | **+6.3** | 0 / 0 | 0.72 / 3.69 | 4.47 / 423.03 |
| **OVERALL** | 204 | **92.4** | **98.7** | **+6.3** | 0 / 0 | 0.72 / 3.69 | 4.47 / 423.03 |

- P3 gate, ≥ zxing on every bucket: **met**
- P3 gate, +15 pts on hard: **NOT met** (+6.3 pts)

## Comparators on zxing-samples (read rate %, per symbology)

Open-source engines only. **n/a** = engine does not decode that symbology (not counted as a miss). Hard = every bucket except clean, angle-0, small-module-3px, negatives.

### QR

| bucket | ours | zxing-vanilla | zbar-wasm | zxing-wasm | jsqr | quagga2 |
|---|---|---|---|---|---|---|
| zxing-qrcode-1 | 100.0 | 100.0 | 45.8 | 100.0 | 58.3 | n/a |
| zxing-qrcode-2 | 97.2 | 91.7 | 52.8 | 91.7 | 44.4 | n/a |
| zxing-qrcode-3 | 100.0 | 100.0 | 98.1 | 100.0 | 94.2 | n/a |
| zxing-qrcode-4 | 95.8 | 62.5 | 62.5 | 62.5 | 62.5 | n/a |
| **hard** | **98.5** | **91.2** | **70.6** | **91.2** | **69.1** | **n/a** |

### Code 128

| bucket | ours | zxing-vanilla | zbar-wasm | zxing-wasm | jsqr | quagga2 |
|---|---|---|---|---|---|---|
| zxing-code128-1 | 100.0 | 100.0 | 83.3 | 100.0 | n/a | 16.7 |
| zxing-code128-2 | 100.0 | 100.0 | 93.8 | 100.0 | n/a | 56.2 |
| **hard** | **100.0** | **100.0** | **90.9** | **100.0** | **n/a** | **45.5** |

### Totals

| engine | supports | QR hard % | C128 hard % | false reads (all images) | ms median / p95 | loadavg_1m |
|---|---|---|---|---|---|---|
| ours | qr+code128 | 98.5 | 100.0 | 0 | 4.47 / 423.03 | 8.55 |
| zxing-vanilla | qr+code128 | 91.2 | 100.0 | 0 | 0.72 / 3.69 | 4.98 |
| zbar-wasm | qr+code128 | 70.6 | 90.9 | 9 | 3.80 / 28.09 | 12.04 |
| zxing-wasm | qr+code128 | 91.2 | 100.0 | 0 | 2.45 / 10.80 | 15.68 |
| jsqr | qr | 69.1 | n/a | 10 | 10.50 / 292.64 | 16.31 |
| quagga2 | code128 | n/a | 45.5 | 1 | 95.90 / 146.03 | 16.83 |

Timings are not comparable across engines: `ours` and `zxing-vanilla` are native C++ (1 thread, fastest of 3); the comparators run as WASM/JS on the headless Chrome main thread (see each baseline's `repeat` and `loadavg_1m`; the machine was shared with ML training, so read rates are the reliable column).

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

## Real iPhone clips (bench/web/clips/real, every frame scored as a still)

A frame counts when the expected text is read; false = a wrong text. Clips without truth are skipped. Comparators are open source, run in headless Chrome on the main thread (bench/real/make_stills_suite.py, bench/web/scripts/run-stills.mjs). jsQR is QR only, quagga2 Code 128 only: `-` = not applicable.

| clip | frames | ours | zxing-vanilla | zbar-wasm | zxing-wasm | jsqr | quagga2 |
|---|---|---|---|---|---|---|---|
| Bent-5-53 | 58 | 3 | 0 | 0 (2 false) | 0 | 0 | - |
| Foil-missing_limit-3-53 | 58 | 0 | 0 | 0 | 0 | 0 | - |
| Foil-wrinkle-qr-2-15 | 58 | 0 | 0 | 0 | 0 | 0 | - |
| Good_code_128-3-44 | 61 | 61 | 61 | 61 | 61 | - | 0 |
| Hard_angle-8-43 | 58 | 43 | 0 | 55 | 0 | - | 0 |
| Qr_glare-2-20 | 58 | 0 | 0 | 0 | 0 | - | 0 |
| Qr_glare-5-55 | 89 | 0 | 0 | 0 | 0 | - | 0 |
| Qr_glare-7-04 | 69 | 0 | 0 | 0 | 0 | 0 | - |
| Qr_glare-7-53 | 58 | 0 | 0 | 0 | 0 | 0 | - |
| **total** | | 107 | 61 | 116 (2 false) | 61 | 0 | 0 |

## ML localizer only (`se-bench --ml-only`, quick)

Recall **96.8%** at **0.37 FP/frame** (min_score 0.314, all buckets); negatives 1.03 FP/frame; latency median 15.68 ms / p95 31.48 ms native (loadavg 36.98, threads 2).

