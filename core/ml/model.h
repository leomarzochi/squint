// Active localizer model (generated weights_vN.h + its parity vectors).
// v1: shipped (F, K's FP calibration). v2 (agent R: small-module + hard-negative fine-tune) is NOT active:
// it loses 4 QR on e2e blur-motion-8px (status/R.md). v3 (agent M: v2 + motion-blur data): see status/M.md.
// Switch = change the three lines below. -DSE_ML_USE_V3 builds v3 for A/B without touching the default.
#pragma once
#if defined(SE_ML_USE_V4)  // v4 (agent S5: v1 fp32 + ~12% motion-blur mix, low LR): A/B only, status/S5.md
#include "ml/weights_v4.h"
#define SE_ML_MODEL_VERSION 4
#define SE_ML_PARITY_INPUTS "/ml/parity_inputs_v4.u8"
#define SE_ML_PARITY_EXPECTED "/ml/parity_expected_v4.i32"
namespace se::ml {
namespace model = se::ml::v4;
}  // namespace se::ml
#elif defined(SE_ML_USE_V3)
#include "ml/weights_v3.h"
#define SE_ML_MODEL_VERSION 3
#define SE_ML_PARITY_INPUTS "/ml/parity_inputs_v3.u8"
#define SE_ML_PARITY_EXPECTED "/ml/parity_expected_v3.i32"
namespace se::ml {
namespace model = se::ml::v3;
}  // namespace se::ml
#else
#include "ml/weights_v1.h"

#define SE_ML_MODEL_VERSION 1
#define SE_ML_PARITY_INPUTS "/ml/parity_inputs_v1.u8"
#define SE_ML_PARITY_EXPECTED "/ml/parity_expected_v1.i32"

namespace se::ml {
namespace model = se::ml::v1;
}  // namespace se::ml
#endif
