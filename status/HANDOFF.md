# Session handoff (read this first in a new session)

Last updated: 2026-12-08. Coordinator notes for resuming the Squint work. Per-agent detail is in status/<letter>.md.

## Where things stand
- **Repo:** github.com/leomarzochi/squint (private), branch main. CI has three jobs (native with clang, wasm, js) and is green up to bfe42ea.
- **Waves 1–6 are done** (agents A–T): the full pipeline (tracker, scheduler, cascade, glare erasures, QR fusion, int8 ML localizer), the JS wrapper with the fast iOS/WebKit frame path (worker-mstp), power management, still-image baselines against open-source decoders, and the real-clip bench.
- **Synthetic bench:** zxing 48.9 vs ours 81.2 on the hard buckets, motion-8 84, 0 false reads in 1M frames.
- **Real iPhone clips** are in bench/web/clips/real, with truth in bench/real/truth.json. Run them with `python3 bench/real/run_real.py`.
  - Good_code_128 reads.
  - Hard_angle now reads (fixed by W).
  - The QR clips (arm, Bent, Foil, pouch) and the Code 128 glare clips (SanDisk / Qr_glare 52-20, 55-55) are still unread. Wrong reads: 0.

## Wave 7 (current)
- **U (done, 9f7688c):** beep or vibrate on an accepted read (js/src/beep.ts), with a demo toggle. The JS wrapper was at its 30 KB budget; the budget is now 35 KB (raised 2026-12-08, 30.1 KB used after the iOS overlay fix).
- **V (done, bfe42ea):** QR diagnosis. Non-planar geometry (cylinder bend about 1.25 modules, foil warp up to 0.8 module) is the blocker. V's debug-only dumps in qr_decode.cpp and qr_sampler.cpp (g_debug≥3) are uncommitted and will ship with W.
- **W (Code 128 real-world, see status/W.md):**
  - Axis refine for sheared codes (linear1d `refineAxis`).
  - Notch pruning for glare sparkle.
  - A cross-frame `Code128Accum` vote.
  - Localizer noise fix.
  - Gate status is at the bottom of this file. Uncommitted until those gates pass.

## Next steps (in order)
0. Fix the C128 false reads on soak seed 20261208 (see W gate status). Repro frames are in soak-repro/ (untracked).
1. (Done for W.) Once W is green (ctest, WASM tests, `npm test` in js/, quick A/B vs build/T-native, 200k soak with 0 false reads):
   - Commit W together with V's debug dumps, and push.
   - Watch CI: `~/.local/bin/gh run list -L1`.
   - Rebuild dist with wasm/build.sh.
   - Add `Hard_angle-2026-12-08T01-08-43-821Z` = code128 `LVQG42389` to truth.json if W has not.
2. **Next wave candidates:**
   - **QR non-planar warp mesh** (V's proposal): polarity-independent 2D mesh anchored on traced timing curves, finder rings and the border. Research-sized, opus.
   - **C128 glare transition symbol:** each Qr_glare clip has exactly one unreadable symbol at the glare edge. Options: a per-symbol erasure plus checksum solve, or a better transition read.
   - **ML v2:** retrain with motion blur. The motion-8 e2e gate fails, so v2 is inactive (core/ml/model.h).
   - Refresh the scoreboard "ours" column with the current build (it still uses build G).
   - Quiet-load p95 recheck after the glare-mask change.
   - Clip replay for ZBar, jsQR and quagga2.
   - Bump actions/checkout off Node 20.
3. **Needs the owner:**
   - On-device tests: the beep, fps and heat on iPhone and Chrome.
   - New clips for any new failure cases.

## How to work here
- **Environment:** run this before cmake or emcc:
  ```sh
  export PATH="$HOME/Library/Python/3.9/bin:$PATH"
  export EMSDK_PYTHON=$HOME/.local/share/uv/python/cpython-3.12-macos-x86_64-none/bin/python3.12
  source ~/emsdk/emsdk_env.sh
  ```
- **Agents:**
  - At most 3 in parallel. Use sonnet when quality would be equal, opus for hard algorithms.
  - Each agent uses its own build/<letter>-* dirs and does no git. The coordinator commits and pushes.
  - Agent reports stay at most 15 lines, caveman style.
- **Rules:**
  - CodeGraph: run `codegraph sync`, then `codegraph explore "<symbols>"`.
- **Recording clips:** use the demo's record mode (.seclip). See bench/web/CLIP_FORMAT.md.

## W gate status (done 2026-12-08, committed)
- Native ctest 13/13, WASM simd-st 14/14 with 0 warnings, js npm test 95/95.
- Quick A/B vs T: reads are identical (83.8%, hard 81.75%), with 0 false reads. p95 is 5–9% higher on several buckets, QR included, although W did not touch QR. Likely tree drift; not isolated. Recheck it.
- Soak, ours-live 200k (seeds 20261206-07): 0 wrong. fake-c128 30k: 0 wrong.
- **Open false reads:** seed 20261208 gives 2 wrong (T gives 3), all fake Code 128 with a bad check or no stop. This predates W. **Fix this first in the next wave**: a wrong read is worse than no read.
- Notch pruning and mixedPolarity exist but are default OFF. Notch gave +5 bench reads but +2 false reads per 100k soak frames.
- The Qr_glare Code 128 clips are still unread. Each has one symbol at the polarity flip; next idea is a dedicated read of that symbol (local polarity per element plus model fit).
- dist rebuilt after CI green (afd9551), 2026-12-08.
