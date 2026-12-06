// zxing-cpp baseline, isolated in its own TU: zxing headers need exceptions enabled.
#include "decode1d/tests/harness.h"

#if defined(__EMSCRIPTEN__)
// WASM test builds: the zxing baseline is a native-only comparison (its headers need exceptions).
namespace se::testh {
bool zxingRead(const ImageView&, std::string*) { return false; }
}  // namespace se::testh
#else
#include "ReadBarcode.h"

namespace se::testh {

bool zxingRead(const ImageView& full, std::string* text) {
  ZXing::ImageView iv(full.data, full.w, full.h, ZXing::ImageFormat::Lum, full.stride);
  ZXing::ReaderOptions o;
  o.setFormats(ZXing::BarcodeFormat::Code128);
  o.setTryHarder(true);
  o.setTryRotate(true);
  o.setTryInvert(false);
  auto res = ZXing::ReadBarcodes(iv, o);
  for (auto& b : res) {
    if (b.isValid() && b.format() == ZXing::BarcodeFormat::Code128) {
      *text = b.text();
      return true;
    }
  }
  return false;
}

}  // namespace se::testh
#endif
