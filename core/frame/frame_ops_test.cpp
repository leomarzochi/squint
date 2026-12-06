#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

#include "doctest.h"
#include "frame/frame_ops.h"
#include "mem/malloc_counter.h"
#include "simd/parity.h"
#include "simd/simd.h"

using namespace se;
using se::parity::Rng;

namespace {
struct Fixture {
  Arena arena;
  Fixture() { REQUIRE(arena.init(64u << 20) == Status::Ok); }
};
}  // namespace

TEST_CASE("rgbaToY: known values and SIMD parity") {
  Fixture f;
  const int sizes[][2] = {{1, 1}, {15, 3}, {16, 2}, {17, 5}, {1283, 7}, {640, 4}};
  for (auto& s : sizes) {
    const int w = s[0], h = s[1], rs = 4 * w + 12;
    auto* rgba = f.arena.allocArray<uint8_t>(static_cast<size_t>(rs) * h);
    Rng rng(w * 31 + h);
    se::parity::fillRandom(rgba, static_cast<size_t>(rs) * h, rng);
    ImageView a = f.arena.allocImage(w, h), b = f.arena.allocImage(w, h);
    rgbaToYScalar(rgba, w, h, rs, a);
    rgbaToYSimd(rgba, w, h, rs, b);
    auto m = se::parity::compare(a, b);
    CHECK_MESSAGE(m.ok, se::parity::describe(m));
    // spot-check the formula
    const uint8_t* p = rgba + 4 * (w - 1);
    CHECK(a.at(w - 1, 0) == ((77 * p[0] + 150 * p[1] + 29 * p[2] + 128) >> 8));
  }
  uint8_t px[8] = {255, 255, 255, 0, 0, 0, 0, 255};
  uint8_t out[16];
  ImageView o{out, 2, 1, 16};
  rgbaToY(px, 2, 1, 8, o);
  CHECK(out[0] == 255);
  CHECK(out[1] == 0);
}

TEST_CASE("downsample2x: box average and SIMD parity") {
  Fixture f;
  for (auto s : {std::pair{2, 2}, {33, 9}, {64, 4}, {1281, 11}, {97, 97}}) {
    const int w = s.first, h = s.second;
    ImageView src = f.arena.allocImage(w, h);
    Rng rng(w + 7 * h);
    se::parity::fillRandom(src, rng);
    ImageView a = f.arena.allocImage(w / 2, h / 2), b = f.arena.allocImage(w / 2, h / 2);
    downsample2xScalar(src, a);
    downsample2xSimd(src, b);
    auto m = se::parity::compare(a, b);
    CHECK_MESSAGE(m.ok, se::parity::describe(m));
    int x = (w / 2) - 1, y = (h / 2) - 1;
    int e = (src.at(2 * x, 2 * y) + src.at(2 * x + 1, 2 * y) + src.at(2 * x, 2 * y + 1) + src.at(2 * x + 1, 2 * y + 1) + 2) >> 2;
    CHECK(a.at(x, y) == e);
  }
}

TEST_CASE("downsampleTo: integer, 2x and arbitrary ratios") {
  Fixture f;
  ImageView src = f.arena.allocImage(1280, 720);
  Rng rng(3);
  se::parity::fillRandom(src, rng);
  ImageView q = f.arena.allocImage(320, 180);
  REQUIRE(downsampleTo(src, q) == Status::Ok);
  for (int y : {0, 77, 179})
    for (int x : {0, 100, 319}) {
      int s = 0;
      for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i) s += src.at(4 * x + i, 4 * y + j);
      CHECK(q.at(x, y) == (s + 8) / 16);
    }
  // arbitrary ratio on a constant image stays constant; on a ramp stays monotone
  ImageView c = f.arena.allocImage(101, 67);
  for (int y = 0; y < c.h; ++y)
    for (int x = 0; x < c.w; ++x) c.row(y)[x] = static_cast<uint8_t>(2 * x);
  ImageView d = f.arena.allocImage(37, 23);
  REQUIRE(downsampleTo(c, d) == Status::Ok);
  for (int x = 1; x < d.w; ++x) CHECK(d.at(x, 5) > d.at(x - 1, 5));
  CHECK(std::abs(d.at(18, 0) - 2 * 50) <= 2);
  CHECK(downsampleTo(d, c) == Status::InvalidArgument);
  // 1280x720 -> 160x120 (non-integer vertical) works
  ImageView l = f.arena.allocImage(160, 120);
  CHECK(downsampleTo(src, l) == Status::Ok);
}

TEST_CASE("cropRotated: identity, 180 degree and 90 degree mappings") {
  Fixture f;
  const int w = 40, h = 24;
  ImageView src = f.arena.allocImage(w, h);
  Rng rng(9);
  se::parity::fillRandom(src, rng);
  ImageView out = f.arena.allocImage(w, h);
  Quad id{{{0, 0}, {float(w), 0}, {float(w), float(h)}, {0, float(h)}}};
  REQUIRE(cropRotated(src, id, w, h, out) == Status::Ok);
  CHECK(se::parity::compare(src, out).ok);

  Quad r180{{{float(w), float(h)}, {0, float(h)}, {0, 0}, {float(w), 0}}};
  REQUIRE(cropRotated(src, r180, w, h, out) == Status::Ok);
  int bad = 0;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) bad += out.at(x, y) != src.at(w - 1 - x, h - 1 - y);
  CHECK(bad == 0);

  // 90 deg clockwise view: out(u, v) = src(v, h-1-u) -> out is h x w
  ImageView o90 = f.arena.allocImage(h, w);
  Quad r90{{{0, float(h)}, {0, 0}, {float(w), 0}, {float(w), float(h)}}};
  REQUIRE(cropRotated(src, r90, h, w, o90) == Status::Ok);
  bad = 0;
  for (int v = 0; v < w; ++v)
    for (int u = 0; u < h; ++u) bad += o90.at(u, v) != src.at(v, h - 1 - u);
  CHECK(bad == 0);

  // Sub-pixel: half-pixel shift of a horizontal ramp gives the in-between value.
  ImageView ramp = f.arena.allocImage(32, 4);
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 32; ++x) ramp.row(y)[x] = static_cast<uint8_t>(8 * x);
  ImageView o2 = f.arena.allocImage(10, 2);
  Quad sh{{{10.5f, 1}, {20.5f, 1}, {20.5f, 3}, {10.5f, 3}}};
  REQUIRE(cropRotated(ramp, sh, 10, 2, o2) == Status::Ok);
  CHECK(o2.at(0, 0) == 84);  // between 80 and 88
  // Degenerate quad
  Quad deg{{{0, 0}, {0, 0}, {0, 0}, {1, 1}}};
  CHECK(cropRotated(src, deg, 4, 4, f.arena.allocImage(4, 4)) == Status::InvalidArgument);
}

TEST_CASE("upsample2xBicubic: SIMD parity, constant, linear reproduction") {
  Fixture f;
  for (auto s : {std::pair{1, 1}, {5, 3}, {11, 4}, {12, 5}, {13, 7}, {64, 32}, {257, 129}}) {
    const int w = s.first, h = s.second;
    ImageView src = f.arena.allocImage(w, h);
    Rng rng(w * 13 + h);
    se::parity::fillRandom(src, rng);
    ImageView a = f.arena.allocImage(2 * w, 2 * h), b = f.arena.allocImage(2 * w, 2 * h);
    REQUIRE(upsample2xBicubicScalar(src, a, f.arena) == Status::Ok);
    REQUIRE(upsample2xBicubicSimd(src, b, f.arena) == Status::Ok);
    auto m = se::parity::compare(a, b);
    CHECK_MESSAGE(m.ok, se::parity::describe(m));
  }
  ImageView c = f.arena.allocImage(40, 20);
  for (int y = 0; y < 20; ++y)
    for (int x = 0; x < 40; ++x) c.row(y)[x] = static_cast<uint8_t>(100 + 3 * x);
  ImageView u = f.arena.allocImage(80, 40);
  REQUIRE(upsample2xBicubic(c, u, f.arena) == Status::Ok);
  for (int X = 4; X < 76; ++X) {
    double xs = X / 2.0 - 0.25;
    CHECK(std::abs(u.at(X, 10) - (100 + 3 * xs)) <= 1.0);
  }
  CHECK(upsample2xBicubic(c, c, f.arena) == Status::InvalidArgument);
}

TEST_CASE("integral images match brute force") {
  Fixture f;
  ImageView src = f.arena.allocImage(53, 31);
  Rng rng(5);
  se::parity::fillRandom(src, rng);
  IntegralImage ii = computeIntegral(src, f.arena, true);
  REQUIRE(ii.sum);
  REQUIRE(ii.sq);
  Rng r2(6);
  for (int t = 0; t < 200; ++t) {
    int x0 = r2.range(0, 52), x1 = r2.range(x0, 53), y0 = r2.range(0, 30), y1 = r2.range(y0, 31);
    uint64_t s = 0, q = 0;
    for (int y = y0; y < y1; ++y)
      for (int x = x0; x < x1; ++x) {
        s += src.at(x, y);
        q += uint64_t(src.at(x, y)) * src.at(x, y);
      }
    CHECK(ii.boxSum(x0, y0, x1, y1) == s);
    CHECK(ii.boxSq(x0, y0, x1, y1) == q);
  }
  IntegralImage i2 = computeIntegral(src, f.arena, false);
  CHECK(i2.sq == nullptr);
  CHECK(i2.boxSum(0, 0, 53, 31) == ii.boxSum(0, 0, 53, 31));
}

TEST_CASE("frame ops do not allocate") {
  Fixture f;
  ImageView src = f.arena.allocImage(256, 128), d = f.arena.allocImage(128, 64), u = f.arena.allocImage(512, 256);
  ImageView c = f.arena.allocImage(100, 50);
  Rng rng(1);
  se::parity::fillRandom(src, rng);
  Quad q{{{10, 10}, {200, 20}, {190, 110}, {5, 100}}};
  AllocCounter ac;
  downsample2x(src, d);
  (void)downsampleTo(src, c);
  (void)cropRotated(src, q, 100, 50, c);
  (void)upsample2xBicubic(src, u, f.arena);
  (void)computeIntegral(src, f.arena, true);
  CHECK(ac.delta() == 0);
}
