#!/bin/sh
# v3 (agent M): fine-tune v2 fp32 with motion-blur-always synth data (train_motion) on top of the v2 mix, QAT, export v3.
# Data: build_cache('train_motion_s0', 12000, 801, [(None,'train_motion')]*12000, 'synth', 3); val_motion: 800, 899.
set -e
cd "$(dirname "$0")"
FB=train_fb_s0,train_fb_s1,train_fb_s2,train_fb_s3,train_fb_s4,train_fb_s5
SYN=train_syn_s0,train_syn_s1,train_syn_s2
NEW=train_small_s0,train_small_s1,train_neg_s0,train_motion_s0
STEPS=${STEPS:-1500}
QS=${QS:-400}
python3 train.py --run v3 --data $FB,$SYN,$NEW --steps $STEPS --lr 5e-4 --init ../runs/v2/fp32.pt --threads 2 --workers 2 --seed 3
python3 qat.py --run v3 --data $FB,$SYN,$NEW --steps $QS --calib 40 --threads 2 --workers 0 --seed 3
python3 export.py --run v3 --version 3 --min-score 0.3 --cell-thr 0.25
