// QR Code Model 2 tables and symbol layout (ISO/IEC 18004): versions, EC blocks, format/version
// info, masks, function-pattern map and codeword placement. Allocation-free, shared by the
// sampler, the decoder and the test encoder.
#pragma once
#include <cstddef>
#include <cstdint>

namespace se::qr {

enum EcLevel : int { kEcL = 0, kEcM = 1, kEcQ = 2, kEcH = 3 };  // same order as ZXing::QRCode::ErrorCorrectionLevel

struct QrEcGroup { uint8_t ecPerBlock, g1count, g1data, g2count, g2data; };
struct QrVersionInfo {
  uint8_t version;
  QrEcGroup ec[4];   // L, M, Q, H
  uint8_t align[7];  // alignment pattern centre coordinates, 0-terminated
};

constexpr int kMaxVersion = 40;
constexpr int kMaxDim = 17 + 4 * kMaxVersion;  // 177
constexpr int kMaxCodewords = 3706;            // v40
constexpr int kMaxBlocks = 81;                 // v40-H
constexpr uint16_t kNoCodeword = 0xFFFF;

const QrVersionInfo& versionInfo(int version);  // 1..40
inline int dimForVersion(int v) { return 17 + 4 * v; }
int totalCodewords(int version);
int numAlignCenters(int version, const uint8_t** centers);

// 15-bit format word after BCH and the 0x5412 XOR mask. Bit 14 is the first bit read (MSB).
uint16_t formatWord(int ecLevel, int mask);
// 18-bit version word (v >= 7), bit 17 = MSB.
uint32_t versionWord(int version);

inline bool maskBit(int mask, int row, int col) {
  const int i = row, j = col;
  switch (mask) {
    case 0: return ((i + j) & 1) == 0;
    case 1: return (i & 1) == 0;
    case 2: return j % 3 == 0;
    case 3: return (i + j) % 3 == 0;
    case 4: return ((i / 2) + (j / 3)) % 2 == 0;
    case 5: return (i * j) % 6 == 0;
    case 6: return (i * j) % 6 < 3;
    default: return (i + j + ((i * j) % 3)) % 2 == 0;
  }
}

// Format bit `bit` (0 = MSB/first read .. 14) position of copy 0 (around TL) or 1 (TR + BL).
void formatPos(int dim, int copy, int bit, int* row, int* col);
// Version info bit i (0 = LSB .. 17) position of copy 0 (bottom-left) or 1 (top-right).
void versionPos(int dim, int copy, int bit, int* row, int* col);

// Function module map: func[row*dim+col] = 1 for function patterns / format / version areas.
void buildFunctionMap(int version, uint8_t* func);

// Codeword placement in reading order (identical to zxing's ReadCodewords). For each module,
// cw[row*dim+col] = raw (interleaved) codeword index or kNoCodeword, bit[...] = 7 (MSB) .. 0.
// Returns the number of complete codewords (== totalCodewords(version)).
int buildPlacement(int version, const uint8_t* func, uint16_t* cw, uint8_t* bit);

// Deinterleave mapping: raw codeword index -> block index and position inside the block.
// blockLen[b] = total codewords of block b, blockData[b] = data codewords. Returns #blocks.
int buildBlockMap(int version, int ecLevel, uint8_t* blockOfRaw, uint16_t* posOfRaw, uint16_t* blockLen,
                  uint16_t* blockData, int* ecPerBlock);

// Size of the working buffers used by the layout helpers (func + cw + bit maps).
inline size_t layoutBytes(int version) {
  const size_t n = static_cast<size_t>(dimForVersion(version)) * dimForVersion(version);
  return n * (1 + 2 + 1);
}

}  // namespace se::qr
