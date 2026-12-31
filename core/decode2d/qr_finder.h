// P3.3 QR finder-pattern localizer (docs/04 §2c).
//
// Input: a Y8 image (normally the 1/2 downsample of the frame) and the factor that maps its
// coordinates to the full-resolution frame. Output: se::Candidate (kind Matrix2D) with the
// full-res quad in code order TL, TR, BR, BL (TL/TR/BL carry finder patterns) and
// moduleEstimatePx in full-res pixels. Candidates built from 2 finders + an inferred third (glare,
// occlusion) are also returned, with a lower score.
// Cost (wave 2): running-sum binarizer + SIMD transition scan, 2 pyramid levels; ~0.8 ms WASM
// simd-st at 640x360 on the bench Mac (was 2.8 ms). No heap allocation.
#pragma once
#include <cstddef>
#include <cstdint>

#include "common/types.h"
#include "mem/arena.h"

namespace se {

size_t localizeQRScratchBytes(int w, int h);

// Returns the number of candidates written to out (<= maxOut), highest score first.
// Returns 0 if the scratch buffer is too small (see localizeQRScratchBytes).
// rowMode: -1 = default (qr::g_rowMode: every 2nd row + two-sided fill-in, ~-16% time), 0 = every
// row (still images: full effort, no candidate-set change on failing images).
// thinInk: without a triple, look again for finders with thin or bold ink and finders cut by the label edge.
int localizeQR(const ImageView& img, float scaleToFull, Candidate* out, int maxOut, uint8_t* scratch,
               size_t scratchBytes, int rowMode = -1, bool thinInk = false);

// ROI-restricted finder (ML-guided path): runs localizeQR on the axis-aligned bounding box of each
// ROI quad (rois[] in FULL-res coords, i.e. img coords * scaleToFull), padded by padFrac of its
// longer side (min 16 px). Output quads are full-res; duplicates from overlapping ROIs are dropped.
// Same scratch as localizeQR (localizeQRScratchBytes of the largest ROI, or of img to be safe; with
// upsampling, of 2x the largest ROI). upsampleArena != null: each ROI is bicubic-upsampled 2x first
// (small modules, < ~2 px), the arena holds the upsampled crop (~5 * roiW * roiH bytes).
int localizeQRInRois(const ImageView& img, float scaleToFull, const Candidate* rois, int nRois, Candidate* out,
                     int maxOut, uint8_t* scratch, size_t scratchBytes, float padFrac = 0.15f,
                     Arena* upsampleArena = nullptr, int rowMode = -1);

namespace qr {

// Test hook: the finder binarization (mode 0 = SIMD, 1 = scalar reference of the same algorithm,
// 2 = wave-1 integral-image binarizer). bin is w*h bytes (0/1), scratch >= localizeQRScratchBytes.
void binarizeForTest(const ImageView& img, uint8_t* scratch, size_t scratchBytes, uint8_t* bin, int mode);

struct FinderHit {
  float x = 0, y = 0;  // centre, image coords (continuous, pixel centres at i + 0.5)
  float module = 0;    // module size estimate in px
  int count = 0;       // number of supporting row hits
};

// Local search for one finder pattern around (px,py) (full-res coords), within ~`radiusMod`
// modules of the prediction. Uses a window-local threshold, no scratch beyond the stack.
// Returns true and the refined centre/module size if a pattern is found.
bool findFinderNear(const ImageView& img, float px, float py, float moduleEst, float radiusMod, FinderHit* out,
                    bool thinInk = false);

// Symbol dimension from the runs along a timing pattern between two finder centres a and b that
// were already shifted onto the timing row (mA, mB: module size along the line at each end).
// Returns 0 if the runs are irregular or the count is not a valid dimension near dimEst.
int timingRunDim(const ImageView& img, PointF a, PointF b, float mA, float mB, float dimEst, float* score = nullptr);

// Correction factor for run-length based module sizes of a finder whose code axis is (dx, dy).
float rotationRunCorrection(float dx, float dy);

}  // namespace qr
}  // namespace se
