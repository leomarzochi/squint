# status/C: benchmark & synthetic data (P2.1, P2.2, P2.3, P2.7)

All deliverables are done. Synth set, fetch, se-bench (zxing-vanilla + ours), report, baselines and contact sheets.

## Baseline scoreboard (beat this): zxing-vanilla, synth-quick (seed 20261126)
Files: `bench/report/baselines/zxing-vanilla-quick.{json,html}`, `zxing-vanilla-zxing-samples.{json,html}`.
`ours` = agent A's se_api (still the zxing path): `ours-quick.json`, `ours-vs-zxing-*.html`.
Native Intel i7, 1 thread, fastest of 3 runs per image. 0 false reads anywhere (2052 synth + 204 zxing-sample images, incl. 76 + 46 negatives).

| bucket | n | read % | QR % | C128 % | false | med ms | p95 ms | ours read % |
|---|---|---|---|---|---|---|---|---|
| clean | 76 | 100.0 | 100.0 | 100.0 | 0 | 3.92 | 4.70 | 100.0 |
| blur-motion-2px | 76 | 100.0 | 100.0 | 100.0 | 0 | 4.13 | 4.95 | 100.0 |
| blur-motion-5px | 76 | 81.6 | 92.1 | 71.0 | 0 | 4.08 | 4.86 | 81.6 |
| blur-motion-8px | 76 | 36.8 | 26.3 | 47.4 | 0 | 4.13 | 4.85 | 38.2 |
| blur-motion-12px | 76 | 10.5 | 0.0 | 21.1 | 0 | 4.30 | 5.08 | 10.5 |
| blur-defocus-1 | 76 | 100.0 | 100.0 | 100.0 | 0 | 4.30 | 5.69 | 100.0 |
| blur-defocus-2 | 76 | 22.4 | 34.2 | 10.5 | 0 | 4.32 | 5.14 | 23.7 |
| blur-defocus-3 | 76 | 1.3 | 0.0 | 2.6 | 0 | 4.12 | 5.00 | 1.3 |
| glare-small | 76 | 89.5 | 79.0 | 100.0 | 0 | 4.17 | 5.03 | 89.5 |
| glare-large | 76 | 44.7 | 21.1 | 68.4 | 0 | 4.02 | 5.16 | 44.7 |
| glare-stripe | 76 | 14.5 | 10.5 | 18.4 | 0 | 4.05 | 5.28 | 17.1 |
| contrast-40% | 76 | 51.3 | 100.0 | 2.6 | 0 | 4.34 | 5.38 | 51.3 |
| contrast-25% | 76 | 19.7 | 36.8 | 2.6 | 0 | 4.26 | 5.05 | 19.7 |
| contrast-15% | 76 | 0.0 | 0.0 | 0.0 | 0 | 4.36 | 5.70 | 0.0 |
| contrast-10% | 76 | 0.0 | 0.0 | 0.0 | 0 | 4.65 | 6.33 | 0.0 |
| dark-0.3 | 76 | 100.0 | 100.0 | 100.0 | 0 | 4.48 | 6.05 | 100.0 |
| dark-0.15 | 76 | 89.5 | 100.0 | 79.0 | 0 | 4.78 | 5.97 | 89.5 |
| dark-0.08 | 76 | 44.7 | 84.2 | 5.3 | 0 | 5.52 | 6.21 | 48.7 |
| small-module-3px | 76 | 98.7 | 100.0 | 97.4 | 0 | 4.45 | 5.53 | 98.7 |
| small-module-2px | 76 | 93.4 | 89.5 | 97.4 | 0 | 4.75 | 6.96 | 93.4 |
| small-module-1.5px | 76 | 25.0 | 7.9 | 42.1 | 0 | 4.68 | 5.91 | 25.0 |
| small-module-1.2px | 76 | 1.3 | 0.0 | 2.6 | 0 | 4.12 | 5.04 | 1.3 |
| angle-0 | 76 | 100.0 | 100.0 | 100.0 | 0 | 4.12 | 5.45 | 100.0 |
| angle-30 | 76 | 50.0 | 100.0 | 0.0 | 0 | 4.29 | 4.92 | 50.0 |
| angle-60 | 76 | 50.0 | 100.0 | 0.0 | 0 | 4.83 | 5.88 | 50.0 |
| curved | 76 | 97.4 | 97.4 | 97.4 | 0 | 4.20 | 4.95 | 97.4 |
| negatives | 76 | - | - | - | 0 | 3.96 | 5.30 | - |
| **HARD** | 1748 | **48.9** | | | 0 | 4.33 | 5.71 | 49.3 |
| **OVERALL** | 2052 | **54.7** | | | 0 | 4.30 | 5.68 | 55.1 |

loadavg_1m during the run: 5.24; 1 thread, repeat 3
### zxing-cpp blackbox samples (`--suite zxing`)
| bucket | n | read % | QR % | C128 % | false | med ms | p95 ms | ours read % |
|---|---|---|---|---|---|---|---|---|
| zxing-code128-1 | 6 | 100.0 | - | 100.0 | 0 | 1.67 | 7.18 | 100.0 |
| zxing-code128-2 | 16 | 100.0 | - | 100.0 | 0 | 0.67 | 0.90 | 100.0 |
| zxing-none-1 | 21 | - | - | - | 0 | 3.46 | 4.93 | - |
| zxing-none-2 | 25 | - | - | - | 0 | 2.26 | 2.95 | - |
| zxing-qrcode-1 | 24 | 100.0 | 100.0 | - | 0 | 0.52 | 2.18 | 100.0 |
| zxing-qrcode-2 | 36 | 91.7 | 91.7 | - | 0 | 0.77 | 2.81 | 94.4 |
| zxing-qrcode-3 | 52 | 100.0 | 100.0 | - | 0 | 0.62 | 1.67 | 100.0 |
| zxing-qrcode-4 | 24 | 62.5 | 62.5 | - | 0 | 0.54 | 0.68 | 66.7 |
| **HARD** | 204 | **92.4** | | | 0 | 0.72 | 3.69 | 93.7 |
| **OVERALL** | 204 | **92.4** | | | 0 | 0.72 | 3.69 | 93.7 |

loadavg_1m during the run: 4.98; 1 thread, repeat 3
The remaining zxing-vanilla misses are almost all the `!` images that zxing's own blackbox test expects to miss (flagged `zxing_expected_fail` in the manifests). The exception is `qrcode-2/28` (find = "sa" only).

### ours vs zxing-vanilla: not an adapter bug
`ours` gains 7 synth images (all QR: blur-motion-8, defocus-2, glare-stripe x2, dark-0.08 x3) and 2 zxing samples. It loses none.
The cause is `se_decode_image` (core/api/api.cpp:141-145): it uses `tryDenoise = true` (zxing's default is false) and
`maxSymbols = 1` (default 255), and the latter also gives ours a lower median (1.5 vs 4.3 ms). Per-image outcomes are otherwise identical.
report.py flags one p95 regression for ours, `zxing-none-2` +19% (2.95→3.5 ms, tryHarder/denoise on code-free frames).

### Reading the table
- The weakest vanilla zxing buckets (where P3/P4 must gain): contrast ≤25% (Code128 is about 0% from 40% down; the global binarisation fails),
  angle-30/60 Code128 0% (row scanning needs bar height ≥ width·tan θ), small-module ≤1.5 px, defocus ≥2, motion ≥8, glare-stripe, dark-0.08 Code128 (5%).
- The P4 gate (≥85% on dark-0.15, glare-large, blur-motion-8px) starts from 89.5 / 44.7 / 36.8.
- One image is 1.3 pts in a quick bucket (76 images). Confirm borderline changes on `--suite full` (370 per bucket).

## How to run
```sh
python3 -m ml.synth --bench quick       # 2052 images, ~2 min on 8 cores (bench/datasets/synth-quick); full: --bench full (9990)
bench/fetch.sh                          # zxing samples -> bench/datasets/zxing-samples (gray PNG + manifests)
bench/run.sh --suite quick [--engine ours]   # build/C-native, 1 thread, --repeat 3, JSON+HTML in bench/out/, diffed vs baseline
python3 bench/report/report.py A.json [B.json] --baseline bench/report/baselines/zxing-vanilla-quick.json --html out.html --fail-on-regression
```
The quick suite takes about 35 s per engine run (1 thread, repeat 3). Pass `--threads N` for read-rate-only runs; latency is then contended.

## ml/synth API (stable, v1.0; full doc in ml/synth/README.md)
- `render_sample(rng, symbology, conditions, size=(W,H)) -> (uint8[H,W], [ {symbology, text, text_escaped, gs1, quad[[x,y]*4] TL,TR,BR,BL without quiet zone, module_px, angle_deg, version/ec | n_modules} ])`. Negatives return `[]`.
- `CONDITIONS` (27 buckets, docs/07 names + `clean` + `negatives`), `BENCH_BUCKETS`, `DEFAULTS`, `random_conditions(rng, size)` (docs/05 training mix, for agent F).
- `make_bench_set(out_dir, seed, suite)`, `contact_sheet(bucket_dir, png)`. Encoders: `encode_code128` (A/B/C DP switching + SHIFT, mod-103, GS1 FNC1), QR via segno 1.6.1 (BSD-3, installed --user).
- Determinism: per image `SeedSequence([seed, crc32(bucket), sym, idx])`.
- Bucket semantics: `angle-N` = in-plane rotation ±N° + tilt N/3°. `dark-x` = exposure x with a photon model (600 e⁻ full scale, read noise 2.5 e⁻, AE gain ≤4x, ISP NR + banding at high gain). `contrast-x%` = print contrast signal. `small-module-x` = fixed px/module.

## se-bench
`bench/cli/`: an engine adapter interface (`src/engine.h`, `EngineRegistrar`), `zxing-vanilla` (formats QR|Code128, defaults; TextMode Plain, then the bench escapes controls zxing-style), and `ours` (C ABI `se_decode_image`, stages from `se_telemetry.stage_ms`, built only `if(TARGET se_api)`). Images load through vendored stb_image v2.30 (public domain).
Metrics per bucket and per symbology: read rate, false reads / rate, mean/median/p95, `--per-stage` log2 histograms, a `hard` aggregate, and a per-image list. The JSON records `loadavg_1m`, and report.py warns when it exceeds the core count.

## Realism check (contact sheets: bench/report/contact-sheets/<bucket>.png, 27 files)
I reviewed clean, dark-0.08, glare-large, glare-stripe, blur-motion-12, small-module-1.2, curved, negatives and contrast-10.
Dark frames show photon (Poisson) grain with ISP-correlated noise, not plain darkening. Glare saturates with soft falloff. Contrast-10% is faint but visible to a person.
Tuning I made after looking: a higher default print contrast (0.75–0.93), fewer photons (600 e⁻), glare sized by sqrt(code area) so long Code128 isn't wiped out, softer/narrower stripes, and shorter GS1 payloads (≤222 modules).

## Known gaps
- Curvature is mild and barely visible in crops (orthographic wrap + homography, not a full 3D cylinder projection). `curved` is near clean for zxing (97%).
- `blur-motion-12` / `defocus-3` / `small-1.2` / `contrast-10` may be close to the information limit for some samples. They are meant as stretch buckets.
- No JPEG/video-codec artefacts in the bench buckets (jpeg_q is available for training). No moiré/screen bucket, no multi-frame clips (P2.6 is owner-recorded).
- Academic sets were not downloaded. None has both QR/Code128 decode ground truth and confirmed commercial-use terms (see bench/datasets/LICENSES.md; ParcelBar and InventBar, CC BY 4.0 per index, are the best candidates and need manual confirmation).
- The bench measures stills only (no `se_process_frame` / temporal path). `--ml-only` (docs/05) is not implemented.
- The p95 gate is sensitive to host load. Run with the machine quiet; the JSON records the load.

## Requests
- **Coordinator:** `.gitignore` ignores `bench/datasets/`, which hides `bench/datasets/LICENSES.md`. Please add `!bench/datasets/LICENSES.md`.
- **Agent A:** for still-image parity with the baseline, consider documenting that `se_decode_image` uses tryDenoise and maxSymbols = 1 (it is a +0.4 pt read-rate difference from vanilla). Linking `se_api` propagates `-fno-exceptions` PUBLIC to consumers; se-bench works around this with `-fexceptions` on its zxing adapter.
- **Agents D/E:** `bench/run.sh --suite quick --engine ours` (builds SE_MODULES=all). For quick iteration add `--buckets dark-0.15,glare-large`.

## Wave 7 (agent C): Code 128 glare polarity flip (Qr_glare 52-20 / 55-55)
Build build/C-native. Scratch tools: scratchpad/C/tool (cr = clip_replay + env RECT/ERAS/DBG, clipdiag + RECT).
- New flag `detail::g_c128Rectify` (default 0). Off = old behaviour (only diff: beamPass also records ckN/ckStart).
- rectifyProfile: paper level = line fit (seed: hist mode; mode above median if mode in darkest third) + per-block
  local paper; light runs above paper (<= ~5 modules, peak > 2 band) folded 2R - p -> all bars dark. Needs >= 3%
  light-bar and dark-bar samples, else no-op.
- Rectified variant per line (rv=1): line resampled widened by candidate len each side (localizer covers dark part
  only), glare mask ignored; only on code-like cands (partial >= 3 sym), max 5 lines/call.
- Accumulator (flag only): N vote from checksum-failed complete structures (stop..start + QZ) when no anchor geometry;
  per-side anchor consensus (votes only from anchors within 2 units of the best-supported anchor). ckStart votes
  tried + dropped (gave wrong start A).
- Test: "code128 glare polarity flip" (synthetic light bars on 60%, cand on dark part): off no read, on reads.
- Debug: cand geometry, rectify stats, anchor, rprof (DBG>=4), acc pos lists, timeUp line.

Results (real clips, live):
- 55-55, budget 200 NODROP: all positions decisive except pos 3 (Q=49 almost never read; transition bar half
  dark/half light). Reads LVQG42389 when pos 3 ends undecided (erasure path 5): 1 of 3 runs; budget 30: 1 of ~8
  runs (f28 / f20). Wrong: 0.
- 52-20: pos 1-4 (start side) now read via fold, pos 7-10 from stop; pos 5 weak, pos 6 ('2'=18) never read -> NO.
- Budget 30 is the limiter: rv=1 costs ~1.7x per candidate (cands/clip 253 -> 147-192), more timeUps, accum
  skips timed-out calls. Machine load 40-100 during all runs: live numbers noisy.
- Blocker: transition symbol is never read by any line/frame -> checksum solve unverifiable (seen>=2 rule). Next:
  model-fit verification of the checksum-solved symbol against the edges with the module grid anchored from both sides.

Gates: test_decode1d 18/18 (new test incl). ctest full: test_api live-budget check (api_test:300) failed once at
load 97 (known flaky, X). Soak RECT=1 seeds 20261206-08: started, NOT finished at handback. WASM simd-st and quick
bench A/B: NOT run. Flag stays default 0.

## Requests
- Coordinator: finish soak RECT=1 (scratchpad/C/tool/soak_rect.txt), WASM simd-st + quick A/B before any default flip.
- Soak RECT=1 seed 20261208 (100k, clipdiag 30 ms, 3 thr): 2 false. clip 1101 = zxing ROI src4 (known, not C128).
  clip 2549 f5 = path 4 accumulator, fake-code128 no-stop: X's fix holds with flag off, so with the flag on the
  new N vote (from failed-checksum reads) or the anchor-agreement filter most likely lets it through again. FLAG NOT SAFE: keep default 0. Fix
  before any flip: require stop-anchor geometry (>= 2 lines) also for the checksum-failed-read N vote.
