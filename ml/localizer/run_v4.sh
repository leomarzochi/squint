#!/bin/sh
# v4 (agent S5): fine-tune v1 fp32 (not v2) on the v1 mix + a small motion-blur share (train_motion_s0 = 12k of 102k, ~12%),
# low LR, QAT, export v4. A/B only (-DSE_ML_USE_V4 in core/ml/model.h). Run under `nice -n 10`.
set -e
cd "$(dirname "$0")"
FB=train_fb_s0,train_fb_s1,train_fb_s2,train_fb_s3,train_fb_s4,train_fb_s5
SYN=train_syn_s0,train_syn_s1,train_syn_s2
MIX=${MIX:-train_motion_s0}
RUN=${RUN:-v4}
STEPS=${STEPS:-1500}
LR=${LR:-3e-4}
QS=${QS:-400}
python3 train.py --run $RUN --data $FB,$SYN,$MIX --steps $STEPS --lr $LR --init ../runs/v1/fp32.pt --threads 3 --workers 1 --seed 4
python3 qat.py --run $RUN --data $FB,$SYN,$MIX --steps $QS --calib 40 --threads 3 --workers 0 --seed 4
