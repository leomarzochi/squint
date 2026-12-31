<p align="center">
  <img src="docs/assets/logo.svg" width="120" alt="Squint logo">
</p>

<h1 align="center">Squint</h1>

<p align="center">
  <strong>A WebAssembly QR Code and Code 128 scanner that reads what other scanners squint at.</strong><br>
  It is built for motion blur, glare, low contrast, tiny codes and low light on low-end phones.
</p>

<p align="center">
  <img alt="License: Apache-2.0" src="https://img.shields.io/badge/license-Apache--2.0-blue">
  <img alt="Status: pre-1.0" src="https://img.shields.io/badge/status-pre--1.0-orange">
  <img alt="WASM SIMD128" src="https://img.shields.io/badge/WASM-SIMD128-654ff0">
  <img alt="Symbologies" src="https://img.shields.io/badge/codes-QR%20%7C%20Code%20128-0f172a">
  <a href="https://github.com/leomarzochi/squint/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/leomarzochi/squint/actions/workflows/ci.yml/badge.svg"></a>
</p>

---

## Live demo

<p align="center">
  <a href="https://leomarzochi.github.io/squint/"><img src="docs/assets/demo-qr.svg" width="160" alt="QR code that opens the live demo"></a><br>
  <strong><a href="https://leomarzochi.github.io/squint/">leomarzochi.github.io/squint</a></strong>
</p>

1. Scan the code above with your phone, or open the link on any device with a camera.
2. Tap **Start camera** and allow access.
3. Point it at a QR code or a Code 128 barcode. Try a wrinkled, blurred or badly lit one.

Everything runs in the browser: no image leaves the device. GitHub Pages cannot send the headers that threads need, so the demo uses the single-threaded build.

## What it is

Browser scanners do well on sharp, well-lit codes. Real camera frames are often blurred, washed out by glare, or dark. Squint is a C++20 core compiled to WebAssembly SIMD that adds its own preprocessing, localization, grayscale decoders and multi-frame fusion on top of [zxing-cpp](https://github.com/zxing-cpp/zxing-cpp). Everything runs in a Web Worker, so the page stays responsive. A small TypeScript wrapper handles the camera, the worker and the results.

**Good fit if** you scan QR codes or Code 128 labels from a phone camera and your frames are often imperfect. **Not a fit if** you need other symbologies (EAN, Data Matrix, PDF417, ...) or several codes per frame: v1 reads QR and Code 128, one code at a time ([scope](docs/00-v1-scope.md)).

**Status: pre-1.0** (wrapper version 0.3.0, see [CHANGELOG.md](CHANGELOG.md)). `@leomarzochi/squint` is **not published on npm yet** (`npm view` returns 404 on 2026-12-30), so build from source. Nothing has been verified on a real phone fleet yet.

## Features

- **Hard-frame pipeline.** Frame stats, CLAHE / Sauvola contrast recovery, Wiener deblur along the scan direction, glare masks fed into Reed–Solomon erasure decoding, and sub-pixel grayscale 1D readers.
- **Temporal fusion.** A tracker carries regions across frames. QR codeword confidences are fused across frames as glare moves. Weak reads are confirmed over 2 frames.
- **Tiny ML localizer.** An int8 CNN (about 100k parameters) runs on hand-written WASM SIMD kernels, with classic finder-pattern and structure-tensor fallbacks. It needs no ONNX Runtime or TF.js.
- **Deadline scheduler.** Each frame has a budget. Expensive cascade steps can be preempted and resume on the next frame.
- **Three builds, picked at runtime.** `simd-mt` uses SIMD with threads (needs COOP/COEP). `simd-st` uses SIMD on a single thread. `scalar-st` is the fallback for browsers without SIMD.
- **Camera control.** Exposure compensation and torch suggestion in low light, without dropping below 15 fps.

## Quick start

Run the demo locally (camera needs HTTPS or localhost; to only try it, use the [live demo](https://leomarzochi.github.io/squint/)). The engine must be built first, which needs the toolchain below:

```sh
wasm/build.sh simd-st        # builds dist/engine/ (needs Emscripten, see "Building from source")
cd demo && npm ci && npm run dev
```

Use it from code (the package is not on npm yet; after you build it, `npm pack` in `js/` gives an installable tarball):

```ts
import { createScanner } from '@leomarzochi/squint';

const scanner = await createScanner({ symbologies: ['qr', 'code128'], torch: 'auto' });
scanner.on('result', (r) => console.log(r.symbology, r.text));
await scanner.attach(document.querySelector('#camera')!); // a <video> or a container element
// later: await scanner.destroy();
```

The package README is [js/README.md](js/README.md) (serving the files, headers, CSP). The full API is in [docs/08-public-api.md](docs/08-public-api.md). Framework setup (Vite, Webpack 5, Next.js) is in the [integration guide](docs/10-integration-guide.md).

## Building from source

Needs CMake ≥ 3.24, Ninja, Emscripten (latest) and Node 20. These are the commands CI runs.

```sh
# native build + unit tests
cmake --preset native-release
cmake --build build/native-release && ctest --test-dir build/native-release

# WASM engine (simd-st, simd-mt, scalar-st) into dist/engine/
wasm/build.sh

# JS wrapper: typecheck, tests, build, size budget (run after wasm/build.sh)
cd js && npm ci && npm run typecheck && npm test && npm run build && npm run size
```

`npm test` and `npm run typecheck` work without the engine build; `npm run build` copies the engine and fails without it. Benchmark: `bench/run.sh --suite quick` (the synthetic datasets are generated locally, not in git).

## Numbers

Measured on 2026-12-30 on one Intel i7 Mac (native build for read rates, `main` branch). Not measured on phones.

| What | Result | Source / conditions |
|---|---|---|
| Engine WASM, gzip | simd-st **277,053 B**, scalar-st 262,787 B, simd-mt 284,083 B | `npm run size` budget is 280 KB each (was 398 KB for simd-st before the P8 size work) |
| JS wrapper, gzip | about 31.5 KB (budget 35 KB) | `npm run size` |
| Synthetic quick suite | 1700 of 1976 read as stills, 1630 read live (each still fed twice) | `bench/run.sh --suite quick`; generated hard frames, not real photos |
| zxing-cpp test samples | 155 of 158 stills, 144 live | `bench/datasets/zxing-samples` |
| False reads | 0 in 240,000 generated frames without codes (200,000 at 640x360, 40,000 at 1280x720) | `se-bench --soak-deterministic` |

Against vanilla zxing-cpp, the older scoreboard of 2026-12-08 ([bench/report/SCOREBOARD.md](bench/report/SCOREBOARD.md)) shows 81.8% vs 48.9% on the synthetic quick suite's hard buckets (stills, loaded machine, tree of that date), and 98.7% vs 92.4% on the zxing samples. It is not regenerated for the current tree. Synthetic frames favor what the pipeline was tuned for, so treat real-world rates as lower.

## Known limits

- Only QR and Code 128, one code at a time.
- Strong glare and foil often fail: 8 of 11 real hard clips (recorded on one phone) are not read. A QR code on a foil wrapper now reads in about 0.3 s median, up to 0.8 s, and a badly wrinkled QR label in about 0.1 s median, up to 1.5 s (one clip each, desktop, live budget); blurred frames of foil codes still fail. A badly worn Code 128 label reads in about 0.3 s median, up to 1.8 s (one clip, desktop, live budget).
- Slow-phone numbers are simulated by scaling the clock, not measured on devices.
- The false-read soak was not run at 1920x1080 on the current build.
- The `simd-mt` and `scalar-st` builds are tested less than `simd-st`.

## Repository layout

| Path | Contents |
|---|---|
| `core/` | C++ engine: `frame`, `preprocess`, `localize`, `decode1d`, `decode2d`, `ml`, `track`, `sched`, `api` |
| `wasm/` | Emscripten bindings and build variants |
| `js/` | TypeScript wrapper, worker, camera controller (the npm package) |
| `ml/` | Localizer training (PyTorch), synthetic data, int8 exporter |
| `bench/` | Native CLI harness, browser replay harness, reports |
| `demo/` | Vite demo app with a telemetry overlay |
| `third_party/` | Vendored zxing-cpp (patches listed in `third_party/PATCHES.md`), SIMDe |
| `docs/` | Design docs (see below) |

## Design docs

| # | Doc | Contents |
|---|---|---|
| 00 | [v1 scope](docs/00-v1-scope.md) | **QR + Code 128 only, single code, Apache-2.0.** Overrides the other docs |
| 01 | [Tech decisions](docs/01-tech-decisions.md) | Stack choices, rejected alternatives, ADRs |
| 02 | [Architecture](docs/02-architecture.md) | Modules, threads, data flow |
| 03 | [Camera & frames](docs/03-camera-and-frames.md) | getUserMedia constraints, frame ingest, low-light control, tiering |
| 04 | [Vision pipeline](docs/04-vision-pipeline.md) | Algorithms for blur, glare, low contrast, small codes |
| 05 | [ML localizer](docs/05-ml-localizer.md) | Tiny CNN, data, training, int8 kernels |
| 06 | [Performance](docs/06-performance.md) | Budgets, scheduler, build flags, memory |
| 07 | [Benchmark & QA](docs/07-benchmark-and-qa.md) | Datasets, metrics, harness |
| 08 | [Public API](docs/08-public-api.md) | TypeScript contract and worker protocol |
| 09 | [Roadmap & tasks](docs/09-roadmap-tasks.md) | Phases P0–P8 with acceptance criteria |

## Contributing

Most development so far was done by coding agents working phase by phase. Their rules are in [AGENTS.md](AGENTS.md) and per-task notes are in `status/`. The roadmap is [docs/09-roadmap-tasks.md](docs/09-roadmap-tasks.md).

## License

[Apache-2.0](LICENSE). Bundled third-party code and its licenses are listed in [NOTICE](NOTICE): zxing-cpp (Apache-2.0, patches in [third_party/PATCHES.md](third_party/PATCHES.md)), SIMDe (MIT, native builds only) and doctest (MIT, tests only).
