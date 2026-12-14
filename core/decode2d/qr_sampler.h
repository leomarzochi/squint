// P3.8 QR grid fit + soft sampling (docs/04 §6c).
//
// From three finder centres (full-res), fit module->pixel homography, refine it with the
// alignment pattern(s) (template search) and the timing patterns (per-row/column offsets, for mild
// curvature), then sample every module with a 3x3 bilinear footprint (0.5 module wide), threshold
// it against the light/dark levels of its 7x7-module neighbourhood and produce soft bits
// s in [-1,1] (stored as int8 * 127, > 0 = dark) plus glare erasure flags.
#pragma once
#include <cstddef>
#include <cstdint>

#include "common/types.h"
#include "decode2d/qr_geom.h"

namespace se {

struct QrFinderTriple {
  PointF tl, tr, bl;  // finder centres, full-res pixels (TR/BL as seen in the image, unmirrored)
  float module = 0;   // module size, px
  float mTL = 0, mTR = 0, mBL = 0;  // per-finder module sizes (0 = unknown), used for perspective
};

struct QrGrid {
  int version = 0, dim = 0;
  qr::Homography H;          // module coords -> full-res pixel coords
  int8_t* soft = nullptr;    // dim*dim, row-major (row = v), > 0 = dark
  uint8_t* erased = nullptr; // dim*dim, 1 = glare erasure
  float contrast = 0;        // median local half-range (grey levels)
  int alignFound = 0;        // alignment patterns located
  bool timingRow = false, timingCol = false;  // timing corrections applied
  float timingQuality = 0;   // fraction of timing edges found (both directions averaged)
};

// Estimated version from the finder geometry (1..40).
int estimateQrVersion(const QrFinderTriple& f, float* dimOut = nullptr);

size_t qrSampleScratchBytes(int version);

// Number of mesh fit variants (QrSampleParams::meshVariant).
int qrMeshVariants();

struct QrSampleParams {
  int effort = 0;              // 0: alignment BR + timing; 1+: all alignment patterns, residual field
  const uint8_t* glareMask = nullptr;  // same layout as the frame (stride), non-zero = glare
  bool autoGlare = true;       // without a mask: saturated modules become erasures (if paper not overexposed)
  float footprint = 0.5f;      // footprint size in modules
  float brShiftU = 0, brShiftV = 0;  // BR anchor shift (modules), used when no alignment pattern pins it
  float sharpen = 0;           // module-grid deblur: v += sharpen * (v - mean of 4 neighbours)
  bool mesh = false;           // non-planar warp mesh instead of the homography (v <= 10, ~5-10 ms native)
  int meshVariant = 0;         // mesh fit weights, 0 .. qrMeshVariants() - 1
  bool (*timeUp)(void*) = nullptr;  // mesh only: deadline hook, checked per node (sampling fails when up)
  void* timeUpCtx = nullptr;
};

// Returns false if the geometry is degenerate or the code leaves the frame by too much.
bool sampleQrGrid(const ImageView& frame, const QrFinderTriple& f, int version, const QrSampleParams& p,
                  uint8_t* scratch, size_t scratchBytes, QrGrid* out);

}  // namespace se
