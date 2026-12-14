# bench/: native benchmark harness

Written by agent C (wave 1). Owner from wave 2: agent I, including `bench/web/`. Spec: docs/07.

| Path | What |
|---|---|
| `fetch.sh` | Prepares `datasets/zxing-samples/` from the vendored zxing-cpp blackbox samples. `--synth` / `--synth-full` also generate the synth sets |
| `datasets/` | gitignored data. `LICENSES.md` holds the license review of every public set |
| `cli/` | `se-bench`, the native C++ CLI (adapters: `zxing-vanilla`; `ours` and `ours-live` when target `se_api` exists). Also `--ml-only` and `--soak` |
| `run.sh` | builds `build/C-native`, generates the suite if it is missing, runs it, writes JSON + HTML diffed against the baseline |
| `report/report.py` | JSON → HTML (buckets × engines), baseline diff, regression flags |
| `web/scripts/run-stills.mjs` | still-image runner for the open-source comparators (`zbar-wasm`, `zxing-wasm`, `jsqr`, `quagga2`) in headless Chrome; same JSON as se-bench |
| `report/baselines/` | baselines: `zxing-vanilla-{quick,full,zxing-samples}.json` (+ .html), `<comparator>-{quick,zxing-samples}.json` |
| `report/scoreboard.py` → `report/SCOREBOARD.md` | the short markdown scoreboard (ours vs zxing per bucket, gates, soak, replay, ML) |
| `report/contact-sheets/` | one PNG per synth bucket (top: full frames at 1/2 scale; below: native crops at 2x nearest) |

## Quick start
```sh
python3 -m ml.synth --bench quick          # ~2 min, 2052 images -> bench/datasets/synth-quick
bench/fetch.sh                             # zxing samples -> bench/datasets/zxing-samples
bench/run.sh --suite quick                 # zxing-vanilla, diffed against the baseline
bench/run.sh --suite quick --engine ours   # builds SE_MODULES=all so se_api is linked
bench/run.sh --suite zxing --engine ours
```
The report lands in `bench/out/<engine>-<suite>.{json,html}`. To gate a change, run
`python3 bench/report/report.py bench/out/ours-quick.json --baseline bench/report/baselines/zxing-vanilla-quick.json --fail-on-regression`.

## se-bench
```
se-bench --suite quick|full|zxing|<dir> --engine zxing-vanilla|ours [--out report.json]
         [--per-stage] [--threads N] [--repeat N] [--limit N] [--buckets a,b] [--datasets DIR] [--quiet]
```
- Each image is loaded with stb_image (PNG/JPEG/PGM) as Y8 and passed to `Engine::decode` (`cli/src/engine.h`). To add an
  engine, add one `.cpp` with an `EngineRegistrar`.
- A read is **correct** when a result has the expected symbology and its text, escaped zxing-style (`\x1d` → `<GS>`),
  equals the manifest's `text_escaped`. Every other result is a **false read** (on negatives, every result is one).
- Metrics per bucket and per symbology: read rate, false reads, false-read rate (false ÷ all results), mean/median/p95 ms.
  `--per-stage` adds the engine's stage timings (zxing: one stage; ours: from `se_telemetry.stage_ms`) with log2 histograms.
  `hard` aggregates every bucket except clean, angle-0, small-module-3px and negatives.
- Latency is the wall time of `decode()`. `--repeat N` keeps the fastest of N runs per image. run.sh uses 1 thread and
  `--repeat 3`. The JSON records `loadavg_1m`. If it is above the core count, latency numbers are noise (other agents' builds),
  and report.py warns about it.
- The JSON also lists every image: `[bucket/file, ok, ms, n_false, wrong?]`, where `wrong` is `"sym:text | ..."` for every
  WRONG result. A wrong result next to a correct one on the same image is still a false read: zxing-vanilla returns up to
  255 symbols and produces 3 such Code128 misreads on synth-full.
- **Text escaping (checked in wave 2):** zxing-vanilla uses `TextMode::Plain`, then the bench escapes controls. That matches
  `ml/synth`'s `text_escaped` on every image: 0 false reads over 2052 + 9990 images apart from the 3 real misreads above,
  and the easy-bucket control-character and GS1 items read 9/9 and 56/57. A harness that keeps zxing's default
  `TextMode::HRI` renders GS1 as `(01)...` and undercounts. That was the 82% vs 100% Code128 "clean" gap in status/D.md
  (7 of the 38 clean Code128 items are GS1).
- `ours-live` drives `se_process_frame` (live path: budget, tracker, confirmation, fusion). For stills each image is an
  unrelated frame. Use it for the soak.
- `--soak-deterministic` (with `--threads 1`) removes the deadline and the blurry-frame budget cap, the only wall-clock
  dependences, so a soak gives the same reads on every run (checked with `--soak-positive-control`). It is not the live
  timing path: use the default 30 ms budget for latency numbers.

## `--ml-only`: localizer recall, FP per frame and latency (core/ml)
```
se-bench --ml-only --suite quick|full|<dir> [--threads N] [--repeat N] [--out ml.json]
```
Runs `se::ml::resizeTo160x120` + `runLocalizer` (needs `SE_MODULES` containing `ml`). The matching rule is
`ml/localizer/evaluate.py`'s: a candidate is a true region if ≥ 30% of it lies on the GT code; a GT code is recalled if
one candidate covers ≥ 50% of its visible area. It reports, per bucket, recall and FP/frame at the shipped operating
point (`min_score` from weights_v1.h), candidates per frame, and latency. The JSON adds a `min_score` sweep for the
recall vs FP trade-off.

## `--soak`: false-read soak on generated negatives (P6.4)
```
se-bench --soak 200000 --engine ours-live --threads 4 [--soak-clip 30] [--soak-size 640x360] [--soak-seed 20261127]
         [--soak-kinds text,texture,fabric,grid,stripes,fake-code128,fake-qr,mixed] [--budget-ms 30]
         [--soak-dump DIR] [--out soak.json]
se-bench --soak-repro CLIP[:FRAME] [--soak-seed S] --soak-dump DIR     # regenerate a reported clip as PGM
se-bench --soak 3000 --soak-kinds fake-code128 --soak-positive-control  # renderer check: valid checksums must read
```
`cli/src/negatives.cpp` renders 30-frame clips that drift slowly with fresh sensor noise. Each clip gets a random
illumination ramp and, at random, glare, defocus or motion blur, and low contrast. The kinds:
- **text:** random 5x7 glyphs.
- **texture:** value noise and binary camouflage.
- **fabric:** plaid, herringbone, weave, corduroy.
- **grid:** lines, checkerboard, random module fields, tiles, halftone dots.
- **stripes:** random barcode-like bars with quiet zones, gratings, chirps, random stripes.
- **fake-code128:** real Code 128 patterns with a guaranteed wrong checksum, missing stop, or fragment.
- **fake-qr:** 3 finders + timing + alignment + a valid BCH format word + random data, two-finder, or finder soup.
- **mixed:** a packaging-like composite.

Every result is a wrong-content read. Clip `c` is seeded from `(seed, c)`, so reported clips reproduce exactly. The
positive control reads 29/100 clips with zxing, so the fake-Code128 renderer is readable.


## Regression rule (AGENTS.md)
Read rate −2 pts, **or** p95 +5% (and +0.5 ms absolute), **or** new false reads, on any bucket. With 76 images per quick
bucket, one image is 1.3 pts, so a 2-image swing is flagged. Use the full suite (370 per bucket) to confirm a borderline change.
