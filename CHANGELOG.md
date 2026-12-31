# Changelog

All notable user-visible changes to `squint` are listed here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). 

## [Unreleased]

- QR codes on foil read live: finder patterns printed too thin or cut at the label edge are now found, and the warp mesh is no longer blocked by reflections outside the code. On the recorded foil clip (desktop, 33 ms budget) every start reads, with a median first read of 0.28 s; before, one start in three never read. A recorded badly wrinkled QR label went from 0.28 to 0.08 s median.
- Fixed: two rare false Code 128 reads on blurred codes of 4 symbols or fewer. Averaged full-height scanlines no longer count as independent reads of such codes, and a model-based read is rejected when the start and stop patterns fit much worse than the symbols.
- Fixed: after several seconds with no code in view, the engine took the 8 fps idle rate for a slow device, degraded its decoder and never recovered at the 20 fps phone cap. It now uses the engine time per frame.
- Faster first read on slow phones: the frame budget is 100 ms on tier-low and 60 ms on mid (was 30 and 33).
- Worn, creased or pen-marked Code 128 labels read much sooner: when thin scanlines fail, the decoder averages along the full bar height, following bars that lean, and the localizer no longer stretches a code's box over parallel edges beside it. Nearly complete reads are retried first on the next frame. On the recorded worn label, the median live first read went from about 2.5 s to about 1.0 s (desktop, one clip).
- Faster live reads of damaged codes. Frames that keep failing now use up to 33 ms instead of about 13. On sharp frames the slow blur stage runs after the contrast steps and the QR retries instead of before them. On the recorded clips (desktop, 33 ms budget) the median first read went from 0.86 to 0.27 s on the worn label and from 0.36 to 0.28 s on the badly wrinkled QR. The engine uses more CPU while a code is in view and does not read.
- Creased QR codes: where a crease rubbed the ink off, the reader now judges a module by the ink left beside the bright line. Multi-frame fusion weights each frame by how clear it is and no longer sticks to a misread format.
- Fixed: a rare false Code 128 read (present since 0.3.0). Combining scanlines could count the stop pattern as an extra symbol although several scanlines had seen the complete code fail its checksum.
- Wrinkled QR codes read live: finder patterns distorted by a fold are now fitted on their own, the warp mesh runs before the flat retries on large modules, and when the localizer misses the code the whole half-size frame is searched for finder patterns. A recorded wrinkled label that never read now has a median live first read of about 0.3 s (desktop, one clip). Cost: frames where nothing reads take longer (13 to 24 ms median, 46 to 66 ms p95 on the desktop bench without a frame limit; live scanning is still capped by the frame budget).
- Live mode reads more motion-blurred QR codes and more damaged or blurred Code 128.
- Engine wasm 398 → 277 KB gz (simd-st): zxing charset tables are gone from the WASM build (the worker decodes Big5, GBK, GB18030, EUC-KR, Shift_JIS, ISO 8859-x and Windows code pages with `TextDecoder`), and only the Code 128 row reader is compiled into zxing. Result `text` and `bytes` are unchanged. Size budget lowered from 470 to 280 KB gz per engine wasm.

## [0.3.0] - 2026-12-17

### Added
- `beep` and `vibrate` options on `createScanner` and `setConfig`. A short Web Audio beep (about 80 ms) and `navigator.vibrate(50)` (not on iOS) on each emitted result. Both default to off. On iOS call `attach()` or `setConfig({ beep: true })` from a user gesture.
- Fast frame path for WebKit and iOS, with `FrameMsg.path` and new telemetry fields (`timing`, `processSize`, `duty`, `rateFps`, `workerDropped`, `workerThrottled`). Details in `docs/08-public-api.md`.
- QR mesh fallback for bent (curved) codes: reads bent crops in still images. It runs at most once per item per frame and is skipped on frames with saturated pixels.
- Code 128 cross-frame accumulator and a one-erasure checksum solve (`acceptPath` 4 and 5), and axis refinement for sheared codes. A previously unreadable Hard_angle iPhone clip now reads.
- Worker results carry `fw` and `fh` (display frame size) so the overlay can map a landscape worker frame onto a portrait video on iOS. Not yet checked on a phone.
- Deterministic soak mode in the bench (`--soak-deterministic`, `--soak-size`, `--soak-first-clip`) and `--live-twice`.
- Camera loss handling: an unplugged camera or a revoked permission emits a recoverable `camera-lost` (or `camera-denied`) error and suspends the scanner; `resume()` reopens it. The ready message carries the ML model version.
- Code 128: a full-resolution fallback right after the first decode level on frames over 960 px (Hard_angle first read on frame 1), a sheared-end localizer (Hard_angle stills 43 to 55 of 58), and motion deblur that smooths along the bars before estimating the blur (quick suite 1660 to 1676 reads, defocus-2 54 to 62).
- QR: logo erasure retry, a finder triple kept when one timing dimension matches, an open-ring finder pass (Foil-wrinkle stills 0 to 5 of 58), and the mesh fallback allowed under glare in stills over 960 px (Glare_plus_wrinkle 0 to 33 of 61).

### Changed
- Tier choice: the "4 cores or fewer means low tier" rule now applies only when the tier benchmark takes 20 ms or more, because WebKit reports 4 cores on every device with fewer than 8. The tier cache key is now `wse.tier.v3`, so cached tiers are recomputed once.
- The glare mask ignores overexposed paper. ML localizer v2 is trained.
- QR live speed: cheaper corner search and early stop in the decode effort levels, one Sauvola window per frame (rotating 20, 34 and 50), the re-find after deblur decodes only the best candidate, and the pipeline reserves a candidate slot for a finder-backed QR code. The 2-finder score boost stays at 0.8. blur-motion-8px p95 is up about 8% on the quick suite (one synthetic image), which was accepted. The QR mesh change lowered p95 on glare-small by 19% and glare-large by 20% with identical reads (1658 of 1658) and no false reads.
- JS wrapper size budget raised from 30 to 35 KB gzipped (wrapper is 30.1 KB). Each `.wasm` is 388 to 402 KB gzipped, against a limit of 470 KB.

### Fixed
- Code 128: a lone stop anchor no longer produces a read (false reads from the stitch branch and the accumulator).
- iOS: the result outline was misplaced because worker frames are landscape while the video is portrait. Fixed by the `fw` and `fh` mapping above (needs a phone check).
- Wrong reads on the real iPhone clip set: 0.
- Code 128 false reads found by the soak: the stitch vote and accumulator now need at least 3 symbols, and the edge-agree path allows one soft edit instead of two on codes of 4 symbols or fewer. Deterministic soaks of 50k frames at 640x360 (two seeds) and 1280x720 give 0 false reads. A real code with 3 data symbols or fewer that needs two edits on that path no longer reads there.
- Live zxing Code 128 reads need confirmation on a second frame.

### Known issues
- Foil QR codes, strong glare QR codes and some bent QR clips are still not read.
- The `simd-mt` and `scalar-st` WASM variants are built but not covered by the WASM test run.

## [0.2.0]

Initial import of the engine. Package `squint@0.2.0`.

- QR Code and Code 128 reading, single code, in a Web Worker. Apache-2.0.
- C++20 core compiled to WebAssembly, three builds chosen at runtime: `simd-mt`, `simd-st`, `scalar-st`.
- Hard-frame pipeline (CLAHE and Sauvola contrast recovery, deblur along the scan direction, glare masks with Reed-Solomon erasures), multi-frame fusion, int8 ML localizer, deadline scheduler, camera exposure and torch control.
- Quick-suite benchmark on synthetic hard frames (native build): read rate 81.2% on hard buckets and 83.4% on all buckets, against 48.9% on hard buckets for vanilla zxing-cpp. Motion blur 8 px: 84% against 36.8%. No false reads on 1M empty live frames.
