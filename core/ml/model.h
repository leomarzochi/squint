// Active localizer model (generated weights_vN.h + its parity vectors).
// v1: shipped (F, K's FP calibration). v2 (agent R: small-module + hard-negative fine-tune, refit
// calibration; ML-only quick recall 96.3 -> 96.8, FP/frame 0.171 -> 0.116) is NOT active: it loses
// 4 QR on e2e blur-motion-8px (-5.3 pts, status/R.md). Switch = change the three lines below.
#pragma once
#include "ml/weights_v1.h"

#define SE_ML_MODEL_VERSION 1
#define SE_ML_PARITY_INPUTS "/ml/parity_inputs_v1.u8"
#define SE_ML_PARITY_EXPECTED "/ml/parity_expected_v1.i32"

namespace se::ml {
namespace model = se::ml::v1;
}  // namespace se::ml
