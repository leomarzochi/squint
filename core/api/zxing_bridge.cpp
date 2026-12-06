#include "api/zxing_bridge.h"

#include <cstring>
#include <exception>

#include "ReadBarcode.h"

namespace se::zx {

int readBarcodes(const ImageView& img, const Options& opt, DecodeResult* out, uint32_t* flags, int maxOut) {
  if (!img.data || img.w <= 0 || img.h <= 0 || maxOut <= 0) return -static_cast<int>(Status::InvalidArgument);
  try {
    ZXing::BarcodeFormats formats;
    if ((opt.symMask & 1u) && (opt.symMask & 2u))
      formats = ZXing::BarcodeFormat::QRCode | ZXing::BarcodeFormat::Code128;
    else if (opt.symMask & 1u)
      formats = ZXing::BarcodeFormat::QRCode;
    else if (opt.symMask & 2u)
      formats = ZXing::BarcodeFormat::Code128;
    else
      return 0;
    ZXing::ReaderOptions ro;
    ro.setFormats(formats)
        .setTryHarder(opt.tryHarder)
        .setTryRotate(opt.tryRotate)
        .setTryInvert(opt.tryInvert)
        .setTryDenoise(opt.tryDenoise)
        .setTextMode(ZXing::TextMode::Plain)
        .setMaxNumberOfSymbols(static_cast<uint8_t>(opt.maxSymbols < 1 ? 1 : (opt.maxSymbols > 255 ? 255 : opt.maxSymbols)));
    if (opt.minLineCount > 0) ro.setMinLineCount(static_cast<uint8_t>(opt.minLineCount > 255 ? 255 : opt.minLineCount));
    ZXing::ImageView view(img.data, img.w, img.h, ZXing::ImageFormat::Lum, img.stride);
    auto barcodes = ZXing::ReadBarcodes(view, ro);
    int n = 0;
    for (const auto& b : barcodes) {
      if (n >= maxOut) break;
      if (!b.isValid()) continue;
      Symbology sym;
      const auto f = b.format();
      if (f == ZXing::BarcodeFormat::Code128)
        sym = Symbology::Code128;
      else if (f == ZXing::BarcodeFormat::MicroQRCode || f == ZXing::BarcodeFormat::RMQRCode)
        continue;  // not in v1 scope
      else if (b.symbology() == ZXing::BarcodeFormat::QRCode)
        sym = Symbology::QR;
      else
        continue;
      DecodeResult& r = out[n];
      r.status = Status::Ok;
      r.symbology = sym;
      r.confidence = 1.0f;  // zxing has no confidence; RS / checksum validated
      const auto& pos = b.position();
      for (int i = 0; i < 4; ++i) {
        r.quad.p[i].x = static_cast<float>(pos[i].x);
        r.quad.p[i].y = static_cast<float>(pos[i].y);
      }
      const std::string text = b.text(ZXing::TextMode::Plain);
      size_t len = text.size() < static_cast<size_t>(kMaxTextBytes - 1) ? text.size() : static_cast<size_t>(kMaxTextBytes - 1);
      std::memcpy(r.text, text.data(), len);
      r.text[len] = 0;
      r.textLen = static_cast<int32_t>(len);
      uint32_t fl = 0;
      if (b.isInverted()) fl |= kFlagInverted;
      if (b.isMirrored()) fl |= kFlagMirrored;
      if (b.contentType() == ZXing::ContentType::GS1) fl |= kFlagGs1;
      if (flags) flags[n] = fl;
      ++n;
    }
    return n;
  } catch (...) {
    return -static_cast<int>(Status::InvalidArgument);
  }
}

}  // namespace se::zx
