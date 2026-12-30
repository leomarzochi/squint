// Grayscale sub-pixel Code 128 reader. docs/04-vision-pipeline.md §6a (blur) and §5 (glare, 1D part).
//
// Never binarizes. For one candidate it:
//  1. samples N scanlines directly from the full-res frame along the candidate direction (bilinear,
//     each line = mean of `rowsPerLine` adjacent rows along the bars), skipping glare-masked samples;
//  2. smooths with a derivative-of-Gaussian (sigma from module/blur/noise), finds derivative extrema
//     above a noise-adaptive threshold, refines them with parabolic sub-pixel interpolation;
//  3. runs a beam search over Code 128 symbols scored by edge-to-similar-edge distances (tolerant to
//     ink spread), with a penalized "merged narrow element" hypothesis for blur; validates with the
//     mod-103 checksum, the stop pattern and quiet zones; both scan directions;
//  4. stitches partial reads (anchored on start or stop) from several scanlines by voting per
//     symbol position (glare);
//  5. decodes code sets A/B/C, SHIFT, FNC4 and FNC1 (GS1-128).
// No heap allocation: all working memory comes from the caller's scratch buffer.
#pragma once
#include <cstddef>
#include <cstdint>

#include "common/types.h"

namespace se {

constexpr int kC128MaxSymbols = 96;        // data symbols incl. checksum
constexpr int kC128MaxLineSamples = 4096;  // samples per scanline
constexpr int kC128MaxScanlines = 16;
constexpr int kC128MaxBeam = 32;
constexpr int kC128ResumeRecords = 8;        // model-based reads kept across level-1 chunks
constexpr int kC128ResumeRecordBytes = 528;  // opaque per-record storage (checked in code128.cpp)
constexpr int kC128TmplStateBytes = 2304;    // opaque model-based run state (checked in code128.cpp)
constexpr int kC128ResumeEdges = 512;        // edges of the line in progress (cross-frame alignment)

// Level-1 progress kept between calls (caller-owned, one per track; default state = fresh). The
// level-1 model-based stage is split into chunks (~0.1-0.5 ms native: a slice of the extent search,
// one kernel-fit step, or a few symbols); timeUp() is polled between chunks. When it fires,
// decodeCode128 returns OutOfBudget (Code128Info::suspended) and saves here the scanline, direction
// and run state in progress plus the model-based reads so far. The next level-1 call on the same
// candidate re-runs the cheap edge line (~0.2 ms), restores that state and continues: on the same
// frame the result is identical to one uninterrupted call. On a later frame (other pixels / candidate
// geometry) a run in progress is re-aligned to the code by matching the saved edges of its scanline
// to the new ones (an extent search continues at its cluster-run index) or restarts if they do not
// match; finished reads are kept as they are (only their quad geometry is approximate). Everything is
// dropped if the direction changed (> ~8 deg). Reset after every other outcome. No heap; ~9 KB.
struct Code128Resume {
  bool active = false;   // progress saved
  bool partial = false;  // a model-based run (line, dir) is in progress
  int32_t line = 0, dir = 0;  // next model-based scanline / direction
  int32_t nRec = 0;
  float angleRad = 0;    // candidate direction when saved
  float u0 = 0, step = 0;  // sampling origin (relative to the candidate centre) and step, px
  int32_t n = 0;
  int32_t nEdges = 0;  // forward edges (coarse scale) of the scanline in progress
  float edgeE[kC128ResumeEdges];
  int8_t edgeP[kC128ResumeEdges];
  alignas(8) unsigned char tmpl[kC128TmplStateBytes];
  alignas(8) unsigned char recs[kC128ResumeRecords][kC128ResumeRecordBytes];
  void reset() { active = partial = false, nRec = 0; }
  bool pending() const { return active; }
};

// Cross-frame symbol accumulator (caller-owned, one per live track; agent W). When a call reads nothing
// it adds its anchored partial reads per side (symbol index from the start anchor / from the stop
// anchor, so no length is needed) plus its length estimate N, oriented in image space. A read is
// accepted from the accumulated votes when every position has a decisive symbol seen in >= 2 frames,
// the start code and N are seen in >= 2 frames, and the checksum holds (it never selects).
constexpr int kC128AccPos = 24;  // positions kept per side
struct Code128Accum {
  bool active = false;
  uint32_t frame = 0;      // caller's frame id of the last update (one update per frame)
  int32_t nFrames = 0;     // frames that contributed
  float ax = 0, ay = 0;    // reading direction (image) the votes refer to
  uint16_t w[2][kC128AccPos][103];   // [side 0 = from start, 1 = from stop][index][symbol] weight x 16
  uint8_t f[2][kC128AccPos][103];    // frames with this symbol as the frame's best at that index
  uint8_t nHist[kC128AccPos + 1];    // frames per N estimate (data symbols incl. checksum)
  uint8_t startVotes[3];
  void reset() { active = false, nFrames = 0; }
};

struct Code128Options {
  int numScanlines = 10;          // 1..16, spread across the bar height
  int beamWidth = 8;              // 1..32
  int rowsPerLine = 5;            // rows averaged per scanline (1..7), 1 px apart along the bars
  int level = 0;                  // effort / cascade step: 0 = edge-based (1 scale), 1 = model-based blur
                                  // stage (+1 edge line), 2 = edge-based with 2 scales + model-based
  float blurSigmaPx = 0;          // blur estimate of the frame (Gaussian sigma, px); 0 = unknown
  float noiseSigma = 0;           // frame noise sigma (Y levels); 0 = estimate from the profile
  float marginFrac = 0.25f;       // sampled extension beyond the candidate on each side (fraction of length)
  float quietZoneModules = 5.0f;  // required quiet zone before start / after stop
  bool allowMerged = true;        // merged-narrow-element hypotheses in the beam
  int templateLines = 3;          // level >= 1: scanlines decoded by the model-based (blur) stage
  bool midLevelEdges = true;      // move edges to the local mid-level crossing (unbiased under blur)
  bool tryBothDirections = true;  // upside-down codes
  bool stitch = true;             // stop-anchored passes + per-position voting across scanlines
  bool invertPolarity = false;   // light bars on a dark background (profile negated after sampling)
  bool mixedPolarity = false;    // anchors of either polarity (bars lighter than the paper on part of the
                                 // code: specular glare on glossy ink); stitching mixes them (agent W)
  bool gs1Prefix = true;          // GS1-128: prefix text with "]C1" (FNC1 in later positions -> GS 0x1D)
  int staleLines = 0;             // >0: edge stage stops after this many lines without progress (no full
                                  // read, no anchored growth). 3 halves failing hard-frame cost but loses
                                  // ~1 image/bucket on blur-12 / contrast-15 (status/H.md): use on tier-low
  bool (*timeUp)(void*) = nullptr;  // deadline hook, polled between scanlines
  void* timeUpCtx = nullptr;
  Code128Accum* accum = nullptr;   // live, raw frame: cross-frame stitching (see Code128Accum)
  uint32_t accumFrame = 0;         // caller's frame id (accum gets one update per frame)
  Code128Resume* resume = nullptr;  // level >= 1: chunked model-based stage (see Code128Resume); null =
                                    // a timeUp() mid-stage loses the stage's progress
};

struct Code128Info {
  bool gs1 = false;
  bool readerInit = false;  // FNC3 seen
  bool strict = false;      // accepted from one scanline with every element within +-0.5 module
  bool stitched = false;    // accepted from per-position voting across scanlines
  int linesFull = 0;        // scanlines that produced a complete checksum-valid read of the result
  int linesTried = 0;
  // level-0 diagnostics (filled on every call; input to estimateLevel1Worth)
  int bestAnchored = 0;         // longest anchored partial read (symbols)
  int softFull = 0;             // complete reads that were not confirmed
  bool checksumFailed = false;
  int glareLines = 0;           // scanlines touching the glare mask
  float edgeDensity = 0;        // line-0 edges / expected element edges (< ~0.6: blur merged edges)
  float moduleMeasuredPx = 0;   // line-0 module (narrow element) estimate, full-res px; 0 = not measured
  int templateLines = 0;    // model-based scanlines run in this call (level >= 1)
  int resumedFrom = 0;      // level >= 1: 1 + 2 * model-based line + dir this call resumed at (0 = fresh)
  bool suspended = false;   // OutOfBudget with progress saved in Code128Options::resume
  int realigned = 0;        // resumed run: 1 shifted onto this frame's edges, -1 edges did not match (restarted)
  int acceptPath = -1;      // 0 strict line, 1 edge estimators / lines agree, 2 stitched votes, 3 model-based,
                            // 4 cross-frame accumulated votes (Code128Accum), 5 = 4 + one checksum-solved erasure
  int nBestStop = 0;        // longest stop-anchored partial: symbols from the stop side (diagnostics)
  uint8_t bestStop[16] = {};
  int nCodes = 0;           // start + data + checksum (stop excluded)
  uint8_t codes[kC128MaxSymbols + 2] = {};
};

// Scratch bytes needed by decodeCode128 for these options.
size_t decodeCode128ScratchBytes(const Code128Options& opt);

// Decodes one Code 128 candidate (full-res coordinates).
//  glareMask: optional, same geometry and stride as `frame`; nonzero = do not trust this pixel.
// status: Ok, NotFound, ChecksumFailed (complete symbol structure seen but no valid checksum),
//         OutOfBudget (timeUp() fired before a read), InvalidArgument / OutOfMemory (scratch too small).
// On Ok: symbology = Code128, quad = code quad (p0->p1 along the reading direction), text = payload.
DecodeResult decodeCode128(const ImageView& frame, const Candidate& c, const Code128Options& opt,
                           const uint8_t* glareMask, uint8_t* scratch, size_t scratchBytes,
                           Code128Info* info = nullptr);

// Cheap predictor for the scheduler: probability-like score (0..1) that running level 1 (3-8 ms)
// after a failed level 0 will read, from the level-0 Code128Info (pass &info to the level-0 call).
// Suggested: skip level 1 below 0.25 when the frame budget is tight (loses ~8% of level-1 reads,
// saves ~45% of level-1 time on failures).
float estimateLevel1Worth(const Code128Info& level0Info);

namespace detail {
extern int g_code128Debug;  // test-only: print per-pass diagnostics
extern int g_c128Notch;  // notch pruning (agent W), default 0 (soak false reads); tests flip it
extern int g_stitchStopCheck;  // test-only A/B: 0 disables the stitch stop-anchor checks (default 1)
extern int g_c128Erasure;  // accumulator: one undecided position solved by the checksum (default 1)
extern int g_c128Wide;  // bar-following full-height lines after the thin ones fail (default 1); 0 for A/B
extern int g_c128Rectify;  // glare polarity flip: extra pass on the profile folded about the paper level (agent C)
extern void (*g_c128AcceptHook)(const DecodeResult&, const Code128Info&);  // test/bench-only: every accepted read
// Derivative-of-Gaussian filter of a profile (exposed for the SIMD/scalar parity test).
// kernel: 2*radius+1 taps (antisymmetric), out[i] = sum_j kernel[j+radius] * in[clamp(i+j)].
void dogFilterScalar(const float* in, int n, const float* kernel, int radius, float* out);
void dogFilter(const float* in, int n, const float* kernel, int radius, float* out);  // SIMD when available
// Module estimate from sorted element edge positions: the 25th percentile of the element widths (Code 128:
// >= 1/3 of the elements are 1 module wide). Same units as `edges`; 0 if n < 24. tmp: n - 1 floats.
float moduleFromEdges(const float* edges, int n, float* tmp);
// Builds a DoG kernel normalized to unit response on a unit ramp. Returns the radius (<= 12).
int makeDogKernel(float sigma, float* kernel25);
// Code-set decoding of (start, data..., checksum). Returns false on invalid sequences.
bool code128CodesToText(const uint8_t* codes, int nCodes, bool gs1Prefix, char* text, int cap, int* len,
                        bool* gs1, bool* readerInit);
}  // namespace detail

}  // namespace se
