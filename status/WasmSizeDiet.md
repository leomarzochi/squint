# WasmSizeDiet (P6.3 size diet)

## Result
| variant | wasm gz before | wasm gz after | delta |
|---|---|---|---|
| simd-st | 432,772 B | 397,969 B | -34,803 B (-8.0%) |
| scalar-st | 422,525 B | 383,788 B | -38,737 B (-9.2%) |
| simd-mt | 438,829 B | 403,917 B | -34,912 B (-8.0%) |

- Method (both columns): `gzip -9c engine-<v>.wasm | wc -c`. Release preset, all 12 modules, engine target only.
  Before = a snapshot of the tree as it is in HEAD, plus the uncommitted work that existed at that moment. After = this tree, in `build/WasmSizeDiet-wasm-<v>`.
- JS glue `engine-*.js` gz: simd-st 3,485 → 3,945, scalar-st 4,722 → 5,189, simd-mt 7,461 → 7,625. LTO pulls emscripten's exit/timer JS helpers into the glue. The glue does not count toward the wrapper budget.
- JS wrapper: 31,218 B gz (30.5 KB). Unchanged.

## Build-flag changes
- `scripts/ci.sh`: MODULES now lists all 12 modules (adds localize, decode1d, decode2d, ml, track, sched). This fixes the HEAD link failure.
- `scripts/ci.sh`: the size check is now a hard cap. Every `dist/engine/engine-*.wasm` must be ≤ 470 KB gz, and the JS wrapper must be ≤ 35 KB gz. The wrapper is every `js/dist/**/*.js` except the `engine-*` glue, the same set `js/scripts/size-check.mjs` uses. CI fails otherwise. ci.sh now runs `npm --prefix js run build` before the check. The old 5% tolerance and the simd-st-only 450 KB check are gone.
- Root `CMakeLists.txt`, WASM only:
  - `-flto` is added to compile and link for all objects (docs/06 already listed it).
  - `ZXing` is built with POSITION_INDEPENDENT_CODE OFF.
  - The 12 unused zxing 1D reader TUs (Codabar, Code39, Code93, DataBar*, DXFilmEdge, ITF, Telepen, MultiUPCEAN, UPCEANCommon) are built with `-Os` and SKIP_PRECOMPILE_HEADERS. ODReader links them, but we only request Code128, so they never run.
- New `SE_OPT_SIZE` variable: `-Os` for WASM non-Debug builds, empty for native. It is applied to:
  - `se_api`, `se_sched`, `se_track`, `se_decode1d` (target PRIVATE)
  - decode2d `qr_decode.cpp`, `qr_tables.cpp`, `qr_zxing_bridge.cpp` (source APPEND)
  - Hot kernels keep -O3: frame, preprocess, localize, ml, qr_finder, qr_sampler, and zxing's binarizer and detectors.
- Native builds are unchanged by design (everything is under EMSCRIPTEN), so native se-bench numbers are not affected.
- zxing selection checked in build.ninja: only `oned/`, `qrcode/` and `libzueci/` are compiled. No writers, zint, C API, aztec, datamatrix, pdf417 or maxicode. Nothing else to drop through CMake.

Individual savings on simd-st (each measured alone, without LTO, so they do not add up): LTO -10.1 KB, ZXing non-PIC -0.7, cold 1D readers -6.4, decode1d -6.0, api+sched+track -5.2, qr decoders -3.0.

## Verification
- Builds: native-release, wasm-simd-st and wasm-scalar-st (with tests), plus the wasm-simd-mt engine. All link.
  - 0 compiler warnings on all builds.
  - Native shows 3 macOS `ld: warning: ignoring duplicate libraries`. These come from the linker, not from -Wall -Wextra, and come from the test LIBS lists.
- ctest: native 13/13, wasm simd-st 14/14, wasm scalar-st 14/14 (under node).
- WASM read check: a throwaway node runner fed all 2,052 synth-quick images through `se_decode_image`.
  - Reads are 1676/2052 with 0 false for base and after, simd-st and scalar-st.
  - The per-image outcome signature is identical for every variant tried (6e6a7fd5f6). No read changed, so no flag was reverted.
- WASM speed:
  - simd-st total 66.9 → 64.4 s.
  - scalar-st total 84.7 → 82.4 s (reverse order: 84.3 → 81.7 s).
  - Means are lower in every slow bucket.
  - Fast buckets, repeat 7, 2 rounds: simd-st p95 deltas run from -4.3% to +0.8%. scalar-st p95 deltas run from +2.5% to +4.4% (contrast-40% is -3%), all under 5%.
  - The scalar-st p95 shift comes from LTO; the -Os parts are neutral (attribution builds: no-decode1d-Os, no-api-Os, LTO-only all give the same shift).

## Not adopted (options for the owner)
- `-Os` on all of zxing: -13 KB more, but about +2% total WASM time (zxing's binarizer and detectors run in the fallback path).
- `-sMALLOC=emmalloc`: -3 KB. Not taken: zxing is heap-heavy, and the heap is a fixed 48 MB.
- `ZXING_ENABLE_UNICODE=OFF`: **-103 KB gz** (simd-st 329.7 KB). It drops libzueci's Shift_JIS, GB2312/GBK/GB18030, Big5 and KS X 1001 tables, so QR Kanji mode and those ECIs decode to empty text. This is a product decision. zueci has no per-charset switch.
- Removing the unused 1D readers entirely needs a zxing patch to `ODReader.cpp`, which would go in PATCHES.md. Their code is about 72 KB raw before -Os. [INFERENCE] There is about 10-15 KB gz left to win there.

## Requests (outside my files)
- docs/06-performance.md:56: "The build fails if a budget is exceeded by more than 5%" → CI now hard-fails above 470 KB gz per wasm and 35 KB gz for the wrapper. docs/06:47 could note the -Os modules listed above.
- docs/09-roadmap-tasks.md P6.3: tick it and add "-35 KB gz per wasm (simd-st 398, scalar-st 384, simd-mt 404 KB), CI hard caps".
