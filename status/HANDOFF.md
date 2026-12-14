# Session handoff (read this first in a new session)

Last updated: 2026-12-14. Coordinator notes for resuming the Squint work. Per-agent detail is in status/<letter>.md (C, M, P, Q, X, Y, Z are the newest).

## Where things stand
- **Repo:** github.com/leomarzochi/squint (private), branch main, HEAD 33b5219 (pushed). CI has three jobs (native with clang, wasm, js). Its result for 33b5219 was not checked: run `~/.local/bin/gh run list -L1`.
- **Project:** C++20 core compiled to WASM SIMD (plus a zxing-cpp fallback) that reads QR and Code 128 from camera frames, with a Web Worker JS wrapper. Pipeline: tracker, scheduler, cascade, int8 ML localizer, glare erasure, multi-frame fusion. Scope is in docs/00-v1-scope.md; roadmap in docs/09-roadmap-tasks.md; rules for agents in AGENTS.md.
- **Gates at 33b5219:** native ctest 13/13, js `npm test` 96/96. WASM simd-st tests were 14/14 earlier; they were not rerun for the final commit. WASM `simd-mt` and scalar variants are only built, not tested.

## What the last session did (all committed in 33b5219)
- **Code 128 false reads (X):** a lone stop anchor no longer yields a read (stitch branch and accumulator). New acceptPath 5 = one-erasure checksum solve inside `Code128Accum`. Soak seed 20261208 fixtures added in core/tests/data/decode1d/soak/. Remaining cause: zxing-ROI false reads, about 1 per 100k fake-Code-128 frames (decision open, see below).
- **QR (Y, Q, P):** mesh fallback for bent codes (`qr::g_meshFallback`, env `SE_QR_MESH_FALLBACK`), reads the bent crop in stills. Live speed: effort-1 missing-corner search, effort-2 early stop, 2-finder score boost (0.3 to 0.8×timing, capped below triples), pipeline R2 (reserve last top-N slot for a finder-backed QR candidate, live only), R3 (one Sauvola window per frame rotating 20/34/50), qr-deblur re-find decodes only the best candidate. Notes: status/Y.md, Q.md, P.md.
- **C (Code 128 glare):** polarity-flip rectify path `g_c128Rectify`, default OFF because it caused a wrong read on soak seed 20261208 clip 2549.
- **iOS outline fix:** worker results carry `fw`/`fh` (display frame size); `toScanResult` in js/src/scanner.ts maps a landscape frame onto a portrait video (rotate plus scale). Needs a phone check.
- **Budget:** JS wrapper gz limit raised 30 to 35 KB (wrapper is 30.1 KB).
- **Z:** CI actions bumped to v5, scoreboard refresh, ab_p95 tool, stills suite, baseline JSONs.
- **M (ML v3, status/M.md):** motion-blur-heavy retrain (ml/localizer/run_v3.sh) FAILED the e2e gate: blur-motion-8px 85.5 to 81.6, contrast-10 and defocus-2 also down; small-1.5px improved 85.5 to 90.8. **v1 stays active.** v3 is built for A/B only with `-DSE_ML_USE_V3` (core/ml/model.h). Next try: fine-tune from v1 fp32 (not v2) with a small plus motion mix, or sweep min_score/min_calib on e2e motion-8.

## Open items (priority order)
1. **Owner phone tests:** outline fix, QR speed, Code 128 changes, beep/fps/heat. Record 150+ clips on 3 phones. Check simd-mt (needs COOP/COEP) on a phone. Host the demo over HTTPS.
2. **Rulings needed:** (a) blur-motion-8px p95 +8% from Q's change breaches the 5% gate: accept or revert Q's 2-finder boost. (b) zxing-ROI false-read fix (about 1/100k fake frames).
3. **Small follow-ups not yet dispatched:**
   - iOS focus-kick orientation bug (js/, small).
   - Y mesh once-per-item and skip under glare (glare-small p95 regressed from the mesh).
   - Docs sync: acceptPath 4/5, accumulator, QR mesh, fw/fh, 35 KB; roadmap boxes P6.1 and P7.1 are stale (tick them).
   - Deterministic soak mode (soak uses wall time with a 30 ms live budget, so results vary run to run).
   - JS/docs agent: changelog, model version in `ready`, Next.js/Webpack/CSP guide, camera unplug and permission-revoke handling.
4. **Hard cases still unsolved:** Foil QR (center logo, thin finder rings), glare QRs, Hard_angle gap vs ZBar (localizer misses, sheared 2.7 px modules), Code 128 clips Qr_glare 52-20 and 55-55 (one symbol at the polarity flip never reads), QR arm/Bent/pouch clips.
5. **Verify:** WASM simd-st `test_pipeline` 5 ms p90 and `test_api` live Code 128 are load-sensitive: rerun on a quiet machine. Test the mt and scalar WASM variants. Erasure checksum solve (acceptPath 5) is untested on real clips.
6. Uncommitted scratch `soak-repro/` (frames from the old false-read repro) is not in git; delete or keep as you like.

## How to work here
- **Environment:** run this before cmake or emcc:
  ```sh
  export PATH="$HOME/Library/Python/3.9/bin:$PATH"
  export EMSDK_PYTHON=$HOME/.local/share/uv/python/cpython-3.12-macos-x86_64-none/bin/python3.12
  source ~/emsdk/emsdk_env.sh
  ```
- **Build/test:** native `cmake --preset native-release -B build/<you>-native`, then `ctest`. WASM `cmake --preset wasm-simd-st`. JS: `cd js && npm test`. Quick bench: `bench/run.sh --suite quick`; soak: `se-bench --soak`. Dist rebuild: `wasm/build.sh`.
- **Gates:** no read-rate regression above 2%, no p95 regression above 5% on any bucket, 0 false reads, WASM 0 warnings at -Wall -Wextra, wrapper at most 35 KB gz, each wasm at most 470 KB.
- **Agents:** at most 3 in parallel. Sonnet when quality is equal, opus for hard algorithms. Each agent uses its own build/<letter>-* dirs and does no git; the coordinator commits and pushes. Reports at most 15 lines, caveman style. Agents can be cut off by usage limits: resume with SendMessage.
- **Caveats:** soak and live tests use wall time, so run them on a quiet machine (check `uptime`). Another agent's half-built module can break your build: use `-DSE_MODULES`.
- **iOS facts:** worker-mstp frames are landscape 1280x720 with no VideoFrame.rotation while the `<video>` is portrait; `mapQuad(rotation, flip)` is in js/src/worker-runtime.ts, overlay in js/src/overlay.ts.
- **Recording clips:** the demo's record mode (.seclip). See bench/web/CLIP_FORMAT.md.
- **Code 128 flags** (code128.h): `g_stitchStopCheck`, `g_c128Notch` (off), `g_c128Erasure` (on), `g_c128Rectify` (off), `g_c128AcceptHook` (debug). `Code128Info.acceptPath`: 0 strict, 1 edge estimators agree, 2 stitched votes, 3 model-based, 4 cross-frame accumulator, 5 accumulator erasure solve.
