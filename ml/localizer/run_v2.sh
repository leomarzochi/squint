#!/bin/sh
# v2 (agent R): fine-tune v1 fp32 with small-module + hard-negative synth data, QAT, export v2, calibrate.
# Data (seeds fixed; ml/data, gitignored):
#   python3 -c "import dataset as d; d.build_cache('train_small_s0', 10000, 501, [(None,'train_small')]*10000, 'synth', 4)"
#   (train_small_s1: seed 502; train_neg_s0: 8000, seed 601, 'train_neg'; val_small: 1000, 599; val_neg: 1000, 699)
set -e
cd "$(dirname "$0")"
FB=train_fb_s0,train_fb_s1,train_fb_s2,train_fb_s3,train_fb_s4,train_fb_s5
SYN=train_syn_s0,train_syn_s1,train_syn_s2
NEW=${NEW:-train_small_s0,train_small_s1,train_neg_s0}
STEPS=${STEPS:-2000}
QS=${QS:-400}
MLDUMP=${MLDUMP:-../../build/R-native/core/ml/ml_dump}
python3 train.py --run v2 --data $FB,$SYN,$NEW --steps $STEPS --lr 1e-3 --init ../runs/v1/fp32.pt --threads 4 --workers 2 --seed 2
python3 qat.py --run v2 --data $FB,$SYN,$NEW --steps $QS --calib 40 --threads 4 --workers 2 --seed 2
python3 export.py --run v2 --version 2 --min-score 0.3 --cell-thr 0.25
python3 final_eval.py --run v2 --version 2 > ../runs/v2/final_eval.md   # score threshold picked on val_syn
echo "set --min-score from final_eval.md, rebuild ml_dump, then:"
echo "python3 calibrate.py --model model_v2.json --ml-dump $MLDUMP --data val_syn,val_small,val_neg --out ../runs/v2/calib.json"
echo "python3 export.py --run v2 --version 2 --min-score <thr> --cell-thr 0.25 --calib ../runs/v2/calib.json"
echo "python3 reference_infer.py --model model_v2.json --export-tests 24 --data bench_synth-quick"
