// RS erasure decoding (zxing librscpp via qr_zxing_bridge) at the capacity boundary 2e + E <= n - k.
#include <algorithm>
#include <cstring>
#include <random>

#include "doctest.h"
#include "decode2d/qr_zxing_bridge.h"
#include "decode2d/qr_tables.h"
#include "decode2d/tests/qr_synth.h"
#include "decode2d/tests/zx_ref.h"
#include <string>
#include <vector>

using namespace se;

namespace {
struct Block {
  int n, k;
};
void randomCodeword(std::mt19937& rng, int n, int k, uint8_t* cw) {
  for (int i = 0; i < k; ++i) cw[i] = static_cast<uint8_t>(rng());
  qrtest::rsEncode(cw, k, n - k, cw + k);
}
// picks `count` distinct positions in [0,n)
void pick(std::mt19937& rng, int n, int count, int* out) {
  int idx[256];
  for (int i = 0; i < n; ++i) idx[i] = i;
  for (int i = 0; i < count; ++i) {
    const int j = i + static_cast<int>(rng() % (n - i));
    std::swap(idx[i], idx[j]);
    out[i] = idx[i];
  }
}
}  // namespace

TEST_CASE("rs: random errors + erasures at the capacity boundary decode exactly") {
  std::mt19937 rng(7);
  const Block blocks[] = {{26, 19}, {26, 9}, {44, 28}, {70, 44}, {100, 76}, {134, 106}, {153, 123}, {46, 16}};
  int trials = 0, ok = 0;
  for (const Block& B : blocks) {
    const int ecc = B.n - B.k;
    for (int E = 0; E <= ecc - 2; E += std::max(1, ecc / 7)) {
      const int e = (ecc - E) / 2;  // 2e + E <= ecc, maximal
      for (int t = 0; t < 40; ++t) {
        uint8_t cw[256], rx[256];
        randomCodeword(rng, B.n, B.k, cw);
        std::memcpy(rx, cw, B.n);
        int pos[256];
        pick(rng, B.n, E + e, pos);
        for (int i = 0; i < E + e; ++i) {
          uint8_t delta;
          do delta = static_cast<uint8_t>(rng()); while (i >= E && delta == 0);  // real errors are non-zero
          rx[pos[i]] ^= delta;
        }
        const int used = qr::rsDecodeBlock(rx, B.n, ecc, pos, E);
        ++trials;
        if (used >= 0 && std::memcmp(rx, cw, B.n) == 0) ++ok;
        else MESSAGE("fail n=" << B.n << " k=" << B.k << " E=" << E << " e=" << e << " used=" << used);
      }
    }
  }
  CHECK(ok == trials);
}

TEST_CASE("rs: beyond capacity is detected (never a silent wrong codeword at slack >= 3)") {
  std::mt19937 rng(11);
  int wrong = 0, rejected = 0, trials = 0;
  for (int t = 0; t < 4000; ++t) {
    const int n = 70, k = 44, ecc = 26;
    uint8_t cw[256], rx[256];
    randomCodeword(rng, n, k, cw);
    std::memcpy(rx, cw, n);
    const int E = static_cast<int>(rng() % 20);
    const int e = (ecc - E) / 2 + 1 + static_cast<int>(rng() % 3);  // over capacity
    int pos[256];
    pick(rng, n, std::min(n, E + e), pos);
    for (int i = 0; i < E + e && i < n; ++i) rx[pos[i]] ^= static_cast<uint8_t>(1 + rng() % 255);
    const int used = qr::rsDecodeBlock(rx, n, ecc, pos, E);
    ++trials;
    if (used < 0 || used > ecc - 3) ++rejected;
    else if (std::memcmp(rx, cw, n) != 0) ++wrong;
  }
  CHECK(wrong == 0);
  CHECK(rejected == trials);
}

TEST_CASE("rs: erasure-only up to numECC and no-error fast path") {
  std::mt19937 rng(3);
  uint8_t cw[256], rx[256];
  randomCodeword(rng, 44, 28, cw);
  std::memcpy(rx, cw, 44);
  CHECK(qr::rsDecodeBlock(rx, 44, 16, nullptr, 0) == 0);
  int pos[16];
  pick(rng, 44, 16, pos);
  for (int i = 0; i < 16; ++i) rx[pos[i]] = 0;
  CHECK(qr::rsDecodeBlock(rx, 44, 16, pos, 16) == 16);
  CHECK(std::memcmp(rx, cw, 44) == 0);
  CHECK(qr::rsDecodeBlock(rx, 44, 16, pos, 17) == -1);  // invalid: more erasures than parity
}

TEST_CASE("zxing patch E-1: DecodeWithErasures corrects erased + wrong codewords per block") {
  using namespace se::qrtest;
  std::mt19937 rng(5);
  int ok = 0, total = 0, plainOk = 0;
  for (int v : {2, 5, 7}) {
    QrSymbol sym;
    std::string text = "erasure-test-" + std::to_string(v);
    REQUIRE(encodeQR(text, se::qr::kEcM, v, 3, &sym));
    const int dim = sym.dim, n = se::qr::totalCodewords(v);
    std::vector<uint8_t> func(dim * dim), bit(dim * dim);
    std::vector<uint16_t> cw(dim * dim);
    se::qr::buildFunctionMap(v, func.data());
    se::qr::buildPlacement(v, func.data(), cw.data(), bit.data());
    // destroy ~ (numECC-3) codewords of every block: erase them all (flags) and flip their modules
    const se::qr::QrEcGroup& g = se::qr::versionInfo(v).ec[se::qr::kEcM];
    const int nb = g.g1count + g.g2count;
    std::vector<uint8_t> flags(n, 0);
    const int perBlock = g.ecPerBlock - 3;
    for (int k = 0; k < n && k < perBlock * nb; ++k) flags[k] = 1;  // raw order: consecutive k hit all blocks
    std::vector<uint8_t> m = sym.m;
    for (int i = 0; i < dim * dim; ++i)
      if (cw[i] != se::qr::kNoCodeword && flags[cw[i]] && (rng() & 1)) m[i] ^= 1;
    std::string got;
    int used = -1;
    ++total;
    if (zxingDecodeWithErasures(m.data(), dim, flags.data(), n, &got, &used) && got == text) ++ok;
    // without the flags the same damage is beyond capacity
    if (zxingDecodeWithErasures(m.data(), dim, nullptr, 0, &got, &used) && got == text) ++plainOk;
  }
  CHECK(ok == total);
  CHECK(plainOk == 0);
}
