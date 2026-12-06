// Layer table types for the int8 localizer graph (filled by the generated weights_vN.h).
#pragma once
#include <cstdint>

namespace se::ml {

enum class LayerOp : int32_t { Stem = 0, Depthwise = 1, Pointwise = 2, Head = 3 };

// One layer of the quantized graph. Activations are NHWC uint8 (zero-point 0), channel stride = coutPad.
struct LayerDesc {
  LayerOp op;
  int32_t cin, cout, coutPad;
  int32_t stride, dilation;
  int32_t inH, inW, outH, outW;
  const int8_t* w;      // packed weights (see ml/localizer/export.py)
  const int32_t* bias;  // [coutPad]
  const int32_t* mult;  // [coutPad] requant multipliers (nullptr for Head)
  int32_t shift;        // requant shift (one per layer)
  int32_t residual;     // Pointwise only: add the block input (input of the preceding Depthwise)
  int32_t resMulA, resMulB, resShift;
};

}  // namespace se::ml
