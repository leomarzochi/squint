# Agent X: Code 128 false reads (soak seed 20261208), glare transition symbol

Builds: build/X-native, build/X-wasm. No git. Scratch tool: clipdiag (replays soak clips through
se_process_frame, logs acceptPath per emitted read via `detail::g_c128AcceptHook`).

## Task 1: soak seed 20261208 false reads
- Not deterministic even at --budget-ms 100000 (2 runs: 0 vs 3 wrong): scheduler canAfford / adaptive tier
  use wall time. clipdiag per clip reproduces reliably at 30/10/5 ms.
- Source of each live false read (seed 20261208):
  - clip 1101 f3, clip 2245 f24: source 4 = zxing ROI, conf 0.85 -> skips weak confirm. NOT code128.cpp.
  - clip 2549 f5/f6: acceptPath 4 (Code128Accum). One stop-side partial per frame on ONE scanline (extra
    symbol + quiet zone read as a stop) gave N one short; first 11 symbols end in a valid checksum by chance.
    Weak confirm useless for path 4 (votes persist, accum re-accepts the next frame).
  - 2237, 3229 (earlier report): not reproduced in clipdiag (6 reps x budgets 30/10/5).
- Fix (code128.cpp, accumulator per-frame N vote): stop anchors need unit within kStopUnitTol of the start
  side's and >= 2 scanlines per frame (same rule as the stitch). Gated by `g_stitchStopCheck` (A/B).
- Debug hook `detail::g_c128AcceptHook(res, info)`: called on every accepted read (bench/test only).
- Test: "code128 accumulator: no read from a stop-less pattern" (synthetic, old checks 6/35 read, new 0).

## Gates (task 1 + task 2 code)
- native ctest 13/13 (test_api live-budget test flaky only at load > 600).
- WASM simd-st 14/14, 0 warnings.
- js npm test 95/95.
- soak, clipdiag (= ours-live, 30 ms, 6 thr), 100k each, all kinds:
  | seed | X | X + zxingRoi 0.65 |
  |---|---|---|
  | 20261206 | 0 | 0 |
  | 20261207 | 0 | 0 |
  | 20261208 | 1 (clip 1101, zxing src 4) | 0 |
  Before (W tree + uncommitted stitch fix): 3 on 20261208 (1101, 2245 zxing; 2549 accum).
- quick A/B vs build/W-native (1 thr, repeat 3, run concurrently): reads 1656 -> 1657 (hard 81.75 -> 81.81),
  0 false. C128 identical. Bucket p95 noise (+5..+20% on some, both builds same still path: accum is live-only,
  so changed code never runs in the suite).

## Task 2: glare transition symbol (partial)
- Accumulator erasure (acceptPath 5, `detail::g_c128Erasure`, default 1): exactly one undecided position,
  solved by the checksum; accepted only if the solved symbol was that position's frame-best in >= 2 frames,
  N in >= 3 frames, start in >= 3 frames, >= 4 frames. Test "one undecided position solved by the checksum"
  (good -> path 5, bad-check variant -> no read).
- Real clips: no gain. Live replay of Qr_glare 52-20 / 55-55 (clip_replay copy with DBG env, NODROP):
  accumulator gets almost no N votes (0-2 frames, N=5 on 55-55 = wrong) and start votes 0-2, even with
  the old stop checks (SSC=0). Blocker is upstream (anchoring / N geometry across the flip), not the last
  symbol. Dedicated per-element polarity read: not done.
- Real clips live (budget 30, tier 2): Good_code_128 yes f2fr 1, Hard_angle yes f2fr 7, glare clips NO,
  0 wrong (same as W).

## Requests
- G/pipeline owner (core/api/pipeline.cpp `zxingRoi`): live zxing-ROI Code 128 reads -> confidence 0.65
  (weak, 2-frame confirm) instead of 0.85. Tested on a scratch copy of pipeline.cpp: removes clips 1101 and
  2245 (zxing misreads bad-check fakes to a valid checksum, single frame). Patch:
  `r->confidence = (!x.still && r->symbology == Symbology::Code128) ? 0.65f : 0.85f;`
- M/docs: nothing public changed.
