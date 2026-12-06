/*
* Copyright 2016 Nu-book Inc.
* Copyright 2016 ZXing authors
*/
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifndef ZXING_SE_NO_PATCHES
#include "ByteArray.h"
#include "QRErrorCorrectionLevel.h"
#include <cstdint>
#endif

namespace ZXing {

class DecoderResult;
class BitMatrix;

namespace QRCode {

DecoderResult Decode(const BitMatrix& bits);

#ifndef ZXING_SE_NO_PATCHES
// [web-scan-engine patch E-1, see third_party/PATCHES.md]
// Decodes the data bit stream (modes, ECI, structured append, FNC1) of an already
// error-corrected Model 2 QR symbol. `dataBytes` are the de-interleaved data codewords.
DecoderResult DecodeBitStreamModel2(ByteArray&& dataBytes, int versionNumber, ErrorCorrectionLevel ecLevel, bool isMirrored);

// Like Decode(), but with per-codeword erasure flags (index = raw/interleaved codeword order as
// read by ReadCodewords; non-zero = erased). Erasures are passed to the RS decoder per block, so
// 2*errors + erasures <= numECC per block can be corrected. A block with more than numECC - 2
// erasures fails. If `ecUsed` is non-null it receives max over blocks of (2*errors + erasures).
DecoderResult DecodeWithErasures(const BitMatrix& bits, const uint8_t* erasureFlags, int numFlags, int* ecUsed = nullptr);
#endif

} // QRCode
} // ZXing
