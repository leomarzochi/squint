// QR decode from a candidate: finder refinement -> grid fit + soft sampling -> soft format /
// version decoding -> codewords -> RS (hard, then erasures of the least confident codewords) ->
// zxing bit-stream decoding. Also exports per-codeword soft values for multi-frame fusion.
#pragma once
#include <cstddef>
#include <cstdint>

#include "common/types.h"

namespace se {

struct QrOptions {
  // 0: one orientation, estimated version (+ version info), hard + erasure RS.
  // 1: + version +-1, both 2-finder orientations, re-sample with alternative footprint.
  // 2: + all 4 quad rotations (for quads from the ML localizer), wider finder search.
  int effort = 0;
  bool (*timeUp)(void*) = nullptr;  // deadline callback, checked between attempts
  void* timeUpCtx = nullptr;
  // Erasure retries accept a block only if 2*errors + erasures <= numECC - minSlack.
  int minSlack = 3;
  bool autoGlare = true;  // without a mask, saturated modules become erasures
  // Bottom-right anchor search rings (effort >= 1, v <= 6 without an alignment pattern), 8r samplings each.
  // -1 = auto: 1 when a deadline hook (timeUp) is set (live), else 4 (still images).
  int maxAnchorRing = -1;
  // Warp-mesh fallback (effort >= 1): allowMesh = false skips it; *meshRan is set when it ran, so the caller
  // can run it once per item across several decodeQR calls (cost cap, status/Y.md glare-small p95).
  bool allowMesh = true;
  bool* meshRan = nullptr;
  bool thinInk = false;  // finder search also accepts rings printed too thin or too bold (foil)
};

// Soft codewords of one frame (for fusion). Bits are MSB first, after unmasking, > 0 = bit 1.
constexpr int kQrFusionMaxVersion = 20;
constexpr int kQrFusionMaxCodewords = 1085;  // totalCodewords(20)
struct QrSoftCodewords {
  int version = 0, ecLevel = -1, mask = -1;
  bool mirrored = false;
  int numCodewords = 0;
  float quality = 0;  // mean codeword confidence, 0..1: best grid of the call, and its weight in the fusion
  Quad quad;
  int8_t bits[kQrFusionMaxCodewords * 8];
  uint8_t erased[kQrFusionMaxCodewords];
};

size_t decodeQRScratchBytes(int maxVersion = 40);

// glareMask: optional, same layout (w, h, stride) as frame, non-zero = glare.
// softOut: optional; filled whenever the format information was decoded (even if RS failed),
// for versions <= kQrFusionMaxVersion.
DecodeResult decodeQR(const ImageView& frame, const Candidate& c, const QrOptions& opt, const uint8_t* glareMask,
                      uint8_t* scratch, size_t scratchBytes, QrSoftCodewords* softOut = nullptr);

// Per-track multi-frame fusion (docs/04 §5): per-bit sums of soft values, keyed by
// version + EC level + mask. No heap; ~26 KB per instance.
class QrFusionAccumulator {
 public:
  void reset();
  // Adds one grid, weighted by its quality squared. newFrame = false: another (better) grid of the last frame.
  // A grid with a different key replaces the accumulator if that has at most one frame or if the key came up
  // kRivalFrames times in a row, otherwise it is ignored (returns false).
  bool add(const QrSoftCodewords& f, bool newFrame = true);
  DecodeResult tryDecode(const QrOptions& opt) const;
  int frames() const { return frames_; }
  int version() const { return version_; }

 private:
  static constexpr int kRivalFrames = 3;
  int version_ = 0, ecLevel_ = -1, mask_ = -1, n_ = 0, frames_ = 0, rivals_ = 0;
  int weight_ = 0;
  bool mirrored_ = false;
  Quad quad_;
  int16_t sum_[kQrFusionMaxCodewords * 8] = {};
  uint8_t cnt_[kQrFusionMaxCodewords] = {};
};

namespace qr {
// Debug counters (profiling only; not thread-safe, never read in production).
// Phases: 0 main sampling, 1 BR anchor ring search, 2 re-sample variants.
struct DecodeStats {
  long calls[3] = {}, samples[3] = {}, rs[3] = {}, hits[3] = {}, ringHits[5] = {}, varHits[3] = {};
};
extern DecodeStats g_stats;
// Decodes raw (interleaved) codewords with per-codeword confidence (0..255, low = doubtful)
// and forced erasures. Used by decodeQR and the fusion accumulator. Returns Ok on success.
Status decodeCodewords(int version, int ecLevel, bool mirrored, const uint8_t* raw, const uint8_t* conf,
                       const uint8_t* forcedErased, const QrOptions& opt, DecodeResult* out, int* ecUsedOut);
}  // namespace qr

}  // namespace se
