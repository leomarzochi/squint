<p align="center">
  <img src="docs/assets/logo.svg" width="120" alt="Squint logo">
</p>

<h1 align="center">Squint</h1>

<p align="center">
  <strong>A WebAssembly QR Code and Code 128 scanner that reads what other scanners squint at.</strong><br>
  It handles motion blur, glare, low contrast, tiny codes and low light, and stays fast on low-end phones.
</p>

<p align="center">
  <img alt="License: Apache-2.0" src="https://img.shields.io/badge/license-Apache--2.0-blue">
  <img alt="Status: pre-release" src="https://img.shields.io/badge/status-pre--release-orange">
  <img alt="WASM SIMD128" src="https://img.shields.io/badge/WASM-SIMD128-654ff0">
  <img alt="Engine size" src="https://img.shields.io/badge/engine-~400%20KB%20gz-2dd4bf">
  <img alt="Symbologies" src="https://img.shields.io/badge/codes-QR%20%7C%20Code%20128-0f172a">
  <a href="https://github.com/leomarzochi/squint/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/leomarzochi/squint/actions/workflows/ci.yml/badge.svg"></a>
</p>

---

## Why

Browser scanners do well on sharp, well-lit codes. Real camera frames are often blurred, washed out by glare or dark. Squint is built for those frames. It has a C++20 core compiled to WebAssembly SIMD. That core adds its own preprocessing, localization, grayscale decoders and multi-frame fusion on top of [zxing-cpp](https://github.com/zxing-cpp/zxing-cpp). All of it runs in a Web Worker, so the page stays responsive.

## Results

These come from the synthetic hard-frame benchmark (quick suite, still images, native build). Full tables are in [bench/report/SCOREBOARD.md](bench/report/SCOREBOARD.md).

| Metric | zxing-cpp (vanilla) | Squint |
|---|---|---|
| Read rate, hard buckets | 48.9% | **81.2%** |
| Read rate, all buckets | — | **83.4%** |
| Motion blur 8 px | 36.8% | **84%** |
| Contrast 10% | — | **24%** (from 3%) |
| False reads, 1M empty live frames | — | **0** (< 3e-6/frame) |

On-device gates (≥ 15 fps on Cortex-A53-class phones) are still being verified.

## Features

- **Hard-frame pipeline.** Frame stats, CLAHE / Sauvola contrast recovery, Wiener deblur along the scan direction, glare masks fed into Reed–Solomon erasure decoding, and sub-pixel grayscale 1D readers.
- **Temporal fusion.** A tracker carries regions across frames. QR codeword confidences are fused across frames as glare moves. Weak reads are confirmed over 2 frames.
- **Tiny ML localizer.** An int8 CNN (about 100k parameters) runs on hand-written WASM SIMD kernels, with classic finder-pattern and structure-tensor fallbacks. It needs no ONNX Runtime or TF.js.
- **Deadline scheduler.** Each frame has a budget. Expensive cascade steps can be preempted and resume on the next frame.
- **Three builds, picked at runtime.** `simd-mt` uses SIMD with threads (needs COOP/COEP). `simd-st` uses SIMD on a single thread. `scalar-st` is the fallback for browsers without SIMD.
- **Camera control.** Exposure compensation and torch suggestion in low light, without dropping below 15 fps.

## Quick start

```ts
import { createScanner } from 'web-scan-engine';

const scanner = await createScanner({
  symbologies: ['qr', 'code128'],
  torch: 'auto',
});

scanner.on('result', (r) => console.log(r.symbology, r.text));
await scanner.attach(document.querySelector('#camera')!);
// later: await scanner.destroy();
```

The package README is [js/README.md](js/README.md). It covers serving the files, headers and CSP. The full API is in [docs/08-public-api.md](docs/08-public-api.md). Framework setup (Vite, Webpack 5, Next.js) is in the [integration guide](docs/10-integration-guide.md), and release notes are in [CHANGELOG.md](CHANGELOG.md).

> The npm package is still named `web-scan-engine` and has not been published yet.

## Building from source

The build needs CMake ≥ 3.24, Ninja, Emscripten (latest) and Node 20.

```sh
# native build + unit tests
cmake --preset native-release
cmake --build build/native-release && ctest --test-dir build/native-release

# WASM (simd-st, simd-mt, scalar-st)
cmake --preset wasm-simd-st && cmake --build build/wasm-simd-st

# JS wrapper, tests, package
cd js && npm install && npm test && npm run build
```

Benchmark: `bench/run.sh --suite quick`. The synthetic datasets are generated locally and are not in git.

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
| 09 | [Roadmap & tasks](docs/09-roadmap-tasks.md) | Phases P0–P7 with acceptance criteria |

## Targets

- **Devices:** Cortex-A53/A55 Android Go-class phones (Chrome) and iPhone 8 / SE2 (Safari 16.4+).
- **Speed:** at most 30 ms per processed frame on the low tier, ≥ 15 fps, and a first read in under 400 ms in normal light.
- **Size:** at most 450 KB gzipped for WASM plus model, and under 35 KB for the JS wrapper.
- **Safety:** fewer than 1 false read in 100,000 decoded results.

## Contributing

Development so far has been done by coding agents working phase by phase. The rules they follow are in [AGENTS.md](AGENTS.md). Per-agent notes are in `status/`.

## License

[Apache-2.0](LICENSE). Third-party notices are in [NOTICE](NOTICE).
