// Test-only QR encoder (byte mode, Model 2, v1-40) + synthetic renderer and degradations.
#pragma once
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "common/types.h"
#include "decode2d/qr_geom.h"

namespace se::qrtest {

struct QrSymbol {
  int version = 0, ecLevel = 0, mask = 0, dim = 0;
  std::vector<uint8_t> m;  // 1 = dark, row-major
  bool dark(int r, int c) const { return m[static_cast<size_t>(r) * dim + c] != 0; }
};

// GF(256)/0x11D Reed-Solomon parity (QR generator, fcr = 0).
void rsEncode(const uint8_t* data, int k, int ec, uint8_t* parity);
uint8_t gfMul(uint8_t a, uint8_t b);

// Encodes `text` in byte mode. version 0 = smallest fitting. mask -1 = (version + len) % 8.
bool encodeQR(const std::string& text, int ecLevel, int version, int mask, QrSymbol* out);

struct Img {
  int w = 0, h = 0;
  std::vector<float> px;
  float& at(int x, int y) { return px[static_cast<size_t>(y) * w + x]; }
  float at(int x, int y) const { return px[static_cast<size_t>(y) * w + x]; }
};

struct RenderParams {
  qr::Homography modToPix;  // module coords (0..dim) -> pixel
  float curvature = 0;      // 1/R in 1/modules, cylinder with axis along the code's v axis
  float dark = 30, light = 220;
  int quiet = 4;
  int supersample = 4;
};

void fillBackground(Img& img, std::mt19937& rng, float lo, float hi, int clutter);
void renderQR(const QrSymbol& sym, const RenderParams& rp, Img& img);
// Places a symbol of module size `modPx` at centre (cx,cy), rotated by `angle`, with optional
// perspective tilt (tx, ty are relative foreshortening factors, 0 = none).
qr::Homography placeSymbol(int dim, float modPx, float cx, float cy, float angle, float tx = 0, float ty = 0);

void gaussianBlur(Img& img, float sigma);
void motionBlur(Img& img, float lenPx, float angle);
void addNoise(Img& img, std::mt19937& rng, float sigma, float photonK = 0);
void addGlare(Img& img, float cx, float cy, float radius, float amp);
void toY8(const Img& img, std::vector<uint8_t>& out);
// Glare mask (Y >= 245 dilated by 2), same layout as the image.
void glareMask(const std::vector<uint8_t>& y8, int w, int h, std::vector<uint8_t>& mask);

bool writePgm(const char* path, const std::vector<uint8_t>& y8, int w, int h);
bool readPgm(const char* path, std::vector<uint8_t>& y8, int* w, int* h);

}  // namespace se::qrtest
