// Minimal .seclip header parser (bench/web/CLIP_FORMAT.md) for the native tools (clip_replay) and tests.
// Header-only, std::string based (tool code, not the per-frame path).
#pragma once
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace se::seclip {

// Top-level value of `key` in the JSON header (depth 1 only: device.cameraSettings also has width /
// height, portrait on phones). Returns the offset just past the ':' or npos.
inline size_t topLevel(const std::string& h, const char* key) {
  const size_t kl = std::strlen(key);
  int depth = 0;
  for (size_t i = 0; i < h.size(); ++i) {
    const char ch = h[i];
    if (ch == '"') {
      const size_t s = i + 1;
      size_t e = s;
      while (e < h.size() && h[e] != '"') e += h[e] == '\\' ? 2 : 1;
      if (depth == 1 && e - s == kl && h.compare(s, kl, key) == 0) {
        size_t c = e + 1;
        while (c < h.size() && (h[c] == ' ' || h[c] == '\n' || h[c] == '\t' || h[c] == '\r')) ++c;
        if (c < h.size() && h[c] == ':') return c + 1;
      }
      i = e;
    } else if (ch == '{' || ch == '[') {
      ++depth;
    } else if (ch == '}' || ch == ']') {
      --depth;
    }
  }
  return std::string::npos;
}

// JSON string starting at h[p] == '"' (minimal unescape: \" \\ \/ \n \t). *end = index past the closing quote.
inline std::string jsonString(const std::string& h, size_t p, size_t* end) {
  std::string out;
  size_t i = p + 1;
  for (; i < h.size() && h[i] != '"'; ++i) {
    if (h[i] == '\\' && i + 1 < h.size()) {
      const char n = h[++i];
      out.push_back(n == 'n' ? '\n' : (n == 't' ? '\t' : n));
    } else {
      out.push_back(h[i]);
    }
  }
  if (end) *end = i + 1;
  return out;
}

struct SeclipHeader {
  int width = 0, height = 0;
  std::vector<double> timestampsMs;
  std::vector<std::string> expected;  // texts of `expected` entries (empty: no ground truth)
};

// Top-level fields only: phone recordings also carry device.cameraSettings.width / height, which are
// the camera's (portrait) dimensions, not the frame's. Returns false without a positive width/height.
inline bool parseSeclipHeader(const std::string& hdr, SeclipHeader* out) {
  *out = SeclipHeader{};
  auto num = [&](const char* key) {
    const size_t p = topLevel(hdr, key);
    return p == std::string::npos ? 0 : std::atoi(hdr.c_str() + p);
  };
  out->width = num("width");
  out->height = num("height");
  const size_t tp = topLevel(hdr, "timestampsMs");
  if (tp != std::string::npos) {
    const char* s = hdr.c_str() + tp;
    while (*s == ' ' || *s == '[') ++s;
    while (*s && *s != ']') {
      char* e = nullptr;
      const double v = std::strtod(s, &e);
      if (e == s) break;
      out->timestampsMs.push_back(v);
      s = e;
      while (*s == ',' || *s == ' ') ++s;
    }
  }
  // expected: [{symbology, text}, ...]
  const size_t ep = topLevel(hdr, "expected");
  if (ep != std::string::npos) {
    int depth = 0;
    for (size_t i = ep; i < hdr.size(); ++i) {
      const char ch = hdr[i];
      if (ch == '[' || ch == '{') {
        ++depth;
      } else if (ch == ']' || ch == '}') {
        if (--depth <= 0) break;
      } else if (ch == '"') {
        size_t e = i + 1;
        const std::string k = jsonString(hdr, i, &e);
        i = e - 1;
        if (k == "text") {
          size_t q = e;
          while (q < hdr.size() && hdr[q] != '"') ++q;
          if (q < hdr.size()) {
            out->expected.push_back(jsonString(hdr, q, &e));
            i = e - 1;
          }
        }
      }
    }
  }
  return out->width > 0 && out->height > 0;
}

}  // namespace se::seclip
