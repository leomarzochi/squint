#include "decode2d/qr_zxing_bridge.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>

#include "DecoderResult.h"
#include "ReedSolomon.h"
#include "qrcode/QRDecoder.h"

namespace se::qr {

int rsDecodeBlock(uint8_t* cw, int n, int numEcc, const int* erasures, int numErasures) {
  if (n <= 0 || numEcc <= 0 || numEcc >= n || numErasures < 0 || numErasures > numEcc) return -1;
  for (int i = 0; i < numErasures; ++i)
    if (erasures[i] < 0 || erasures[i] >= n) return -1;
  auto uec = ZXing::ReedSolomonDecode(ZXing::RSField::QRCode, std::span<uint8_t>(cw, static_cast<size_t>(n)), numEcc,
                                      std::span<const int>(erasures, static_cast<size_t>(numErasures)));
  if (!uec) return -1;
  return static_cast<int>(std::lround((1.0 - *uec) * numEcc));
}

bool decodeBitStream(const uint8_t* data, int n, int version, int ecLevel, bool mirrored, char* text, int cap,
                     int* textLen, char* aimModifier) {
  *textLen = 0;
  ZXing::ByteArray bytes(n);
  if (n) std::memcpy(bytes.data(), data, static_cast<size_t>(n));
  auto res = ZXing::QRCode::DecodeBitStreamModel2(std::move(bytes), version,
                                                 static_cast<ZXing::QRCode::ErrorCorrectionLevel>(ecLevel & 3), mirrored);
  if (!res.isValid()) return false;
  const std::string s = res.content().utf8();
  const int len = static_cast<int>(std::min<size_t>(s.size(), static_cast<size_t>(cap)));
  std::memcpy(text, s.data(), static_cast<size_t>(len));
  *textLen = len;
  if (aimModifier) *aimModifier = res.content().symbology.modifier;
  return true;
}

}  // namespace se::qr
