// Shared contract types for every core module. Owned by the coordinator:
// do not change field layouts without updating docs/02-architecture.md and telling the other module owners.
#pragma once
#include <cstddef>
#include <cstdint>

namespace se {

enum class Status : int32_t {
  Ok = 0,
  NotFound = 1,        // nothing detected / decoded (normal outcome)
  ChecksumFailed = 2,
  EcFailed = 3,        // Reed–Solomon could not correct
  OutOfBudget = 4,     // deadline hit; caller may resume later
  InvalidArgument = 5,
  OutOfMemory = 6,
};

// Non-owning 8-bit grayscale (Y8) view. data[y * stride + x]. stride >= w.
struct ImageView {
  uint8_t* data = nullptr;
  int w = 0;
  int h = 0;
  int stride = 0;
  uint8_t* row(int y) const { return data + static_cast<ptrdiff_t>(y) * stride; }
  uint8_t at(int x, int y) const { return data[static_cast<ptrdiff_t>(y) * stride + x]; }
};

struct PointF { float x = 0, y = 0; };

// Corners in order: top-left, top-right, bottom-right, bottom-left (in the code's own frame).
struct Quad { PointF p[4]; };

// v1 tier-1 symbologies: QR Code and Code 128 (incl. GS1-128). Others reserved.
enum class Symbology : int32_t {
  None = 0,
  QR = 1,
  Code128 = 2,
};

enum class CandidateKind : int32_t { Unknown = 0, Linear1D = 1, Matrix2D = 2 };

// Output of localizers (classic or ML), in FULL-RESOLUTION frame pixel coordinates.
struct Candidate {
  Quad quad;               // oriented region; for 1D the bars run along p0->p3 (vertical edges)
  CandidateKind kind = CandidateKind::Unknown;
  float score = 0;         // 0..1, higher = more likely a code
  float angleRad = 0;      // 1D: direction of the scan line (perpendicular to bars)
  float moduleEstimatePx = 0; // 0 if unknown
};

// Frame statistics (docs/04-vision-pipeline.md §1).
struct FrameStats {
  float meanLuma = 0;
  uint8_t p2 = 0, p50 = 0, p98 = 0;
  float noiseSigma = 0;
  float saturatedRatio = 0;
  float sharpness = 0;
};

constexpr int kMaxTextBytes = 4096;

struct DecodeResult {
  Status status = Status::NotFound;
  Symbology symbology = Symbology::None;
  Quad quad;               // full-resolution frame coords
  float confidence = 0;    // 0..1
  int32_t textLen = 0;     // bytes in text (UTF-8, not NUL-terminated necessarily)
  char text[kMaxTextBytes] = {};
};

}  // namespace se
