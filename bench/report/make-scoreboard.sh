#!/usr/bin/env bash
# Regenerates bench/report/SCOREBOARD.md from the bench/out + bench/web/results JSONs (agent I, wave 2).
cd .
SOAKS="--soak bench/out/soak-zxing-vanilla-200k.json --soak bench/out/soak-ours-live-200k.json"
[ -f bench/out/soak-ours-live-800k-seed2.json ] && SOAKS="$SOAKS --soak bench/out/soak-ours-live-800k-seed2.json"
CMPS=""
for e in zbar-wasm zxing-wasm jsqr quagga2; do
  CMPS="$CMPS --cmp quick:$e:bench/report/baselines/$e-quick.json --cmp zxing-samples:$e:bench/report/baselines/$e-zxing-samples.json"
done
python3 bench/report/scoreboard.py --out bench/report/SCOREBOARD.md \
 --note "Engine: dist/engine 0.2.0 (ABI 2, agent G final, core/api/pipeline.cpp md5 1cc0f15e). Native runs: build/I-native, frozen binary. ours = se_decode_image (still mode: full cascade, NO deadline, so the large p95 is expected and justified); ours-live = se_process_frame with a 30 ms budget (soak)." \
 --note "Read rates are load-independent. Latency: quick and zxing-samples ran on 1 thread with repeat 3 at load ~3–5; synth-full ran on 3 threads with repeat 1 (read rate only, latency contended)." \
 --note "Soak: a second 800k ours-live run (seed 20261128) was stopped at 59 min (over the 1 h rule). Its 2 dumped false reads have the same signature as the 200k one: Code128 without a stop pattern, D level 0, raw frame, conf 0.60 (status/I.md)." --note "Browser replay: headless Chrome 157, desktop i7, crossOriginIsolated, auto variant (simd-mt), load 2→32 during the hard set (other agents). The hard clips (bench/web/clips/hard) are new: moving glare, oscillating motion-blur sweeps, dim + noise." \
 --suite quick:bench/out/ours-quick.json:bench/report/baselines/zxing-vanilla-quick.json \
 --suite full:bench/out/ours-full.json:bench/report/baselines/zxing-vanilla-full.json \
 --suite zxing-samples:bench/out/ours-zxing.json:bench/report/baselines/zxing-vanilla-zxing-samples.json \
 $CMPS --compact full --compact zxing-samples $SOAKS \
 --replay bench/web/results/replay-wave2-synthetic.json --replay bench/web/results/replay-wave2-hard.json \
 --ml bench/out/ml-only-quick.json
