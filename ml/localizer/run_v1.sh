#!/bin/sh
# Reproduces the v1 model (seeds fixed). Stage 1 (fallback data only) must have produced ml/runs/v1/last.pt:
#   python3 train.py --run v1 --data train_fb_s0,...,train_fb_s5 --steps 2500   (stopped after the first save)
# Stage 2: fallback + ml/synth mix, fresh cosine; then QAT, export, eval (fp32 vs int8), parity vectors.
set -e
cd "$(dirname "$0")"
FB=train_fb_s0,train_fb_s1,train_fb_s2,train_fb_s3,train_fb_s4,train_fb_s5
SYN=${SYN:-train_syn_s0,train_syn_s1,train_syn_s2}
S2=${S2:-1400}
QS=${QS:-400}
cp ../runs/v1/last.pt ../runs/v1/stage1.pt
python3 train.py --run v1 --data $FB,$SYN --steps $S2 --lr 1.5e-3 --init ../runs/v1/stage1.pt --threads 4 --workers 2 --seed 1
python3 qat.py --run v1 --data $FB,$SYN --steps $QS --calib 40 --threads 4 --workers 2
python3 -c "import dataset as d; d.build_cache('val_syn', 1500, 99, None, 'synth', 6)"   # threshold tuning set
python3 export.py --run v1 --min-score 0.5 --cell-thr 0.25
python3 final_eval.py --run v1 > ../runs/v1/final_eval.md   # picks the score threshold on val_syn (0.314)
python3 export.py --run v1 --min-score 0.314 --cell-thr 0.25
python3 reference_infer.py --export-tests 24 --data bench_synth-quick
echo DONE
