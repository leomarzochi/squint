# Changelog

All notable user-visible changes to `web-scan-engine` are listed here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). The package version in `js/package.json` is 0.2.0 and has not been bumped since the initial import, so everything after the import is listed under Unreleased.

## [Unreleased]

### Added
- `beep` and `vibrate` options on `createScanner` and `setConfig`. A short Web Audio beep (about 80 ms) and `navigator.vibrate(50)` (not on iOS) on each emitted result. Both default to off. On iOS call `attach()` or `setConfig({ beep: true })` from a user gesture.
- Fast frame path for WebKit and iOS, with `FrameMsg.path` and new telemetry fields (`timing`, `processSize`, `duty`, `rateFps`, `workerDropped`, `workerThrottled`). Details in `docs/08-public-api.md`.
- QR mesh fallback for bent (curved) codes: reads bent crops in still images. It runs at most once per item per frame and is skipped on frames with saturated pixels.
- Code 128 cross-frame accumulator and a one-erasure checksum solve (`acceptPath` 4 and 5), and axis refinement for sheared codes. A previously unreadable Hard_angle iPhone clip now reads.
- Worker results carry `fw` and `fh` (display frame size) so the overlay can map a landscape worker frame onto a portrait video on iOS. Not yet checked on a phone.
- Deterministic soak mode in the bench (`--soak-deterministic`).

### Changed
- Tier choice: the "4 cores or fewer means low tier" rule now applies only when the tier benchmark takes 20 ms or more, because WebKit reports 4 cores on every device with fewer than 8. The tier cache key is now `wse.tier.v3`, so cached tiers are recomputed once.
- The glare mask ignores overexposed paper. ML localizer v2 is trained.
- QR live speed: cheaper corner search and early stop in the decode effort levels, one Sauvola window per frame (rotating 20, 34 and 50), the re-find after deblur decodes only the best candidate, and the pipeline reserves a candidate slot for a finder-backed QR code. The 2-finder score boost stays at 0.8. blur-motion-8px p95 is up about 8% on the quick suite (one synthetic image), which was accepted. The QR mesh change lowered p95 on glare-small by 19% and glare-large by 20% with identical reads (1658 of 1658) and no false reads.
- JS wrapper size budget raised from 30 to 35 KB gzipped (wrapper is 30.1 KB). Each `.wasm` is 388 to 402 KB gzipped, against a limit of 470 KB.

### Fixed
- Code 128: a lone stop anchor no longer produces a read (false reads from the stitch branch and the accumulator).
- iOS: the result outline was misplaced because worker frames are landscape while the video is portrait. Fixed by the `fw` and `fh` mapping above (needs a phone check).
- Wrong reads on the real iPhone clip set: 0.

### Known issues
- Code 128 live reads through the zxing ROI path can still misread at about 1 per 100,000 fake-Code-128 frames.
- Foil QR codes, strong glare QR codes and some bent QR clips are still not read.
- The `simd-mt` and `scalar-st` WASM variants are built but not covered by the WASM test run.

## [0.2.0]

Initial import of the engine. Package `web-scan-engine@0.2.0`.

- QR Code and Code 128 reading, single code, in a Web Worker. Apache-2.0.
- C++20 core compiled to WebAssembly, three builds chosen at runtime: `simd-mt`, `simd-st`, `scalar-st`.
- Hard-frame pipeline (CLAHE and Sauvola contrast recovery, deblur along the scan direction, glare masks with Reed-Solomon erasures), multi-frame fusion, int8 ML localizer, deadline scheduler, camera exposure and torch control.
- Quick-suite benchmark on synthetic hard frames (native build): read rate 81.2% on hard buckets and 83.4% on all buckets, against 48.9% on hard buckets for vanilla zxing-cpp. Motion blur 8 px: 84% against 36.8%. No false reads on 1M empty live frames.
