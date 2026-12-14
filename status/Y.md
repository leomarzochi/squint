# Agent Y: QR non-planar warp mesh (V's proposal)
Builds: build/Y-native, build/Y-base (-DSE_QR_MESH_FALLBACK=0, A/B), build/Y-wasm. No git. No pipeline.cpp edits.
Scratch tools: scratchpad/Y/dev (ydev: decode / gridf direct sampling from a triple, truth codewords incl. mixed
segments for the arm label, oracle mesh fit, overlays).

## What
- qr_sampler.cpp: `QrSampleParams::mesh` = 2D node mesh (2^k+1 per side, spacing >= 3 modules, v <= 10), bilinear
  per cell. Nodes fitted greedily outward from finders + alignment (predict from fitted neighbours, 5x5 + 3x3
  search). Score: polarity-free gridness B/(B+W) + known function modules (finders, separators, timing,
  alignment, 1-module quiet ring) + border step. Known/border normalised by GLOBAL contrast (patch-std
  normalisation was biased: 107 vs 265 module errors). 4 weight variants (kMeshVar); RS decides.
- qr_decode.cpp: fallback only after normal sampling + variants + BR ring fail; effort >= 1, 3 real finders,
  v <= 10, max 1 hypothesis per decodeQR call, 2 variants (g_meshVariants; 1 var = 15/58 Bent, 2 = 18, 4 = 18),
  skipped when homography grid >= 2 % erased. Fit aborts after sweep 1 if < nn nodes moved > 0.4 module (planar).
  Deadline hook (opt.timeUp) checked every 8 nodes.
- Hooks: qr::g_meshFallback (A/B, SE_QR_MESH_FALLBACK), g_meshOnly / g_meshVariants (dev), g_meshOracle (dev).
- Debug: g_debug >= 2 prints TRIPLE + H; >= 3 prints MESH nodes.

## Results
- Bent truth = v2-L mask 2, MIXED segments (byte '{"id":"' + numeric + byte). Byte-only truth was wrong.
- Bent module errors (20 frames w/ 3-finder triple): homography ~150, mesh ~8-20.
- Bent still frames (ydev, effort 2): 18/58 read (0 before), 0 wrong. 18 of the 20 frames with a 3-finder
  triple. Remaining 38 frames: third finder not found (finder detection limit, not geometry).
- Effort 1 (live Q1 path) only 1/20 crops read: effort-1 finder search (radius 2, no corner 2) misses the triple.
- Foil: mesh 290 -> ~80 module errors, almost all in the centre logo; ~35 % cw wrong > H capacity 32 %.
  Logo-blob erasure tried (3x3 dark seeds), did not trigger, removed. Only 6/116 Foil frames have a 3-finder triple.
- Arm (Qr_glare 57-04/53): mesh does not help (30 module errors both); errors photometric (foil glare patches).
- qr_bench curvature (n=100): mild 87 -> 100 %, strong 42 -> 47, curvature+tilt 48 -> 66, hard 59.0 -> 71.0 %, 0 wrong.
- Cost: mesh fit ~8 ms native per variant (unloaded ~0.7 ms normal sampler), only on failing 3-finder candidates.

## Gates
- native ctest 13/13 (pipeline 5 ms budget test needed the per-node deadline check).
- tests: "qr mesh: bent real label reads only with the warp mesh fallback" (core/tests/data/real/qr_bent_crop.pgm),
  "qr mesh: synthetic curvature ..." (no wrong reads, mesh >= homography).
- WASM simd-st: 0 warnings, ctest 5/5.
- quick A/B (build/Y-base = -DSE_QR_MESH_FALLBACK=0 vs mesh, load ~2): read identical every bucket (1656/2052),
  0 false reads. p95: noise +-50 % run to run (localize, untouched, also moved 2x). 3x interleaved on suspect
  buckets: glare-small 11.9 -> 14.1 ms (+19 %, decode stage 3.4 -> 5.7 ms: mesh on the 4 unread glare QRs),
  glare-large +2 %, rest within noise or lower. glare-small regression JUSTIFIED: +2 ms abs, only failing 3-finder QR
  candidates; no feature separates glare from bend (node offset count and roughness both ~same).
- real bench (run_real.py): live 1/11 both, 0 wrong. still: Bent 0/5 -> 1/5. still cost on unread QR clips up
  (Foil 362 -> 813 ms, glare ~same) : still mode only.

## Requests / next
- Live: Bent still not read live at effort 1. Options (pipeline owner / next agent): search the 4th quad corner at
  effort 1 when only 2 finders found, or run the effort-2 decode once per track on persistent QR candidates.
- Foil: needs logo erasure + better finder detection (thin-ring Mondelez finders).
- Speed: per-fit cost ~4*dim^2*34*5 bilinear samples; candidates: checkerboard coarse stage, fewer variants live.

## Follow-up (coordinator): mesh once per item, skip under glare
- QrOptions.allowMesh/meshRan; Item.qrMeshTried; runQr: mesh only if not yet run this item/frame and saturatedRatio < 0.0005.
- quick A/B (ours, 3 base vs 2 new, interleaved): read 1658/1658 identical, negatives 0. p95 glare-small -19%, glare-large -20%. Flagged contrast-40 +10/+6%, angle-0 +6/+9% (~3 ms buckets, 0.2-0.4 ms; change only removes work) = noise.
- ctest 13/13. Not run: wasm, run_real.py (live Bent).
