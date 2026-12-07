# Agent N (wave 4): C128 L1 chunking, QR finder speed, P4 gate, flaky test
Owned: core/decode1d, core/decode2d, core/sched, core/api, bench/. Builds: build/N-native, build/N-wasm. No git.
Baseline = J's final binary (copy: scratchpad se-bench-J = build/J-native/bench/cli/se-bench, 28 Nov 14:59).

## 1. Code128 L1 chunking: DONE (decode1d + api)
- `Code128Resume` (code128.h, caller-owned, ~9 KB, no heap) + `Code128Options::resume`. templateDecode = resumable state
  machine (extent search slices of ~48 evals, kernel fit, 2 shift passes, 4 symbols per chunk). timeUp polled between.
- Suspend -> OutOfBudget + `Code128Info::suspended`; no arbitration on a suspended call (final call sees exactly the
  records of one uninterrupted call). Resume re-runs the edge line (~0.15 ms), restores model-based records + run state.
- Cross-frame: run in progress re-aligned on its scanline's edges (same-polarity pair vote, `alignEdges`); no match ->
  run restarts (`info.realigned` -1); direction change > 0.15 rad -> all dropped.
- bench_decode1d `l1chunk`: 22 conds x 5 + 100 negatives, split after 1/2/5 polls: **0 mismatches**, 19/19 reads.
  Chunk med 0.34 ms, p90 0.70 (incl. edge line), one-call med 8.8 ms (load ~20).
- Pipeline: per-track slot `C1Resume` (engine.h, 8 x), valid 15 frames on same track id. L1 resumes via track
  resumePos; pending resume forces L1 enabled. Chunked L1 gate = 1.0 ms left (`kC1MinMs`) instead of full stepCost.
  Cut-off calls not fed to stepCost EMA. Test hook `se::pipe::detail::g_c1TestPolls`.
- Tests: test_decode1d "level-1 chunking" (fixtures core/tests/data/decode1d/l1chunk/*.pgm, `bench_decode1d
  l1fixtures`): chunked == one call (status/text/conf/quad) at 6 split points, shifted frame, alternating frames
  (realign), direction change. test_pipeline "chunked Code 128 level 1 resumes" (3/12 polls per frame, read level 1,
  0 heap allocs).

## 2. QR finder speed: see numbers below
- K's "1.17 ms" was min-of-5 at load ~40. Same tool at load 3-10: current (J) 0.56-0.69 ms -> already in band.
- New default scan (live): every 2nd row + **two-sided fill-in** (odd row scanned around hits of both even neighbours;
  `qr::g_fill2`, rowMode 1). One-sided fill-in (old rowMode 1) lost 1.5 px 58->43, 2 px 97->88 (qr_bench, n=60).
  Two-sided: qr_bench read rates within 1 image/60 on all 22 conds (hard 85.9 -> 86.0), 2000 negatives 0 false.
  Time (QRABROW, 300 scenes, min-of-5, interleaved): 0.563 -> 0.474 ms (-16%), 0.688 -> 0.583 at higher load.
- Fill-in changed candidate sets on failing still images: bogus 2-finder triples (dim ~170, no timing) cost ~50-300
  ms each in the still cascade (glare-small p95 +35%). Fixes: 2-finder + inferred-third hypotheses capped at dim 101
  (`kMax2FinderDim`, was 190); decodeQR skips an orientation with v >= 20 and neither timing pattern
  (`g_noTimingMaxVersion`). qr_bench (every-row) read rates identical. Test: v20/22/25 still read.
- `localizeQR(..., rowMode)` / `localizeQRInRois(..., rowMode)` new last arg (-1 default, 0 every row); pipeline
  uses default everywhere.
- Test: test_decode2d "2-row scan with two-sided fill-in" (30 small-module renders: every-row 27, fill2 27, 1-sided 24).

## Bench quick A/B (J binary vs N, side by side, 1 thr, repeat 3, load 3.6/4.5): bench/out/N-{baseJ,ours}-quick.json
- hard 81.2 -> 81.6, overall 83.4 -> 83.7, false 0/0. Up: motion-8 84.2->85.5, motion-12 63.2->65.8, glare-large
  84.2->85.5, glare-stripe 67.1->69.7, contrast-15 61.8->63.2. Down: defocus-3 25.0->23.7 (1 image, < 2 pts).
- p95: no bucket up > 5%. overall 173.6 -> 146.6 ms, hard 174.6 -> 144.2, negatives 375 -> 313; medians all <= J
  except small-1.2 (65 -> 74, p95 244 -> 228).

## 3. P4 gate: MET (bench quick still)
- Still-mode QR `minSlack` 3 -> 2 (`kQrStillMinSlack`, erasure retries may use one more parity symbol). qr_bench
  glare-on-data 38.3 -> 43.3 %, 2000 negatives 0 false. Live keeps 3 (soak unaffected).
- glare-large 84.2 -> 85.5 (minSlack), motion-8 84.2 -> 85.5 (qr_0034, via the fill-in finder), 0 false.
- Tried, no gain: L1 template box 3.5 u (motion-8 C128 GT 58% unchanged), more erasure steps (QRERASE=8).
  The 8 failing motion-8 C128 images are not read by the decoder even with GT candidates (deblur-limited).

## 4. Flaky 5 ms test: DONE
- Native gate: worst per-frame **thread CPU** <= 6.5 ms + wall median <= 5.5 + wall p90 <= 6.5. WASM (no thread clock):
  wall median <= 6.0, p90 <= 8.0. Seen at load ~50: wall worst 18 ms, cpu worst 5.45 -> pass (old test: fail).

## 5. Linux CI alloc (coordinator): FIXED (by reasoning, no libstdc++ locally)
- pipeline.cpp candidate ranking used `std::stable_sort`: libstdc++ always grabs a temporary buffer via operator new
  (`_Temporary_buffer`), libc++ only for n > 128 -> 1 alloc on frames with candidates. Replaced by an inline stable
  insertion sort (n <= 24, same order). No other stable_sort/inplace_merge in core.

## Gates
- ctest native 13/13; WASM simd-st 14/14, 0 warnings. Bench A/B above. Soak 200k (seeds 20261206-07, 4 thr,
  bench/out/soak-N): **0 wrong results** (95% bound 1.5e-5). 40k side-by-side soak J vs N: engine ms/frame equal
  (med 9.6 / 10.1, p95 12.9 / 12.7).
- dist rebuilt (wasm/build.sh, prefix N): simd-st 412 KB gz, simd-mt 418, scalar-st 404; smoke tests ok.
- Note: pipeline_test chunked case checks `chunked >= 2` (WASM: first frames precede the track).

## Requests
- **M (docs/08 + js types):** new `SE_PIPE_C1_CHUNKED 0x100` (live: Code 128 L1 cut by deadline or resumed).
