// Thin bridge to the (patched) zxing-cpp QR internals. This is the only TU of se_decode2d that
// includes zxing headers; it is compiled with -fexceptions because those headers use `throw`.
// zxing allocates internally here (std::vector in librscpp, ByteArray/Content in the bit-stream
// decoder): noted for the later arena work.
#pragma once
#include <cstdint>

namespace se::qr {

// Reed-Solomon decode of one QR block (GF(256)/0x11D) in place, with known erasure positions
// (indices into cw). Returns the parity used (2*errors + erasures), or -1 on failure.
int rsDecodeBlock(uint8_t* cw, int n, int numEcc, const int* erasures, int numErasures);

// Decodes the bit stream of corrected data codewords. On success writes UTF-8 text (up to cap
// bytes) and returns true. `aimModifier` receives the AIM symbology modifier char ('1', '3', '5').
bool decodeBitStream(const uint8_t* data, int n, int version, int ecLevel, bool mirrored, char* text, int cap,
                     int* textLen, char* aimModifier);

}  // namespace se::qr
