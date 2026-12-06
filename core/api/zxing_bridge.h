// Thin bridge to vanilla zxing-cpp ReadBarcodes (the P0/P1 decode path). This is the ONLY
// translation unit of ours that includes zxing headers: it is compiled with exceptions enabled
// (zxing headers throw; zxing's QR decoder throws+catches internally), everything else keeps
// -fno-exceptions. All zxing exceptions are caught here and mapped to se::Status.
#pragma once
#include <cstdint>

#include "common/types.h"

namespace se::zx {

enum : uint32_t { kFlagInverted = 1, kFlagMirrored = 2, kFlagGs1 = 4 };

struct Options {
  uint32_t symMask = 3;  // bit0 QR, bit1 Code128 (SE_SYM_*)
  bool tryHarder = false;
  bool tryRotate = false;
  bool tryInvert = false;
  bool tryDenoise = false;
  int maxSymbols = 1;
  int minLineCount = 0;  // 1D: scanlines that must agree (0 = zxing default 2); live uses 3 (soak false reads)
};

// Decodes `img` (Y8). Fills up to maxOut results (status Ok, symbology, quad in img coords,
// confidence 1, NUL-terminated UTF-8 text) and per-result flags. Returns the count, or
// -(int)Status on failure (e.g. a zxing exception). MicroQR / rMQR reads are dropped (v1 scope).
int readBarcodes(const ImageView& img, const Options& opt, DecodeResult* out, uint32_t* flags, int maxOut);

}  // namespace se::zx
