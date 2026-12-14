# Z status (2026-12-08)
## 1 CI: done
- ci.yml: checkout/setup-node/upload-artifact/download-artifact v4 -> v5 (node24 runtime). 3 jobs kept. app node-version 20 unchanged. Untested until push.
## 2 Scoreboard ours refresh: done
- build/Z-native native-release, all modules. quick 83.8% hard 81.8% 0 false; full 83.7%/81.6% 0 false; zxing-samples 98.7% hard 0 false.
- Load 5-20 (others on box, load hit 800 earlier). p95 numbers noisy; quick row = best of 3 runs.
- Files: bench/out/Z-ours-{quick,full,zxing}.json. make-scoreboard.sh now points at them + new --real columns.
- NOTE: bench/out/ours-quick.json was being overwritten by another agent (build/Y-base) -> I use Z- copies.
## 3 p95 A/B T vs Z (quick, 1 thr, repeat 3, 3 interleaved rounds, load 9-20): report only
- Reads: T 1656, Z 1657 (hard 81.75 -> 81.81). 0 false both.
- p95: NOISE. Same binary spreads 4.1..7.2 ms (clean), 2x on slow buckets. Delta sign mixed: min-of-3 overall -9%, median +28%.
- Buckets >5% on both min and median: blur-motion-2px (+10/+8), blur-defocus-2 (+65/+39), glare-small (+91/+90), dark-0.3 (+18/+82), angle-0 (+19/+20), angle-60 (+24/+69), small-module-1.2px (+65/+45), blur-motion-12px (+10/+6). Opposite sign: contrast-40, dark-0.15? (min -10, med +32 = noise).
- Verdict: no proof of real regression; glare-small (+90% both stats, 3/3 Z runs 38-63 vs T 20-31) is the one worth a quiet recheck: it is the glare-mask bucket. Total CPU user-time per run: T 295/292/295 s, Z 345/248/494 s (load-contaminated).
- Tool: bench/report/ab_p95.py A*.json -- B*.json
## 4 Clip replay comparators: done (stills per frame, not live pipeline)
- bench/real/make_stills_suite.py dumps all frames of truth clips as PNG (bench/out/real-stills, 9 clips, 567 frames); run-stills.mjs runs zbar-wasm, jsqr, quagga2, zxing-wasm (already bench devDeps, nothing new).
- Frames read (of frames): ours/zxing-vanilla/zbar/zxing-wasm/jsqr/quagga2
  - Good_code_128 61: 61/61/61/61/-/0
  - Hard_angle 58: 43/0/55/0/-/0  <- zbar beats ours (55 vs 43)
  - Bent 58: 3/0/0 (zbar 2 false)/0/0/-
  - Foil x2, Qr_glare x4: 0 everywhere.
- zbar 2 false reads (Bent). quagga2 0 on all Code 128 (even Good_code_128). jsQR 0 on all QR.
- Results json: bench/report/baselines/{zbar-wasm,zxing-wasm,jsqr,quagga2}-real.json
- Caveat: ours = still full cascade, no deadline, per frame; not live tracker.
## Requests (core)
- Hard_angle: zbar reads 55/58 frames, ours 43/58 still. Worth a look (code128 sheared axis).
- Quiet recheck of glare-small p95.
