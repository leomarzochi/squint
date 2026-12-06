// Reference reader: vanilla zxing-cpp ReadBarcodes restricted to QR (test/bench only).
#pragma once
#include <cstdint>
#include <string>

namespace se::qrtest {
// Returns the number of QR results; first result's text (bytes) in *text.
int zxingReadQR(const uint8_t* y8, int w, int h, std::string* text);
// Patch E-1 entry point: QRCode::DecodeWithErasures on a module matrix (1 = dark).
bool zxingDecodeWithErasures(const uint8_t* modules, int dim, const uint8_t* erasureFlags, int numFlags,
                             std::string* text, int* ecUsed);
}
