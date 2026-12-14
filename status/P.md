# P
- SE_PIPE_C1_CHUNKED 0x100 documented: docs/08, se-wasm.ts c1Chunked, test. npm test 77 pass, typecheck clean.

# P (wave 8): Q requests R1-R3, glare-small p95, Hard_angle gap
Builds: build/P-base (tree before P, A/B), build/P-native, build/P-wasm, build/P-dbg/P-var/P-nomesh (diag). No git.
Only core/api/pipeline.cpp changed. Load during work 7-150 (other agents): all timing side by side vs P-base.

## Changes (pipeline.cpp)
- R2 kind diversity, live only: nCand >= 3 -> last top-N slot kept for a finder-backed QR cand (fresh, or live
  QR track missed this frame) when 1D would fill it. ML-only 2D boxes excluded (with them: Good_code_128 f2fr 1 -> 5).
- R3 live: one qr-sauvola window per frame, rotating 20/34/50 by seq % 3. Still: all three.
- qr-deblur re-find: decode only the best re-found finder cand (was up to 3). Quick suite: 36/36 re-find reads
  were cand 0; cands 1-2 = 247 calls, ~half the re-find ms, 0 reads. Same tmp[0] (triples sorted first).
- verbose (SE_PIPE_PROFILE=2) cand line prints the quad.

## Tried, dropped (measured)
- R1 (drop 1D cand with centre inside a QR finder quad): quick C128 -44 reads (angle-30 38 -> 20, angle-60 37 -> 23):
  2-finder fakes on Code 128 bars cover the real code. Whole-quad containment instead: fires 8x over all 25 clips.
  Bent fakes are NOT on QR texture: they sit on the label (black "R" box edges, ruler line, pencil marks), see
  frame 19. R1 not worth code.
- QR finder on predicted live QR-track ROIs on non-ML frames: +0.2-0.5 ms/frame, no f2fr change. Removed.
- qr-mlquad (effort 2) for persistent finder QR tracks: 0 hits on Bent, no f2fr change. Removed.

## Results
- Live clips (3 runs each, f2fr base -> P): qr-motion-blur-settle 21/21/21 -> 3/3/3 (p95 29 -> 18 ms),
  qr-dim-noise-shake 9-11 -> 8-9, qr-motion-sweep 7/7/7 -> 7/7/2 (med 22 -> 17 ms). Rest equal. 0 wrong.
  qr-dim-noise p95 0.9 -> 4 ms: after a fast-path miss the QR now gets effort1 (4 extra reads), not idle.
- ours-live quick (1 round side by side, load 45): reads 1166 -> 1173, 0 false; overall p95 -10 %, buckets
  +-100 % both signs (tracker state across unrelated stills, Q saw the same).
- Bent live: c128 ms ~halved (c128-raw 222 -> 99 calls), qr calls 37 -> 84; read still flaky both builds under
  load (base read in ~2 of 10 runs, P in ~3 of 12; via qr-deblur / effort1, 1 frame). Real clips run_real (P-native x2, R2 build x3): f2fr identical to base, 0 wrong.
  Hard_angle unread live in every run of BOTH builds at load 40-150 (12 ms capped budget); HANDOFF f2fr 7 was quiet.
- Quick stills A/B (2 rounds side by side, R2/R3 are live only): reads 1658 = 1658, 0 false, overall p95 +0.0 %
  (min) / +0.4 % (med); buckets within noise. Re-find change (3 rounds): blur-defocus-2 p95 -9 %,
  blur-motion-8px -3..-11 %, glare-small = .
- Q's 2F score 0.3 -> 0.8 (qr_finder.cpp): see Requests.

## Task 2: glare-small p95
- Real. p95 of 76 images interpolates between the 4th/5th slowest = the 4 unread glare QRs. Per image (min of 3,
  T vs current): qr_0010 53 -> 98-118 ms, qr_0032 42 -> 55. Same tree with -DSE_QR_MESH_FALLBACK=0: 59 / 36.
  Cause = Y's warp mesh fallback (decode2d), mostly inside qr-deblur (7 -> 50 ms on qr_0010). Re-find fix above
  trims extra effort-1 calls but not qr_0010 (1 re-found cand there).

## Task 3: Hard_angle gap (still 43/58 vs zbar 55/58)
- 15 failing frames: 10 have NO candidate on the code (1/2 localizer misses it; full-res fallback localizer finds it
  on 5). Fakes win instead (giant text quads, score 0.99). maxOut 8 -> 16 changes nothing.
- 5 with a fallback cand (mod 2.3-2.9 px, angle ~1.4-1.5, quad short of the top ~70 px): whole C128 cascade fails;
  upsample for mod < 3 (C5) tried: 0 extra reads. Decode side (sheared, small modules).
- Live: the code reaches the cascade only via the fallback localizer; reads f2fr 7-9 when quiet, none at load > 50.
- Nothing to fix in pipeline/sched/track -> requests.

## Gates
- native ctest 13/13 (load ~40). test_api live-C128 + pipeline 5 ms tests fail at load 50-60 for P-base too.
- WASM simd-st: 0 warnings; ctest 13/14: test_pipeline 5 ms wall-p90 check fails under load 39-45
  (3 reruns: p90 6.7 pass / 9.4 / 58 with a 13 s stall). Wall-clock only on node; native CPU-time gate passes.
  Not rechecked against a base WASM build: recheck when quiet.
- soak ours-live 100k x seeds 20261206/07/08: base 0/0/0, P 0/0/0 wrong.
- js untouched. No new heap alloc (only stack arrays, one smaller).

## Requests
- localize owner (core/localize/linear1d): Hard_angle frames f003/f023/f027/f030/f031/f033/f039/f045/f049-51/f055-57:
  steep sheared Code 128, mod ~2.7 px full res, not found at 1/2 and only sometimes at full res; repro suite =
  bench/out/real-stills/Hard_angle-8-43 (se-bench --suite <dir>), cand dump SE_PIPE_PROFILE=2.
- decode1d owner: same clip, 5 frames with a correct cand (e.g. f003: c 632,472 a 1.49 mod 2.74 quad
  631,303 658,640 632,642 606,305) still unread at all levels.
- decode2d (Y): mesh fallback is the glare-small p95 tail in still mode (qr_0010 +45 ms, qr_0032 +19 ms). Ideas:
  a QrOptions flag so the pipeline allows the mesh once per item (now each effort>=1 step can mesh), or skip mesh
  when the glare mask covers the grid.
- decode2d (Q): Q's 2F score 0.3 -> 0.8 is not needed for LIVE any more: R2 gives the finder QR cand a slot
  whatever its score. Stills keep nCand 8 (+4 in pass B), so the boost matters there only for ranking order;
  revert to 0.3 would win back blur-motion-8px p95 (qr_0014, +29 ms). Not measured by P (not my file).
- X's request (zxing-ROI C128 conf 0.65 live) not done: out of this task's scope; still open.
