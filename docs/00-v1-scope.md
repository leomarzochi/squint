# 00: v1 scope decisions (override the other docs where they conflict)

[← Index](../README.md)

Decided by the project owner on 2026-11-26.

| Topic | Decision | Effect on the plan |
|---|---|---|
| Symbologies | **QR Code and Code 128** (incl. GS1-128) only | Only `Symbology::QR` and `Symbology::Code128` are implemented in v1. The other decoders from zxing-cpp are compiled out (size, speed). The 1D reader (04 §6a) targets Code128 only. The 2D sampler (04 §6c) targets QR only. The DataMatrix L-finder (04 §2d, P3.4) is **deferred**. Code128 has a mod-103 checksum, so it is a "strong" symbology: it is emitted on the first valid read (04 §8), with minimum length 1 by default. |
| License | **Open source, Apache-2.0** | Same license as zxing-cpp. Keep zxing-cpp's NOTICE. Training data and datasets must allow redistribution of the derived model weights. Add `LICENSE` (Apache-2.0) and `NOTICE` at the root. |
| Multi-code | **Single code per scan** in v1 | The scheduler stops a frame as soon as one code is confirmed. Candidate count N is 3 on tier-low (2 tracks max). There is no batch/MatrixScan mode. `ScanResult` stays per-code so multi-code can be added later. |
| Toolchain | Homebrew `cmake`, `ninja`, `emscripten`; Python 3.9 + numpy<2, Pillow, torch 2.2.2 (CPU) | Builds use the CMake presets in `CMakePresets.json`. `ml/` code must run on Python 3.9 CPU-only. |

## What cannot be done by agents on this machine
- On-device measurements (tier-low Android, iPhone): agents produce the harness and desktop numbers. The owner runs device passes.
- Recording real clips (P2.6): the demo's record mode is built; the owner records.
- Comparisons are against open-source scanners only (see [07](07-benchmark-and-qa.md)). Commercial SDKs are not benchmarked.
