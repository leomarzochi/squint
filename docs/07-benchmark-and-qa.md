# 07: Benchmark & QA

[← Index](../README.md)

No algorithm change is accepted without numbers. The benchmark exists before the engine improvements (P2 comes before P3).

## Datasets (`bench/datasets/`, gitignored, fetched by `bench/fetch.sh`)
1. **Public stills:** the zxing-cpp blackbox test images (in its repo), plus academic barcode sets (e.g. the Muenster and ArTe-Lab 1D sets, and the WWU Muenster QR sets). Check each license and record it in `bench/datasets/LICENSES.md`.
2. **Synthetic hard set** (`ml/synth --bench`, fixed seed, about 10k images). It is bucketed:
   - `blur-motion-{2,5,8,12}px`, `blur-defocus-{1,2,3}`
   - `glare-{small,large,stripe}`
   - `contrast-{40,25,15,10}%`
   - `dark-{0.3,0.15,0.08}` (photon-noise model)
   - `small-module-{3,2,1.5,1.2}px`
   - `angle-{0,30,60}`, `curved`
3. **Real video clips** (the most important set): at least 150 clips of 3–8 s, recorded on the 3 reference low-end phones through the demo's record mode. The raw Y planes are written to `.y4m` or a WebM lossless capture, and each clip carries metadata (device, lux, code type, condition tags). Conditions covered: a dim warehouse (< 50 lux), glossy packaging under a ceiling light, a crumpled bag, a small code on a pharmacy box, a screen (moiré), a distance of 1 m+, and handheld motion.
4. **Negative set:** at least 1M frames with no codes, to measure the false-read rate (soak test). These are video of text, textures, fabrics and grids.

## Metrics (per bucket, per engine)
| Metric | Definition |
|---|---|
| Read rate | images (or clips) with the correct decode ÷ total |
| Frames-to-first-read | for clips: index of the first correct result |
| Time-to-first-read | the same, in ms of replay time at the native fps |
| False-read rate | wrong-content results ÷ all results (target < 1e-5) |
| Latency | median and p95 ms per processed frame, per stage |
| Throughput | processed fps on device |

## Harnesses
- **Native CLI** (`bench/cli`): `se-bench --suite {quick,full} --engine {ours,zxing} --out report.json`. Runs in CI on every PR (the `quick` suite is about 2k images and takes under 2 min).
- **Browser harness** (`bench/web`): replays clips through the *real* worker and WASM at the recorded fps, using a canvas `captureStream()` as a fake camera feeding `MediaStreamTrackProcessor`. It runs on the devices via Playwright on Android (`adb` + Chrome remote debugging), or by hand.
- **Comparators:**
  Open-source projects only. Commercial SDKs are not benchmarked, because their license terms on benchmarking are unclear.
  - `zxing-wasm` (vanilla zxing-cpp in WASM): the baseline.
  - ZBar (`@undecaf/zbar-wasm` 0.11.0, LGPL-2.1+, so a bench devDependency only and never bundled into `js/`): QR + Code 128.
  - `jsQR` 1.4.0 (Apache-2.0): QR only.
  - `@ericblade/quagga2` 1.14.1 (MIT): Code 128 only.
  - On stills they run through `bench/web/scripts/run-stills.mjs` (`node scripts/run-stills.mjs --engine zbar-wasm|zxing-wasm|jsqr|quagga2 --suite quick|zxing`), which writes the same JSON as `se-bench`. Single-symbology engines only see their own symbology (plus negatives); the other symbology is n/a, not a miss.
- **Report** (`bench/report`): an HTML table of buckets × engines, with diffs against the main branch and a regression flag (above 2% read rate or above 5% p95).

## Acceptance gates
| Phase | Gate |
|---|---|
| P1 | live decoding ≥ 15 fps on tier-low with the vanilla zxing path |
| P3 | ≥ vanilla zxing on **every** bucket; +15 pts overall on the hard synthetic buckets |
| P4 | ≥ 85% read rate on the `dark-0.15`, `glare-large`, `blur-motion-8px` buckets; clip TTFR p50 ≤ 600 ms in the dim set |
| P5 | ML localizer recall ≥ 95% at ≤ 0.5 FP per frame on the hold-out real frames; total latency within budget |
| P6 | beat every open-source comparator on every hard real-clip bucket, with ≥ 85% read rate on the hard real clips; false-read < 1e-5 on the 1M negatives; all size and latency budgets met on all reference devices |

## Testing pyramid
- C++ unit tests per kernel and algorithm (SIMD vs scalar parity, synthetic known-answer images).
- Golden tests: `core/tests/data/*.png` with expected decodes, run in native and WASM (Node).
- TS: Vitest for the protocol, tiering and camera-constraint logic (mocked).
- E2E: Playwright on desktop Chrome with a fake camera (`--use-file-for-fake-video-capture=clip.y4m`), plus manual device runs per phase.
