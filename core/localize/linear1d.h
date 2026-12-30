// Classic structure-tensor 1D (linear barcode) localizer. docs/04-vision-pipeline.md §2b.
//
// Input : a downsampled Y8 frame (typically the 1/2 downsample, e.g. 640x360).
// Output: oriented candidates in FULL-RESOLUTION coordinates (quad, angleRad, moduleEstimatePx).
// Memory: caller-provided scratch (see localizeLinearScratchBytes). No heap allocation.
#pragma once
#include <cstddef>
#include <cstdint>

#include "common/types.h"

namespace se {

struct LinearLocalizerParams {
  float minCoherence = 0.6f;      // c = ((l1-l2)/(l1+l2))^2 after noise subtraction
  float energyNoiseK = 3.0f;      // block energy/pixel > K * 24 * sigma^2 (Sobel noise gain is 24 sigma^2)
  float minEnergy = 300.0f;      // absolute floor on block energy/pixel (Sobel units^2)
  float minEnergyNoisy = 0.0f;    // > 0: floor used instead when noiseSigma > 0 (noise-relative gating)
  // low-contrast tier (needs noiseSigma > 0): a block also passes with energy > lowTierNoiseK * 24 sigma^2
  // (and > lowTierMinEnergy) if its coherence exceeds lowTierCoherence. Its extra candidates are appended after the normal
  // ones (second pass, ~+0.2 ms). lowTierNoiseK = 0 disables.
  float lowTierNoiseK = 0.0f;
  float lowTierCoherence = 0.85f;
  float lowTierMinEnergy = 40.0f;
  float orientTolDeg = 12.0f;     // merge tolerance between neighboring blocks
  int minBlocks = 2;              // minimum blocks (16x16 @ stride 8) per component
  float maxExtendFrac = 0.6f;     // max quiet-zone extension per side, as fraction of the component length
  int minEdges = 8;               // min alternating edges along the scan direction (rejects step edges)
};

// Bytes of scratch needed for a `w` x `h` small image.
size_t localizeLinearScratchBytes(int w, int h);

// Finds 1D barcode candidates. Returns the number written to `out` (<= maxOut), sorted by score.
//  small        : downsampled frame
//  scaleToFull  : full-res px per small px (2 for the 1/2 downsample). Mapping assumes box downsampling:
//                 full = (small + 0.5) * scale - 0.5
//  noiseSigma   : noise sigma of `small` (Y levels); 0 = unknown (uses the absolute floors)
//  scratch      : >= localizeLinearScratchBytes(small.w, small.h) bytes (any alignment; aligned internally)
// Returns -1 if scratch is too small or arguments are invalid.
int localizeLinear(const ImageView& small, float scaleToFull, float noiseSigma, Candidate* out, int maxOut,
                   uint8_t* scratch, size_t scratchBytes, const LinearLocalizerParams* params = nullptr);

namespace detail {
extern int g_linearDebug;
extern int g_linearBand;  // test-only A/B: 0 keeps sparse components whole
extern int g_linearAxis;  // test-only A/B: 0 disables the sheared-code axis fit (agent W)  // test/debug only: print components and refinements
// Per-8x8-cell structure tensor sums (Sobel). Exposed for SIMD/scalar parity tests.
// cells: 3 * cw * ch int32 laid out as [sxx, sxy, syy] per cell, cw = ceil(w/8), ch = ceil(h/8).
void cellTensorsScalar(const ImageView& img, int32_t* cells);
void cellTensors(const ImageView& img, int32_t* cells);  // SIMD when available
}  // namespace detail

}  // namespace se
