# Session handoff (read this first in a new session)

Last updated: 2026-12-15. Coordinator notes for resuming the Squint work. Per-agent detail is in status/<letter>.md (S1-S6 are the newest).

## Where things stand
- **Repo:** github.com/leomarzochi/squint (private), branch main, HEAD 693753f (pushed, CI green). CI has three jobs (native with clang, wasm, js).
- **Project:** C++20 core compiled to WASM SIMD (plus a zxing-cpp fallback) that reads QR and Code 128 from camera frames, with a Web Worker JS wrapper. Pipeline: tracker, scheduler, cascade, int8 ML localizer, glare erasure, multi-frame fusion. Scope in docs/00-v1-scope.md; roadmap in docs/09-roadmap-tasks.md; agent rules in AGENTS.md; integration guide docs/10-integration-guide.md; CHANGELOG.md ("Unreleased", package still 0.2.0).
- **Gates at HEAD:** native ctest 13/13, WASM simd-st 14/14 (0 warnings), js `npm test` green. WASM `simd-mt` and scalar variants are only unit-tested. Nothing is phone-verified.
- **Soak:** deterministic 50k (`se-bench --soak 50000 --engine ours-live --soak-deterministic --threads 1 [--soak-seed S]`): seed 20261208 = 0 false; DEFAULT seed = 1 false (Code 128 "<DLE>", clip 1295 frame 13, mixed defocus1; pre-existing, not from S6).

## What the last session did (all committed)
- **Deterministic soak** (`--soak-deterministic`), docs sync, CHANGELOG, integration guide.
- **QR mesh** runs once per item and is skipped under glare (saturatedRatio >= 0.0005): glare p95 -19/-20%. 2-finder boost 0.8 kept.
- **S1:** live zxing Code 128 reads get confidence 0.65, need 2-frame confirmation (zxing-ROI false reads 2 -> 0 per 100k). Cost with `--live-twice`: -0.14% reads (the -8 in plain live quick is a still-image artifact).
- **S2:** Code 128 localizer re-measures ends along the sheared axis; Hard_angle stills 43 -> 54/58.
- **S3:** rectify path N vote needs >= 2 scanlines; `g_c128Rectify` stays OFF.
- **S4:** full-res Code 128 fallback runs right after level 0 on frames > 960 px (Hard_angle live first read frame 1, 5/5 at 30 ms); stills use decoder level 2 for fallback items; `se-bench --live-twice`.
- **S5:** ML v4 (v1 + 12% motion fine-tune) FAILED contrast-10 (18 -> 16). v1 stays; v4 is `-DSE_ML_USE_V4`. Finding: min_score/min_calib sweep leaves blur-motion-8 at 65 everywhere, so the motion-blur misses are decoder/binarizer side, not the localizer.
- **S6:** QR logo erasure retry (ec Q/H, v2-10), 3-finder triple kept with one matching timing dim, open-ring finder pass. Foil-wrinkle stills 0 -> 5/58, 0 wrong. Live Foil/Glare still no.
- **JS:** camera unplug/revoke (`camera-lost`), iOS focus-kick mapping, model version in `ready` ("0.2.0+<sha>+ml1"), demo resume button.

## Open items (priority order)
1. **Owner phone tests:** outline fix, focus kick, camera unplug, QR speed, Code 128, beep/fps/heat, 150+ clips on 3 phones, simd-mt (needs COOP/COEP), HTTPS demo host.
2. **Code 128 false read, default soak seed, clip 1295 f13** ("<DLE>", 1 symbol, mixed defocus1). Reproduces before S6. Needs an owner in core/decode1d.
3. **Motion blur (blur-motion-8 stuck at 65):** decoder/binarizer on motion blur (see S5).
4. **QR stills under glare:** S6 R1 (allow mesh in stills under glare, est. Glare_plus_wrinkle 43/61), R2 (live Foil needs mesh grid for 3-finder v<=10). Foil-missing_limit and Glare_on_parte: label cut at the finder, no quiet zone, finder not detected.
5. **Unverified:** 1280x720 deterministic soak exercising the S4 path; real-phone fps cost of the extra ~6 ms full-res pass; Bent live read is deadline-edge flaky (4/6 vs 6/6); p95 flags from S4/S6 were taken under load (re-measure quietly); simd-mt and scalar WASM; acceptPath 5 on real clips.
6. **Hard cases unsolved:** Qr_glare 52-20/55-55 Code 128 (polarity flip needs an element-level reader), Hard_angle f45/f50/f51, QR arm/Bent/pouch clips.
7. Release: bump package version, move CHANGELOG "Unreleased". docs/03 lacks camera-lost.
8. Untracked `soak-repro/` is kept on purpose.

## How to work here
- **Environment:** run this before cmake or emcc:
  ```sh
  export PATH="$HOME/Library/Python/3.9/bin:$PATH"
  export EMSDK_PYTHON=$HOME/.local/share/uv/python/cpython-3.12-macos-x86_64-none/bin/python3.12
  source ~/emsdk/emsdk_env.sh
  ```
- **Build/test:** native `cmake --preset native-release -B build/<you>-native`, then `ctest`. WASM `cmake --preset wasm-simd-st`. JS: `cd js && npm test`. Quick bench: `bench/run.sh --suite quick`; soak: `se-bench --soak`. Dist rebuild: `wasm/build.sh`.
- **Gates:** no read-rate regression above 2%, no p95 regression above 5% on any bucket, 0 false reads, WASM 0 warnings at -Wall -Wextra, wrapper at most 35 KB gz, each wasm at most 470 KB.
- **Agents:** at most 3 in parallel. Sonnet when quality is equal, opus for hard algorithms. Each agent uses its own build/<letter>-* dirs and does no git; the coordinator commits and pushes. Reports at most 15 lines, caveman style. Agents can be cut off by usage limits: resume with SendMessage. A worktree-built se-bench needs `--suite /full/path/bench/datasets/synth-quick`.
- **Caveats:** soak and live tests use wall time, so run them on a quiet machine (check `uptime`). Another agent's half-built module can break your build: use `-DSE_MODULES`.
- **iOS facts:** worker-mstp frames are landscape 1280x720 with no VideoFrame.rotation while the `<video>` is portrait; `mapQuad(rotation, flip)` is in js/src/worker-runtime.ts, overlay in js/src/overlay.ts.
- **Recording clips:** the demo's record mode (.seclip). See bench/web/CLIP_FORMAT.md.
- **Code 128 flags** (code128.h): `g_stitchStopCheck`, `g_c128Notch` (off), `g_c128Erasure` (on), `g_c128Rectify` (off), `g_c128AcceptHook` (debug). `Code128Info.acceptPath`: 0 strict, 1 edge estimators agree, 2 stitched votes, 3 model-based, 4 cross-frame accumulator, 5 accumulator erasure solve.
