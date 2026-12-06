#include "doctest.h"
#include "simd/parity.h"
#include "simd/simd.h"

#include <cstdio>

TEST_CASE("simd backend reported") {
  std::printf("SIMD backend: %s (SE_SIMD=%d)\n", se::simd::backend(), SE_SIMD);
#if defined(__wasm_simd128__)
  CHECK(SE_SIMD == 1);
#endif
}

#if SE_SIMD
TEST_CASE("simd helpers match scalar semantics") {
  using namespace se::simd;
  alignas(16) uint8_t a[16], b[16], out[16];
  se::parity::Rng rng(7);
  se::parity::fillRandom(a, 16, rng);
  se::parity::fillRandom(b, 16, rng);

  store(out, evenBytes(load(a), load(b)));
  for (int i = 0; i < 8; ++i) {
    CHECK(out[i] == a[2 * i]);
    CHECK(out[8 + i] == b[2 * i]);
  }
  store(out, oddBytes(load(a), load(b)));
  for (int i = 0; i < 8; ++i) CHECK(out[i] == a[2 * i + 1]);

  alignas(16) uint16_t w[8];
  store(w, pairAddU8(load(a)));
  for (int i = 0; i < 8; ++i) CHECK(w[i] == a[2 * i] + a[2 * i + 1]);

  store(w, widenHiU8(load(a)));
  for (int i = 0; i < 8; ++i) CHECK(w[i] == a[8 + i]);

  // saturating narrow
  alignas(16) int16_t s[8] = {-5, 0, 100, 255, 256, 1000, 32767, -32768};
  store(out, narrowU16(load(s), load(s)));
  const uint8_t exp[8] = {0, 0, 100, 255, 255, 255, 255, 0};
  for (int i = 0; i < 8; ++i) CHECK(out[i] == exp[i]);
}
#endif

TEST_CASE("parity compare finds mismatches") {
  uint8_t A[12] = {}, B[12] = {};
  se::ImageView a{A, 3, 4, 3}, b{B, 3, 4, 3};
  CHECK(se::parity::compare(a, b).ok);
  B[7] = 9;
  auto m = se::parity::compare(a, b);
  CHECK_FALSE(m.ok);
  CHECK(m.x == 1);
  CHECK(m.y == 2);
  CHECK(m.maxAbsDiff == 9);
}
