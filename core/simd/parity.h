// Test helpers for SIMD <-> scalar parity checks (test code only; may allocate).
//
//   se::parity::Rng rng(42);
//   se::parity::fillRandom(buf, n, rng);
//   auto m = se::parity::compare(a, b);   // m.ok, m.x, m.y, m.a, m.b, m.count
//   CHECK_MESSAGE(m.ok, se::parity::describe(m));
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "common/types.h"

namespace se::parity {

// Deterministic xorshift32 so native and WASM tests see identical inputs.
struct Rng {
  uint32_t s;
  explicit Rng(uint32_t seed = 0x1234567u) : s(seed ? seed : 1u) {}
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
  }
  uint8_t u8() { return static_cast<uint8_t>(next() >> 24); }
  int range(int lo, int hi) { return lo + static_cast<int>(next() % static_cast<uint32_t>(hi - lo + 1)); }
  float uniform() { return (next() >> 8) * (1.0f / 16777216.0f); }
};

inline void fillRandom(uint8_t* p, size_t n, Rng& rng) {
  for (size_t i = 0; i < n; ++i) p[i] = rng.u8();
}

inline void fillRandom(const ImageView& v, Rng& rng) {
  for (int y = 0; y < v.h; ++y) fillRandom(v.row(y), static_cast<size_t>(v.w), rng);
}

struct Mismatch {
  bool ok = true;
  int count = 0;   // number of differing pixels
  int x = -1, y = -1;
  int a = 0, b = 0;
  int maxAbsDiff = 0;
};

// Bit-exact comparison of two Y8 images (only the w x h payload, padding ignored).
inline Mismatch compare(const ImageView& A, const ImageView& B) {
  Mismatch m;
  if (A.w != B.w || A.h != B.h) {
    m.ok = false;
    m.count = -1;
    return m;
  }
  for (int y = 0; y < A.h; ++y) {
    const uint8_t* ra = A.row(y);
    const uint8_t* rb = B.row(y);
    for (int x = 0; x < A.w; ++x) {
      if (ra[x] != rb[x]) {
        int d = std::abs(int(ra[x]) - int(rb[x]));
        if (m.ok) { m.x = x; m.y = y; m.a = ra[x]; m.b = rb[x]; }
        m.ok = false;
        ++m.count;
        if (d > m.maxAbsDiff) m.maxAbsDiff = d;
      }
    }
  }
  return m;
}

// Compare arbitrary arrays.
template <class T>
inline Mismatch compareArrays(const T* a, const T* b, size_t n) {
  Mismatch m;
  for (size_t i = 0; i < n; ++i) {
    if (!(a[i] == b[i])) {
      if (m.ok) { m.x = static_cast<int>(i); m.a = static_cast<int>(a[i]); m.b = static_cast<int>(b[i]); }
      m.ok = false;
      ++m.count;
    }
  }
  return m;
}

inline const char* describe(const Mismatch& m) {
  static char buf[160];
  if (m.ok) return "ok";
  std::snprintf(buf, sizeof buf, "%d mismatches, first at (%d,%d): %d vs %d, max |d|=%d", m.count, m.x, m.y, m.a, m.b,
                m.maxAbsDiff);
  return buf;
}

}  // namespace se::parity
