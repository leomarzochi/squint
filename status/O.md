# O: CI
- added .github/workflows/ci.yml (native, wasm, js jobs), README CI badge.
- native: presets have no mac paths; used as is. pip cmake+ninja.
- wasm: setup-emsdk 7.0.1 (local emcc 7.0.1), cache emsdk-cache. simd-st build+ctest, grep fails on warnings under core/wasm/bench (no -Werror in project; zxing excluded). wasm/build.sh -> dist/engine artifact + smoke test.
- js: needs wasm artifact (copy-engine needs dist/engine). typecheck, test, build, size. npm cache.
- datasets: no ctest needs bench/datasets. clean `git archive HEAD` native: 13/13 pass.
- js steps verified on clean archive w/ local dist/engine: ok, size ok.
## Requests
- none. Unverified: wasm job on ubuntu (not run locally), setup-emsdk 7.0.1 availability, YAML linted w/ ruby (no PyYAML).
- ci.sh uses SE_MODULES subset; CI builds all modules.
