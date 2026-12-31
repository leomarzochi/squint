# Agent I (bench, QA, docs), wave 2: status

Owned: bench/ (incl. bench/web), ml/synth/, js/, demo/, docs/, README.md. Build dirs: build/I-native (all modules),
build/I-native-ml (common;ml). Nothing committed.

## Headline (engine 0.2.0, ABI 2, G final; full table: bench/report/SCOREBOARD.md)
| suite | zxing hard | ours hard | Δ | buckets < zxing | false ours/zx |
|---|---|---|---|---|---|
| synth-quick (2052) | 48.9 | 75.6 | +26.7 | 0 | 0 / 0 |
| synth-full (9990) | 49.0 | 76.3 | +27.3 | 0 | 0 / 3 |
| zxing samples (204) | 92.4 | 98.1 | +5.7 | 0 | 0 / 0 |
- P3 gate met. P4 gate not met: dark-0.15 100, glare-large 75.0, blur-motion-8 55.3 (quick).
- Still-mode latency (se_decode_image, no deadline): median 3.4 ms, p95 174 ms vs zxing 4.3 / 5.7 (load 3–5).
  report.py flags p95 on most buckets: justified (still = full cascade). No read-rate or false-read flags.
- HTML: bench/report/ours-vs-zxing-{quick,full,zxing}.html. Baselines added: bench/report/baselines/zxing-vanilla-full.*.

## False-read soak (se-bench --soak, 640x360, 30-frame clips, 8 negative kinds)
- zxing-vanilla 200k: **25 wrong** (4 clips: 3 fake-code128 bad checksum, 1 fake-qr), 1.25e-4/frame.
- ours-live 200k (30 ms budget): **1 wrong** (5e-6/frame), 285 s at 4 threads, load 18–28.
  - clip 613 (seed 20261127) fake-code128 no-stop → code128 `63@_;`, D decoder, level 0, source raw, conf 0.60.
    Reproduces in still mode (3/30 frames). PGM: bench/out/soak-fails-ours/. Repro: `se-bench --soak-repro 613`.
- ours-live 800k (seed 20261128, toward 1M): **killed at 59 min** (> 1 h rule; slower than the 200k run, no progress
  output with --quiet). JSON lost. Its dumps held 2 more false reads: clips 381, 685, same signature (no-stop, D L0
  raw, conf 0.60, 8–9 chars). PGM: bench/out/soak-fails-ours-seed2/. 1M not reached.
- **All 3 ours false reads = one bug class:** Code128 without a stop pattern, conf 0.60. Fix it, then re-run 1M
  (drop --quiet to see progress).
- Positive control (valid checksum) reads 29/100 clips with zxing → renderer OK.

## Browser replay (headless Chrome, real worker + WASM, auto = simd-mt), 0 wrong reads both
- synthetic (B, 7): ours 7/7, zxing 7/7. f2fr equal or better (code128-tilt 24 vs 26). Median 0.9–3 ms vs 2.4–3.9.
- hard (new, 7, bench/web/clips/hard): ours 6/7, zxing 5/7.
  - ours wins code128-dim-noise (f2fr 1, zxing miss). Both miss code128-moving-glare (needs 1D multi-frame).
  - ours later on blur sweeps: qr-motion-sweep 9 vs 7, qr-dim-noise-shake 9 vs 8, code128-motion-sweep 7 vs 8 (better).
    Cause: 20–34 ms/frame median on blurry frames → 12–25 dropped frames (zxing 4–5 ms, 0–1 drops). Load 2→32.
- Results: bench/web/results/replay-wave2-{synthetic,hard}.json.

## Done
- Roadmap ticks + one-line metrics (docs/09), owner-only items marked. docs/08: B's TS additions, A's as-built ABI,
  ABI v2. docs/03: tier thresholds in se_bench_tier units.
- Escaping check: C baseline correct (0 false on 12k images except 3 real zxing misreads). D's 82% = zxing default
  TextMode::HRI renders GS1 as "(01)…" (7/38 clean C128 are GS1). No baseline regen needed.
- Bench found a bug of its own: the per-image record kept the FIRST text, which hid a wrong result next to a correct
  one. It now records every wrong text. zxing-vanilla has 3 such Code128 misreads on synth-full.
- se-bench: `--ml-only` (recall 96.8% @ 0.37 FP/frame quick, matches F's 96.7/0.36; latency was measured at load 37,
  so it is unreliable), `--soak`, `--soak-repro`, `--soak-positive-control`, `ours-live` adapter (se_process_frame).
- synth-full generated: 9990 images, 527 s at 4 workers.
- bench/report/scoreboard.py → SCOREBOARD.md.
- Hard clips: gen-synthetic-clips.mjs `--set hard` (7 clips, 60 frames).
- JS (ABI 2): binding picks the v1/v2 layout from se_abi_version(). Writes min_len_qr and the cooldown (JS 0 → -1).
  Reads level/source/candidates (normalized → px)/tracks/steps/flags. ready.engineConfirms → main skips
  DuplicateFilter (kept only for comparators). FocusKicker.lowSharpness (0.15, engine 0..1). se_bench_tier =
  12.6 ms desktop → thresholds high < 20 / low > 45, JS placeholder scale 1.56, cache key v2. Frame buffer
  is re-fetched every frame (already).
- Fixed a load-flaky real-engine test: one 33 ms live frame can hit the ABI-2 deadline, so it now uses budget 1000.
- npm test 71/71 (was 62; +9 ABI-2/tier/kicker/result tests, incl. a real-dist ABI-2 test). tsc clean for js, demo,
  bench/web. npm run build passes for all three.

## Requests
- **H (decode1d):** Code128 accepted without a stop pattern (soak clips 613 / seed2 381, 685). Require stop + quiet zone, or
  a margin, for conf < 0.7 reads.
- **G:** live mode: require 2-frame agreement (same track) for Code128 conf < 0.7 before emitting. On blurry frames
  the 33 ms budget is spent → frame drops → later first read than zxing on sweeps. Gate the heavy steps on
  sharpness/motion or cap the budget while the frame is blurry and motion is high.
- **Owner:** device pass for the tier thresholds (A53 se_bench_tier), fps gate, real clips (P2.6).
