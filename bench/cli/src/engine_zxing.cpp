// zxing-vanilla: zxing-cpp ReadBarcodes with QR + Code128 and otherwise default options. The baseline.
#include "ReadBarcode.h"
#include "engine.h"

#include <chrono>

namespace bench {
namespace {

class ZXingVanilla final : public Engine {
 public:
  ZXingVanilla() {
    opts_.setFormats(ZXing::BarcodeFormat::QRCode | ZXing::BarcodeFormat::Code128);
    opts_.setTextMode(ZXing::TextMode::Plain);  // formatting only; the bench escapes controls itself
  }
  void decode(const uint8_t* y, int w, int h, DecodeOutput& out) override {
    auto t0 = std::chrono::steady_clock::now();
    ZXing::ImageView iv(y, w, h, ZXing::ImageFormat::Lum);
    auto res = ZXing::ReadBarcodes(iv, opts_);
    auto t1 = std::chrono::steady_clock::now();
    out.stages.emplace_back("zxing.ReadBarcodes", std::chrono::duration<double, std::milli>(t1 - t0).count());
    for (auto& r : res) {
      if (!r.isValid()) continue;
      Detection d;
      auto f = ZXing::Symbology(r.format());
      d.symbology = f == ZXing::BarcodeFormat::QRCode ? "qr" : f == ZXing::BarcodeFormat::Code128 ? "code128" : ZXing::ToString(r.format());
      d.text = r.text();
      auto& p = r.position();
      for (int i = 0; i < 4; ++i) {
        d.quad[2 * i] = float(p[i].x);
        d.quad[2 * i + 1] = float(p[i].y);
      }
      out.detections.push_back(std::move(d));
    }
  }

 private:
  ZXing::ReaderOptions opts_;
};

EngineRegistrar reg("zxing-vanilla", "zxing-cpp ReadBarcodes, formats QR|Code128, default options (baseline)",
                    [] { return std::unique_ptr<Engine>(new ZXingVanilla()); });

}  // namespace
}  // namespace bench
