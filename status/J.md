# status/J (wave 3): Code128 false reads, pipeline wiring, inverted C128, soak

Owned: core/decode1d, core/api, bench/soak. Build: build/J-native, build/J-wasm, build/J-bench. No commits.

## 1. Code128 false read (soak bug class: no stop, conf 0.60, L0 raw)
- Cause: stitch path (acceptPath 2, no full line) took the stop side from spurious stop anchors: last random
  symbol + quiet zone read as "stop" at ~0.65x the real unit (clip 685: stop units 0.98 vs start 1.54).
- Fix (code128.cpp stitch): stop anchors kept only if unit within 15% of start-anchor median (`kStopUnitTol`).
  Tried start-to-stop whole-symbol residual check too: real codes resid up to -4.3 modules -> dropped.
- A/B hook `detail::g_stitchStopCheck` (test only). Repro frames: 90 frames clips 613/381/685 -> 0 reads (was 27).
- decode1d synth-quick (988 C128): GT 81.6 -> 81.7, e2e 80.2 -> 80.2, 0 wrong, negatives 0 false.
- Pipeline (live): Code128 conf < 0.7 needs same text, same track, within 2 frames (`weakConfirmed`, engine.h
  `WeakRead[4]`). Costs weak positives 1 frame. Still mode unchanged.
- Tests: test_decode1d "soak repro" (fixtures core/tests/data/decode1d/soak/*.pgm, old path reads, new does not);
  test_pipeline "weak Code 128 ... 2-frame" (stop check off: frame 1 = 0 results, frame 2 = 1; on: 0/4).

## 2. Pipeline wiring (core/api/pipeline.cpp)
- Fallback phase after the main cascade, only if nothing read + time left: full-res localizeLinear when frame was
  localized at 1/2 (> 960 px wide); `localizeQRInRois` 2x on ML 2D boxes <= 160 px. Dedupe vs earlier candidates.
  Flag `SE_PIPE_FALLBACK_LOC 0x40`.
- K's diff applied as-is (BudgetPolicy shapeBudget/endFrame, `allowC128Level1`, `SE_PIPE_BUDGET_CAPPED 0x80`).
- L's diff (bench/patches/L-pipeline-deblur-smooth.diff) applied, cleaned (no goto; kC2Stretch = smooth-along-bars
  rotated crop then falls through to the crop steps). Changes vs L: crop zxing needs zxingOn (else heap allocs per
  frame: alloc test failed) and runs in **still mode only** (live: 2 false reads / 30k fake-code128 frames).
- Live zxing (ROI, full frame): `minLineCount 3` (was zxing default 2). fake-code128-only soak 30k, seed 20261202:
  G baseline 6 false (2 our L0 conf 0.6, 4 zxing ROI/full) -> J 0.
- L's "still result depends on image order" (glare-large 84.2 vs 86.8): not reproduced. 84.2 with bucket alone,
  with glare-small first, threads 1/2/4, repeat 1/3. Still path has no cross-image state found (still confirmer
  stateless, tracker off, cost EMA only gates with a deadline).
- 5 ms budget (40 hard frames), load ~2: native worst 5.30 ms, WASM simd-st worst 6.9 ms (node). Under load 30+:
  native outliers 8-16 ms all in the stats stage (descheduling).

## 3. Inverted Code128
- `Code128Options::invertPolarity` (profile negated). Before: inverted fails as-is (test).
- Pipeline c128-raw: L0 failed with edges but no anchor (bestAnchored < 2, edgeDensity >= 0.5) -> L0 again inverted.
  Result flags bit0 (inverted). Tests: decode1d inverted (0/180/20 deg + blur), pipeline still + live (33 ms budget).
- Gate tried first on box mean / quiet-zone luma: fails (localizer quads loose, include background).

## 4. Soak (bench/soak/run_chunks.sh, ours-live, 30 ms budget, 100k chunks, seeds 20261201+)
Final binary (J + K + L diffs + live zxing fix), 6 threads, 640x360, 30-frame clips, 8 negative kinds.
- **ours-live 1M frames, 10 chunks: 0 wrong results -> < 3e-6/frame (95% bound).** Target < 1e-5: met.
  Chunks 45-2135 s (load 20-80 from other agents), each < 38 min limit. JSON + logs: bench/out/soak-J/.
- zxing-vanilla, seeds 20261201-02 (200k): 2 wrong (1e-5/frame), both fake-code128 bad-check.
  (I's wave-2 run: 25 / 200k on other seeds.)
- Before the live zxing fix (bench/out/soak-J-preZxFix, 300k): 4 wrong (1.3e-5), all fake-code128 bad-check, conf 0.85
  via zxing (crop zxing from L's diff + zxing ROI). Pre-K/L binary (soak-J-preKL, 200k): 0 wrong.
- Runner: perl alarm+exec did not stop a 65-min chunk -> replaced by a sleep/kill watchdog.

## 5. Bench quick
Quiet A/B, G binary vs J (all diffs), run side by side, 1 thread each, repeat 3, load 2.6/3.1.
bench/out/J-ours-quick.json. hard 75.6 -> **81.2**, overall 78.3 -> **83.4**, false 0/0. Medians equal or lower.
- read rate up: motion-5 93->100, motion-8 55->84, motion-12 36->63, defocus-2 58->71, defocus-3 13->25,
  glare-large 75->84, contrast-15 54->62, contrast-10 3->24, small-1.5 80->84. Down: small-1.2 19.7->18.4 (1 image).
- p95 flags (> 5% and > 0.5 ms): glare-stripe 117->139 ms, contrast-15 260->297, small-3px 5.0->6.4, angle-60
  17.1->18.1. Still mode = full cascade, more steps tried on failing images; justified by read gains (L's smooth/
  zxing-crop steps). Other buckets p95 equal or lower (small-2px 16->5.5, glare-large 173->130).
- Live 5 ms budget (test_pipeline, 40 hard frames): native worst 5.4-5.5 ms (G binary same run 5.05-5.18), WASM
  simd-st 6.9 ms. Under heavy load (other agents) J had runs with stats stage 5-8x slower (8-15 ms worst); G binary
  not seen doing that in 7 runs. Same stats code -> likely contention, not proven. Watch this test.

## 6. dist
All green first: native ctest 13/13, WASM simd-st ctest 14/14 (0 warnings), npm test 74/74, smoke 40/40 x3.
`SE_WASM_BUILD_PREFIX=J wasm/build.sh` -> dist/engine, then js copy-engine + size-check. gz -9:
simd-st.wasm 403.6 KB, simd-mt 408.3 KB, scalar-st 395.1 KB (budget 450/470: ok; was 402.7/408.5/394.8).
JS wrapper 25.5 KB (budget 30).

## 7. Still-mode order (L: glare-large 84.2 vs 86.8)
- Not reproduced: glare-large 84.2 alone, after glare-small / negatives / blur-12 + contrast-10, threads 1/2/4,
  repeat 1/3. Still path state reviewed: still confirmer stateless (cooldown -1), tracker / weak reads / budget
  policy / adaptive live-only, cost EMAs only gate with a deadline. No leak found -> L's 86.8 likely another build.
- Test added: test_pipeline "still: se_decode_image results do not depend on image order" (6 images, C128 blur /
  inverted / 1.5 px, QR glare / 2 px, negative, mixed sizes; fresh engine each vs one engine forward vs reverse:
  identical text/level/source). Passes native + WASM.

## Not done
- Code128 L1 chunking (K's request): backlog, skipped per coordinator.

## Requests
- **L (docs/08 + js types):** new `SE_PIPE_FALLBACK_LOC 0x40`, `SE_PIPE_BUDGET_CAPPED 0x80`; se_result.flags bit0 now
  also set for inverted Code128; live weak Code128 (conf < 0.7) emitted 1 frame later (2-frame confirm).
