#include <random>
#include <string>

#include "doctest.h"
#include "decode2d/qr_tables.h"
#include "decode2d/tests/qr_synth.h"
#include "decode2d/tests/zx_ref.h"

using namespace se::qrtest;

TEST_CASE("qr tables: codeword counts and format words") {
  CHECK(se::qr::totalCodewords(1) == 26);
  CHECK(se::qr::totalCodewords(7) == 196);
  CHECK(se::qr::totalCodewords(40) == 3706);
  CHECK(se::qr::versionWord(7) == 0x07C94);
  CHECK(se::qr::versionWord(40) == 0x28C69);
  CHECK(se::qr::formatWord(se::qr::kEcM, 0) == 0x5412);  // data 00000 -> mask only
  // placement covers exactly totalCodewords for every version
  static uint8_t func[177 * 177], bit[177 * 177];
  static uint16_t cw[177 * 177];
  for (int v = 1; v <= 40; ++v) {
    se::qr::buildFunctionMap(v, func);
    CHECK(se::qr::buildPlacement(v, func, cw, bit) == se::qr::totalCodewords(v));
  }
}

TEST_CASE("test encoder output is readable by zxing (v1-v12, all EC levels)") {
  std::mt19937 rng(1);
  int ok = 0, total = 0;
  for (int v = 1; v <= 12; ++v)
    for (int ec = 0; ec < 4; ++ec) {
      std::string text = "SE-" + std::to_string(v) + "-" + std::to_string(ec) + "-";
      while (text.size() < static_cast<size_t>(v * 3)) text.push_back(static_cast<char>('a' + rng() % 26));
      QrSymbol sym;
      REQUIRE(encodeQR(text, ec, v, -1, &sym));
      const int W = sym.dim * 4 + 64;
      Img img{W, W, std::vector<float>(static_cast<size_t>(W) * W, 230.f)};
      RenderParams rp;
      rp.modToPix = placeSymbol(sym.dim, 4.f, W / 2.f, W / 2.f, 0.f);
      renderQR(sym, rp, img);
      std::vector<uint8_t> y8;
      toY8(img, y8);
      std::string got;
      ++total;
      if (zxingReadQR(y8.data(), W, W, &got) && got == text) ++ok;
      else MESSAGE("zxing failed v" << v << " ec" << ec);
    }
  CHECK(ok == total);
}
