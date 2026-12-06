# wasm/
`engine` target -> `engine-<variant>.js` + `.wasm`: ES6 module factory `createEngine()`, worker+node, FILESYSTEM=0, a fixed 48 MB heap, and exports `_se_*`, `_malloc`, `_free` and `HEAPU8/HEAP32/HEAPF32/HEAPF64`.
- `build.sh [variants]` builds simd-st, simd-mt and scalar-st, copies them to `dist/engine/` and prints the gz sizes.
- `smoke_test.mjs <engine.js> <data dir>` decodes the golden PGMs through the C ABI under node. It also runs as ctest `wasm_smoke_<variant>`.
- `dist/engine/package.json` (`"type":"module"`) is only there so node treats the `.js` glue as ESM.
