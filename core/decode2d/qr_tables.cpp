#include "decode2d/qr_tables.h"

#include <cstring>

namespace se::qr {

#include "decode2d/qr_version_table.inc"

const QrVersionInfo& versionInfo(int version) {
  if (version < 1) version = 1;
  if (version > kMaxVersion) version = kMaxVersion;
  return kQrVersions[version - 1];
}

int totalCodewords(int version) {
  const QrEcGroup& g = versionInfo(version).ec[0];
  return g.g1count * (g.g1data + g.ecPerBlock) + g.g2count * (g.g2data + g.ecPerBlock);
}

int numAlignCenters(int version, const uint8_t** centers) {
  const QrVersionInfo& vi = versionInfo(version);
  int n = 0;
  while (n < 7 && vi.align[n]) ++n;
  if (centers) *centers = vi.align;
  return n;
}

static uint32_t bchRemainder(uint32_t value, uint32_t poly) {
  int msb = 31;
  while (msb >= 0 && !(poly >> msb & 1)) --msb;
  for (int b = 31; b >= msb; --b)
    if (value >> b & 1) value ^= poly << (b - msb);
  return value;
}

uint16_t formatWord(int ecLevel, int mask) {
  static constexpr int kEcBits[4] = {1, 0, 3, 2};  // L, M, Q, H
  const uint32_t data = static_cast<uint32_t>(kEcBits[ecLevel & 3] << 3 | (mask & 7));
  const uint32_t word = data << 10 | bchRemainder(data << 10, 0x537);
  return static_cast<uint16_t>(word ^ 0x5412);
}

uint32_t versionWord(int version) {
  const uint32_t v = static_cast<uint32_t>(version);
  return v << 12 | bchRemainder(v << 12, 0x1F25);
}

void formatPos(int dim, int copy, int bit, int* row, int* col) {
  if (copy == 0) {
    // read order: (8,0..5), (8,7), (8,8), (7,8), (5..0,8)
    if (bit < 6) { *row = 8; *col = bit; }
    else if (bit == 6) { *row = 8; *col = 7; }
    else if (bit == 7) { *row = 8; *col = 8; }
    else if (bit == 8) { *row = 7; *col = 8; }
    else { *row = 14 - bit; *col = 8; }
  } else {
    // read order: (dim-1..dim-7, 8), then (8, dim-8..dim-1)
    if (bit < 7) { *row = dim - 1 - bit; *col = 8; }
    else { *row = 8; *col = dim - 8 + (bit - 7); }
  }
}

void versionPos(int dim, int copy, int bit, int* row, int* col) {
  const int a = bit / 3, b = dim - 11 + bit % 3;
  if (copy == 0) { *row = b; *col = a; }
  else { *row = a; *col = b; }
}

static void setRegion(uint8_t* f, int dim, int r0, int c0, int h, int w) {
  for (int r = r0; r < r0 + h; ++r)
    for (int c = c0; c < c0 + w; ++c)
      if (r >= 0 && r < dim && c >= 0 && c < dim) f[r * dim + c] = 1;
}

void buildFunctionMap(int version, uint8_t* func) {
  const int dim = dimForVersion(version);
  std::memset(func, 0, static_cast<size_t>(dim) * dim);
  // finders + separators + format areas (9x9 at TL, 9x8 / 8x9 at the others)
  setRegion(func, dim, 0, 0, 9, 9);
  setRegion(func, dim, 0, dim - 8, 9, 8);
  setRegion(func, dim, dim - 8, 0, 8, 9);
  // timing
  setRegion(func, dim, 6, 8, 1, dim - 16);
  setRegion(func, dim, 8, 6, dim - 16, 1);
  // alignment patterns
  const uint8_t* ac;
  const int na = numAlignCenters(version, &ac);
  for (int i = 0; i < na; ++i)
    for (int j = 0; j < na; ++j) {
      if ((i == 0 && j == 0) || (i == 0 && j == na - 1) || (i == na - 1 && j == 0)) continue;
      setRegion(func, dim, ac[i] - 2, ac[j] - 2, 5, 5);
    }
  if (version >= 7) {
    setRegion(func, dim, dim - 11, 0, 3, 6);
    setRegion(func, dim, 0, dim - 11, 6, 3);
  }
}

int buildPlacement(int version, const uint8_t* func, uint16_t* cw, uint8_t* bit) {
  const int dim = dimForVersion(version);
  const int total = totalCodewords(version);
  const size_t n = static_cast<size_t>(dim) * dim;
  for (size_t i = 0; i < n; ++i) { cw[i] = kNoCodeword; bit[i] = 0; }
  bool up = true;
  int bitsRead = 0;
  for (int x = dim - 1; x > 0; x -= 2) {
    if (x == 6) --x;
    for (int k = 0; k < dim; ++k) {
      const int y = up ? dim - 1 - k : k;
      for (int c = 0; c < 2; ++c) {
        const int xx = x - c;
        const int idx = y * dim + xx;
        if (func[idx]) continue;
        const int cwi = bitsRead >> 3;
        if (cwi < total) {
          cw[idx] = static_cast<uint16_t>(cwi);
          bit[idx] = static_cast<uint8_t>(7 - (bitsRead & 7));
        }
        ++bitsRead;
      }
    }
    up = !up;
  }
  return bitsRead >> 3 >= total ? total : bitsRead >> 3;
}

int buildBlockMap(int version, int ecLevel, uint8_t* blockOfRaw, uint16_t* posOfRaw, uint16_t* blockLen,
                  uint16_t* blockData, int* ecPerBlock) {
  const QrEcGroup& g = versionInfo(version).ec[ecLevel & 3];
  const int nb = g.g1count + g.g2count;
  const int ec = g.ecPerBlock;
  for (int b = 0; b < nb; ++b) {
    blockData[b] = b < g.g1count ? g.g1data : g.g2data;
    blockLen[b] = static_cast<uint16_t>(blockData[b] + ec);
  }
  const int shortData = g.g1data;  // group 2 blocks (if any) have one more data codeword
  int k = 0;
  for (int i = 0; i < shortData; ++i)
    for (int b = 0; b < nb; ++b) { blockOfRaw[k] = static_cast<uint8_t>(b); posOfRaw[k] = static_cast<uint16_t>(i); ++k; }
  for (int b = g.g1count; b < nb; ++b) { blockOfRaw[k] = static_cast<uint8_t>(b); posOfRaw[k] = static_cast<uint16_t>(shortData); ++k; }
  for (int i = 0; i < ec; ++i)
    for (int b = 0; b < nb; ++b) {
      blockOfRaw[k] = static_cast<uint8_t>(b);
      posOfRaw[k] = static_cast<uint16_t>(blockData[b] + i);
      ++k;
    }
  if (ecPerBlock) *ecPerBlock = ec;
  return nb;
}

}  // namespace se::qr
