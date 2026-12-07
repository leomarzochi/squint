# Q: P2.5 comparators (still suites)
- runner: bench/web/scripts/run-stills.mjs + stills.html (headless Chrome, 1 page, 1 worker). devDeps in bench/web: @undecaf/zbar-wasm 0.11.0 (LGPL, bench only), jsqr 1.4.0, @ericblade/quagga2 1.14.1.
- baselines: bench/report/baselines/{zbar-wasm,zxing-wasm,jsqr,quagga2}-{quick,zxing-samples}.json. scoreboard.py --cmp + make-scoreboard.sh; SCOREBOARD regenerated.
- sanity: zxing-wasm = native zxing-vanilla exactly (quick 1081/1976, zxing-samples 146/158).
- quick hard QR/C128 %: ours 71.7/79.4, zxing 55.6/42.1, zbar 33.9/6.1, jsqr 8.8/-, quagga2 -/7.2.
- zxing-samples hard QR/C128 %: ours 97.8/100, zxing 91.2/100, zbar 70.6/90.9, jsqr 69.1/-, quagga2 -/45.5.
- false reads: quick zbar 1, quagga2 28, jsqr 0. zxing-samples zbar 9, jsqr 10, quagga2 1.
- timing caveat: load 5-47 (ML training). quick: zbar/zxing-wasm/quagga2 repeat 3, jsqr repeat 1 (0.6 s/img); zxing-samples repeat 1. Browser main thread, not comparable to native. quagga2 ms include its image load.
- scoring: n/a engines run own symbology + negatives only. n/a not counted as miss. Per-symbology tables in SCOREBOARD.
- not done: full suite (not asked), clip replay for zbar/jsqr/quagga2 (replay still zxing-wasm only).
