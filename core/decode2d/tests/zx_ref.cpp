#include "decode2d/tests/zx_ref.h"

#include "BitMatrix.h"
#include "DecoderResult.h"
#include "ReadBarcode.h"
#include "qrcode/QRDecoder.h"

namespace se::qrtest {
int zxingReadQR(const uint8_t* y8, int w, int h, std::string* text) {
  ZXing::ImageView iv(y8, w, h, ZXing::ImageFormat::Lum);
  ZXing::ReaderOptions opts;
  opts.setFormats(ZXing::BarcodeFormat::QRCode);
  opts.setTryHarder(true);
  auto res = ZXing::ReadBarcodes(iv, opts);
  int n = 0;
  for (auto& r : res) {
    if (!r.isValid()) continue;
    if (n == 0 && text) {
      const auto& b = r.bytes();
      text->assign(b.begin(), b.end());
    }
    ++n;
  }
  return n;
}
bool zxingDecodeWithErasures(const uint8_t* modules, int dim, const uint8_t* erasureFlags, int numFlags,
                             std::string* text, int* ecUsed) {
  ZXing::BitMatrix bm(dim, dim);
  for (int y = 0; y < dim; ++y)
    for (int x = 0; x < dim; ++x)
      if (modules[y * dim + x]) bm.set(x, y);
  auto r = ZXing::QRCode::DecodeWithErasures(bm, erasureFlags, numFlags, ecUsed);
  if (!r.isValid()) return false;
  *text = r.content().utf8();
  return true;
}

}  // namespace se::qrtest
