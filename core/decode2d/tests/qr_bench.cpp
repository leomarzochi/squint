// decode2d read-rate / false-read / fusion / timing bench (not a ctest).
//   qr_bench [--n N] [--neg N] [--perf-only] [--cond substr] [--manifest path]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "decode2d/qr_decode.h"
#include "mem/arena.h"
#include "preprocess/preprocess.h"
#include "decode2d/qr_finder.h"
#include "decode2d/qr_tables.h"
#include "decode2d/tests/qr_scene.h"
#include "decode2d/tests/qr_synth.h"
#include "decode2d/tests/zx_ref.h"

using namespace se;
using namespace se::qrtest;
namespace se::qr { extern int g_meshFallback; extern int g_eraseSteps; extern int g_debug; extern int g_reference; extern int g_stageMask; extern int g_rowMode; extern int g_fill2; }

namespace {

double nowMs() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::vector<uint8_t> gScratch;

struct OurResult {
  bool ok = false;
  std::string text;
  double locMs = 0, decMs = 0;
  int nCand = 0;
};

OurResult runOurs(const std::vector<uint8_t>& y8, int w, int h, const uint8_t* mask, int effort) {
  OurResult r;
  ImageView v{const_cast<uint8_t*>(y8.data()), w, h, w};
  Candidate c[8];
  double t0 = nowMs();
  const int n = localizeQR(v, 1.0f, c, 8, gScratch.data(), gScratch.size());
  double t1 = nowMs();
  r.locMs = t1 - t0;
  r.nCand = n;
  QrOptions opt;
  opt.effort = effort;
  if (std::getenv("QRSLACK")) opt.minSlack = std::atoi(std::getenv("QRSLACK"));
  for (int i = 0; i < n && i < 6; ++i) {
    DecodeResult d = decodeQR(v, c[i], opt, mask, gScratch.data(), gScratch.size());
    if (d.status == Status::Ok) {
      r.ok = true;
      r.text.assign(d.text, d.textLen);
      break;
    }
  }
  r.decMs = nowMs() - t1;
  return r;
}

struct Cond {
  const char* name;
  SceneParams p;
  bool hard;
};

std::vector<Cond> conditions() {
  std::vector<Cond> c;
  auto add = [&](const char* n, bool hard, auto f) {
    SceneParams p;
    f(p);
    c.push_back({n, p, hard});
  };
  add("clean (4 px)", false, [](SceneParams&) {});
  add("module 3 px", false, [](SceneParams& p) { p.modPx = 3; });
  add("module 2 px", true, [](SceneParams& p) { p.modPx = 2; });
  add("module 1.5 px", true, [](SceneParams& p) { p.modPx = 1.5f; p.maxVersion = 4; });
  add("perspective (tilt 0.3)", true, [](SceneParams& p) { p.tilt = 0.3f; });
  add("motion blur 2 px", false, [](SceneParams& p) { p.motion = 2; });
  add("motion blur 4 px", true, [](SceneParams& p) { p.motion = 4; });
  add("motion blur 6 px", true, [](SceneParams& p) { p.motion = 6; });
  add("motion blur 8 px", true, [](SceneParams& p) { p.motion = 8; });
  add("motion blur 8 px, 6 px modules", true, [](SceneParams& p) { p.motion = 8; p.modPx = 6; });
  add("defocus sigma 1", false, [](SceneParams& p) { p.defocus = 1; });
  add("defocus sigma 2", true, [](SceneParams& p) { p.defocus = 2; p.modPx = 5; });
  add("defocus sigma 3", true, [](SceneParams& p) { p.defocus = 3; p.modPx = 6; });
  add("contrast 40%", false, [](SceneParams& p) { p.contrast = 0.40f; });
  add("contrast 25%", true, [](SceneParams& p) { p.contrast = 0.25f; });
  add("contrast 15%", true, [](SceneParams& p) { p.contrast = 0.15f; p.noise = 2.5f; });
  add("contrast 10%", true, [](SceneParams& p) { p.contrast = 0.10f; p.noise = 2.5f; });
  add("dark + noise", true, [](SceneParams& p) { p.brightness = 0.18f; p.noise = 3; p.photonK = 0.6f; });
  add("glare over a finder", true, [](SceneParams& p) { p.glare = 1; });
  add("glare 15% of data", true, [](SceneParams& p) { p.glare = 2; p.glareFrac = 0.15f; });
  add("mild curvature", true, [](SceneParams& p) { p.curvature = 1.0f / 25; p.maxAngle = 0.3f; });
  add("strong curvature", true, [](SceneParams& p) { p.curvature = 1.0f / 14; p.maxAngle = 0.3f; p.modPx = 5; });
  add("curvature + tilt", true, [](SceneParams& p) { p.curvature = 1.0f / 18; p.tilt = 0.25f; p.maxAngle = 0.5f; p.modPx = 5; });
  add("blur 4 px + contrast 25%", true, [](SceneParams& p) { p.motion = 4; p.contrast = 0.25f; });
  return c;
}

// ---------------------------------------------------------------- negatives
void makeNegative(int type, std::mt19937& rng, std::vector<uint8_t>& y8, int w, int h, std::string* truth) {
  std::uniform_real_distribution<float> U(0, 1);
  Img img{w, h, std::vector<float>(static_cast<size_t>(w) * h)};
  truth->clear();
  fillBackground(img, rng, 30, 220, 60);
  switch (type) {
    case 0: break;
    case 1: {  // rotated checkerboard / grid
      const float per = 2 + U(rng) * 10, a = U(rng) * 3.14f, ca = std::cos(a), sa = std::sin(a);
      const int x0 = static_cast<int>(U(rng) * w / 2), y0 = static_cast<int>(U(rng) * h / 2);
      for (int y = y0; y < std::min(h, y0 + 200); ++y)
        for (int x = x0; x < std::min(w, x0 + 300); ++x) {
          const float u = (ca * x + sa * y) / per, v = (-sa * x + ca * y) / per;
          img.at(x, y) = ((static_cast<int>(std::floor(u)) + static_cast<int>(std::floor(v))) & 1) ? 40.f : 210.f;
        }
      break;
    }
    case 2: {  // random binary module field
      const int m = 2 + static_cast<int>(rng() % 5);
      const int x0 = static_cast<int>(U(rng) * w / 2), y0 = static_cast<int>(U(rng) * h / 3);
      for (int by = 0; by < 50; ++by)
        for (int bx = 0; bx < 60; ++bx) {
          const float val = (rng() & 1) ? 30.f : 220.f;
          for (int y = y0 + by * m; y < std::min(h, y0 + (by + 1) * m); ++y)
            for (int x = x0 + bx * m; x < std::min(w, x0 + (bx + 1) * m); ++x) img.at(x, y) = val;
        }
      break;
    }
    case 3:
    case 5: {  // fake QR (finders + timing, random everything else) / heavily corrupted real QR
      QrSymbol sym;
      std::string text;
      const int v = 1 + static_cast<int>(rng() % 6);
      const int len = 1 + static_cast<int>(rng() % 10);
      for (int i = 0; i < len; ++i) text.push_back(static_cast<char>('A' + rng() % 26));
      encodeQR(text, static_cast<int>(rng() % 4), v, -1, &sym);
      const int d = sym.dim;
      for (int r = 0; r < d; ++r)
        for (int c = 0; c < d; ++c) {
          const bool finder = (r < 8 && c < 8) || (r < 8 && c >= d - 8) || (r >= d - 8 && c < 8);
          if (finder) continue;
          if (type == 3) {
            if (r == 6 || c == 6) continue;  // keep timing
            sym.m[r * d + c] = rng() & 1;
          } else if (U(rng) < 0.35f) {
            sym.m[r * d + c] ^= 1;
          }
        }
      if (type == 5) *truth = text;
      RenderParams rp;
      rp.modToPix = placeSymbol(d, 3 + U(rng) * 3, w * 0.5f, h * 0.5f, U(rng) * 6.28f, 0, 0);
      renderQR(sym, rp, img);
      break;
    }
    case 4: {  // text-like strokes
      for (int k = 0; k < 600; ++k) {
        const int x0 = static_cast<int>(U(rng) * w), y0 = static_cast<int>(U(rng) * h);
        const int ww = 1 + static_cast<int>(rng() % 4), hh = 3 + static_cast<int>(rng() % 9);
        for (int y = y0; y < std::min(h, y0 + hh); ++y)
          for (int x = x0; x < std::min(w, x0 + ww); ++x) img.at(x, y) = 25;
      }
      break;
    }
  }
  if (U(rng) < 0.3f) gaussianBlur(img, 0.5f + U(rng) * 1.5f);
  addNoise(img, rng, 1 + U(rng) * 4);
  toY8(img, y8);
}

}  // namespace

int main(int argc, char** argv) {
  if (std::getenv("QRMESH")) qr::g_meshFallback = std::atoi(std::getenv("QRMESH"));  // A/B of the mesh fallback
  int N = 100, NNEG = 2000;
  bool perfOnly = false, noPerf = false;
  const char* only = nullptr;
  const char* list = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--n") && i + 1 < argc) N = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--neg") && i + 1 < argc) NNEG = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--perf-only")) perfOnly = true;
    else if (!std::strcmp(argv[i], "--no-perf")) noPerf = true;
    else if (!std::strcmp(argv[i], "--cond") && i + 1 < argc) only = argv[++i];
    else if (!std::strcmp(argv[i], "--list") && i + 1 < argc) list = argv[++i];
  }
  gScratch.resize(std::max(localizeQRScratchBytes(1280, 720), decodeQRScratchBytes(40)));
  if (std::getenv("QRSTAGEALL")) se::qr::g_stageMask = std::atoi(std::getenv("QRSTAGEALL"));
  if (std::getenv("QRROWMODE")) se::qr::g_rowMode = std::atoi(std::getenv("QRROWMODE"));
  if (std::getenv("QRFILL2")) se::qr::g_fill2 = std::atoi(std::getenv("QRFILL2"));
  if (std::getenv("QRERASE")) se::qr::g_eraseSteps = std::atoi(std::getenv("QRERASE"));

  if (std::getenv("QRLOOP")) {  // profiling helper: one scene, localize/decode in a loop
    SceneParams p;
    p.minVersion = p.maxVersion = 4;
    std::mt19937 rng(1);
    Scene s;
    makeScene(p, rng, &s);
    ImageView iv{s.y8.data(), s.w, s.h, s.w};
    Candidate c[8];
    const bool dec = std::getenv("QRLOOP")[0] == 'd';
    if (std::getenv("QRSTAGE")) se::qr::g_stageMask = std::atoi(std::getenv("QRSTAGE"));
    int n = 0, reps = 2000;
    double best = 1e9;
    for (int b = 0; b < reps / 50; ++b) {  // min over batches of 50 (load-robust)
      double t0 = nowMs();
      for (int i = 0; i < 50; ++i) {
        n = localizeQR(iv, 1.0f, c, 8, gScratch.data(), gScratch.size());
        if (dec && n) decodeQR(iv, c[0], QrOptions{}, nullptr, gScratch.data(), gScratch.size());
      }
      best = std::min(best, (nowMs() - t0) / 50);
    }
    std::printf("%d cands, %.3f ms/iter (min batch)\n", n, best);
    return 0;
  }
  if (std::getenv("QRABMASK")) {  // A/B: g_stageMask=QRABMASK (A) vs 0 (B), interleaved, min of 5 per scene
    const int ma = std::atoi(std::getenv("QRABMASK"));
    double ta = 0, tb = 0;
    int scenes = 0, diff = 0;
    for (int v = 1; v <= 10; ++v) {
      SceneParams p;
      p.minVersion = p.maxVersion = v;
      p.modPx = v <= 6 ? 4.0f : 3.0f;
      p.maxAngle = 0.4f;
      std::mt19937 rng(500 + v);
      for (int i = 0; i < 30; ++i) {
        Scene s;
        makeScene(p, rng, &s);
        ImageView iv{s.y8.data(), s.w, s.h, s.w};
        Candidate a[8], b[8];
        int na = 0, nb = 0;
        double ba = 1e9, bb = 1e9;
        for (int k = 0; k < 5; ++k) {
          se::qr::g_stageMask = ma;
          double t0 = nowMs();
          na = localizeQR(iv, 1.0f, a, 8, gScratch.data(), gScratch.size());
          double t1 = nowMs();
          se::qr::g_stageMask = 0;
          nb = localizeQR(iv, 1.0f, b, 8, gScratch.data(), gScratch.size());
          double t2 = nowMs();
          ba = std::min(ba, t1 - t0);
          bb = std::min(bb, t2 - t1);
        }
        ta += ba;
        tb += bb;
        ++scenes;
        if (na != nb || std::memcmp(a, b, sizeof(Candidate) * na) != 0) ++diff;
      }
    }
    std::printf("localizeQR 640x360 min-of-5: mask %d %.3f ms, mask 0 %.3f ms (%d scenes, %d differ)\n", ma, ta / scenes,
                tb / scenes, scenes, diff);
    return 0;
  }
  if (std::getenv("QRABROW")) {  // A/B: g_rowMode=QRABROW (A) vs 0 (B), interleaved, min of 5 per scene
    const int ma = std::atoi(std::getenv("QRABROW"));
    double ta = 0, tb = 0;
    int scenes = 0, diff = 0;
    for (int v = 1; v <= 10; ++v) {
      SceneParams p;
      p.minVersion = p.maxVersion = v;
      p.modPx = v <= 6 ? 4.0f : 3.0f;
      p.maxAngle = 0.4f;
      std::mt19937 rng(500 + v);
      for (int i = 0; i < 30; ++i) {
        Scene s;
        makeScene(p, rng, &s);
        ImageView iv{s.y8.data(), s.w, s.h, s.w};
        Candidate a[8], b[8];
        int na = 0, nb = 0;
        double ba = 1e9, bb = 1e9;
        for (int k = 0; k < 5; ++k) {
          se::qr::g_rowMode = ma;
          double t0 = nowMs();
          na = localizeQR(iv, 1.0f, a, 8, gScratch.data(), gScratch.size());
          double t1 = nowMs();
          se::qr::g_rowMode = 0;
          nb = localizeQR(iv, 1.0f, b, 8, gScratch.data(), gScratch.size());
          double t2 = nowMs();
          ba = std::min(ba, t1 - t0);
          bb = std::min(bb, t2 - t1);
        }
        ta += ba;
        tb += bb;
        ++scenes;
        if (na != nb || std::memcmp(a, b, sizeof(Candidate) * na) != 0) ++diff;
      }
    }
    std::printf("localizeQR 640x360 min-of-5: rowMode %d %.3f ms, rowMode 0 %.3f ms (%d scenes, %d differ)\n", ma,
                ta / scenes, tb / scenes, scenes, diff);
    return 0;
  }
  if (std::getenv("QRPROF")) {  // stage split on the QRAB scene set: masks interleaved (load-robust)
    const int masks[5] = {0, 4, 2 | 4, 1 | 2 | 4, 1 | 4};
    double t[5] = {};
    int scenes = 0;
    for (int v = 1; v <= 10; ++v) {
      SceneParams p;
      p.minVersion = p.maxVersion = v;
      p.modPx = v <= 6 ? 4.0f : 3.0f;
      p.maxAngle = 0.4f;
      std::mt19937 rng(500 + v);
      for (int i = 0; i < 30; ++i) {
        Scene s;
        makeScene(p, rng, &s);
        ImageView iv{s.y8.data(), s.w, s.h, s.w};
        Candidate a[8];
        for (int k = 0; k < 5; ++k)
          for (int m = 0; m < 5; ++m) {
            se::qr::g_stageMask = masks[m];
            const double t0 = nowMs();
            localizeQR(iv, 1.0f, a, 8, gScratch.data(), gScratch.size());
            t[m] += nowMs() - t0;
          }
        ++scenes;
      }
    }
    se::qr::g_stageMask = 0;
    const double d = scenes * 5.0;
    std::printf("localizeQR 640x360 (%d scenes): total %.3f | grouping %.3f | level1 %.3f | L0 scan %.3f | L0 binarize %.3f | L1 scan(approx) %.3f\n",
                scenes, t[0] / d, (t[0] - t[1]) / d, (t[1] - t[2]) / d, (t[2] - t[3]) / d, t[3] / d, (t[1] - t[4]) / d - (t[2] - t[3]) / d);
    return 0;
  }
  if (std::getenv("QRAB")) {  // A/B: wave-1 reference finder vs current, interleaved (load-robust)
    double tRef = 0, tNew = 0;
    int scenes = 0, mismatch = 0;
    for (int v = 1; v <= 10; ++v) {
      SceneParams p;
      p.minVersion = p.maxVersion = v;
      p.modPx = v <= 6 ? 4.0f : 3.0f;
      p.maxAngle = 0.4f;
      std::mt19937 rng(500 + v);
      for (int i = 0; i < 30; ++i) {
        Scene s;
        makeScene(p, rng, &s);
        ImageView iv{s.y8.data(), s.w, s.h, s.w};
        Candidate a[8], b[8];
        int na = 0, nb = 0;
        for (int k = 0; k < 5; ++k) {
          se::qr::g_reference = 1;
          double t0 = nowMs();
          na = localizeQR(iv, 1.0f, a, 8, gScratch.data(), gScratch.size());
          double t1 = nowMs();
          se::qr::g_reference = 0;
          nb = localizeQR(iv, 1.0f, b, 8, gScratch.data(), gScratch.size());
          double t2 = nowMs();
          tRef += t1 - t0;
          tNew += t2 - t1;
        }
        ++scenes;
        if (na != nb || std::memcmp(a, b, sizeof(Candidate) * na) != 0) ++mismatch;
      }
    }
    std::printf("localizeQR 640x360: reference %.3f ms, current %.3f ms (%d scenes, %d with different output)\n",
                tRef / (scenes * 5), tNew / (scenes * 5), scenes, mismatch);
    return 0;
  }
  if (std::getenv("QRFIXTURES")) {  // writes golden test images: <dir>/<name>.pgm + expected.tsv
    const std::string dir = std::getenv("QRFIXTURES");
    FILE* tsv = std::fopen((dir + "/expected.tsv").c_str(), "w");
    int k = 0;
    for (const Cond& c : conditions()) {
      std::mt19937 rng(777 + k);
      for (int tries = 0; tries < 20; ++tries) {
        Scene s;
        makeScene(c.p, rng, &s);
        const uint8_t* mask = c.p.glare ? s.glare.data() : nullptr;
        OurResult r = runOurs(s.y8, s.w, s.h, mask, 1);
        if (!r.ok || r.text != s.text) continue;  // golden set = images we must keep decoding
        char name[64];
        std::snprintf(name, sizeof name, "qr_%02d.pgm", k);
        writePgm((dir + "/" + name).c_str(), s.y8, s.w, s.h);
        std::fprintf(tsv, "%s\t%d\t", name, c.p.glare ? 1 : 0);
        for (unsigned char ch : s.text) std::fprintf(tsv, "%02x", ch);
        std::fprintf(tsv, "\t%s\n", c.name);
        break;
      }
      ++k;
    }
    std::fclose(tsv);
    return 0;
  }
  if (list) {
    // lines: bucket \t path.pgm \t hex(text) (empty text = negative)
    FILE* f = std::fopen(list, "r");
    if (!f) { std::printf("cannot open %s\n", list); return 1; }
    struct B { std::string name; int n = 0, zx = 0, o = 0, wz = 0, wo = 0; double ms = 0; };
    std::vector<B> bs;
    char line[8192];
    while (std::fgets(line, sizeof line, f)) {
      char* t1 = std::strchr(line, '\t');
      if (!t1) continue;
      *t1 = 0;
      char* t2 = std::strchr(t1 + 1, '\t');
      if (!t2) continue;
      *t2 = 0;
      std::string hex = t2 + 1;
      while (!hex.empty() && (hex.back() == '\n' || hex.back() == '\r')) hex.pop_back();
      std::string truth;
      for (size_t i = 0; i + 1 < hex.size(); i += 2) truth.push_back(static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
      std::vector<uint8_t> y8;
      int w, h;
      if (!readPgm(t1 + 1, y8, &w, &h)) continue;
      if (bs.empty() || bs.back().name != line) { bs.push_back({}); bs.back().name = line; }
      B& bk = bs.back();
      ++bk.n;
      std::string zt;
      if (zxingReadQR(y8.data(), w, h, &zt)) { if (!truth.empty() && zt == truth) ++bk.zx; else ++bk.wz; }
      std::vector<uint8_t> mask;
      if (std::getenv("QRMASK_PRE")) {  // production mask: preprocess/glare (keeps structured paper)
        static Arena ar;
        if (!ar.capacity()) ar.init(size_t(16) << 20);
        mask.assign(y8.size(), 0);
        se::glareMask(ImageView{y8.data(), w, h, w}, ImageView{mask.data(), w, h, w}, ar);
      } else {
        glareMask(y8, w, h, mask);
      }
      gScratch.resize(std::max(gScratch.size(), localizeQRScratchBytes(w, h)));
      if (std::getenv("QRDBG")) {
        se::qr::g_debug = 1;
        // expected raw codewords for v1..4, all EC levels, mask from the format (printed for each)
        for (int vv = 1; vv <= 2; ++vv)
          for (int ec = 0; ec < 4; ++ec) {
            QrSymbol sym;
            if (!encodeQR(truth, ec, vv, 0, &sym)) continue;
            std::vector<uint8_t> func(sym.dim * sym.dim), bit(sym.dim * sym.dim);
            std::vector<uint16_t> cw(sym.dim * sym.dim);
            qr::buildFunctionMap(vv, func.data());
            qr::buildPlacement(vv, func.data(), cw.data(), bit.data());
            std::vector<uint8_t> raw(qr::totalCodewords(vv), 0);
            for (int r = 0; r < sym.dim; ++r)
              for (int c = 0; c < sym.dim; ++c) {
                const int i = r * sym.dim + c;
                if (cw[i] == qr::kNoCodeword) continue;
                if (sym.dark(r, c) != qr::maskBit(0, r, c)) raw[cw[i]] |= 1u << bit[i];
              }
            std::printf("  expect v%d ec%d:", vv, ec);
            for (auto x : raw) std::printf(" %02x", x);
            std::printf("\n");
          }
      }
      OurResult r = runOurs(y8, w, h, mask.data(), 0);
      if (!r.ok) r = runOurs(y8, w, h, mask.data(), 1);
      se::qr::g_debug = 0;
      bk.ms += r.locMs + r.decMs;
      if (r.ok) { if (!truth.empty() && r.text == truth) ++bk.o; else ++bk.wo; }
    }
    std::fclose(f);
    std::printf("| bucket | N | zxing | ours (L0, then L1) | wrong zx/ours | ours ms/img |\n|---|---|---|---|---|---|\n");
    int tn = 0, tz = 0, to = 0;
    for (auto& bk : bs) {
      std::printf("| %s | %d | %.1f%% | %.1f%% | %d / %d | %.2f |\n", bk.name.c_str(), bk.n, 100.0 * bk.zx / bk.n,
                  100.0 * bk.o / bk.n, bk.wz, bk.wo, bk.ms / bk.n);
      if (bk.name != "negatives" && bk.name != "clean" && bk.name != "angle-0" && bk.name != "small-module-3px") {
        tn += bk.n; tz += bk.zx; to += bk.o;
      }
    }
    if (tn) std::printf("| **hard (excl. clean, angle-0, 3px, negatives)** | %d | %.1f%% | %.1f%% | | |\n", tn, 100.0 * tz / tn, 100.0 * to / tn);
    return 0;
  }

  if (!perfOnly) {
    std::printf("| condition | N | zxing ReadBarcodes | ours L0 | ours L1 | wrong (zx/ours) |\n|---|---|---|---|---|---|\n");
    int hardN = 0, hardZx = 0, hardOurs = 0;
    for (const Cond& c : conditions()) {
      if (only && !std::strstr(c.name, only)) continue;
      std::mt19937 rng(1234 + static_cast<uint32_t>(std::strlen(c.name)) * 7919);
      int zx = 0, o0 = 0, o1 = 0, wz = 0, wo = 0;
      for (int i = 0; i < N; ++i) {
        Scene s;
        makeScene(c.p, rng, &s);
        std::string t;
        if (zxingReadQR(s.y8.data(), s.w, s.h, &t)) { if (t == s.text) ++zx; else ++wz; }
        const uint8_t* mask = c.p.glare ? s.glare.data() : nullptr;
        OurResult r0 = runOurs(s.y8, s.w, s.h, mask, 0);
        if (r0.ok) { if (r0.text == s.text) ++o0; else ++wo; }
        OurResult r1 = r0.ok ? r0 : runOurs(s.y8, s.w, s.h, mask, 1);
        if (!r1.ok && std::getenv("QRROI")) {  // ML-guided fallback: GT quad (jittered) as ROI, 2x upsample
          static Arena ua;
          if (!ua.capacity()) ua.init(size_t(8) << 20);
          Candidate roi;
          const int d = s.sym.dim;
          const double cs[4][2] = {{0, 0}, {double(d), 0}, {double(d), double(d)}, {0, double(d)}};
          for (int k = 0; k < 4; ++k) {
            double x, y;
            s.modToPix.map(cs[k][0], cs[k][1], &x, &y);
            roi.quad.p[k] = {float(x) + 3, float(y) - 2};
          }
          ImageView iv{s.y8.data(), s.w, s.h, s.w};
          Candidate cc[8];
          const int nr = localizeQRInRois(iv, 1.0f, &roi, 1, cc, 8, gScratch.data(), gScratch.size(), 0.15f, &ua);
          QrOptions o;
          o.effort = 1;
          for (int k = 0; k < nr && !r1.ok; ++k) {
            DecodeResult dr = decodeQR(iv, cc[k], o, mask, gScratch.data(), gScratch.size());
            if (dr.status == Status::Ok) { r1.ok = true; r1.text.assign(dr.text, dr.textLen); }
          }
        }
        if (r1.ok) { if (r1.text == s.text) ++o1; else if (!r0.ok) ++wo; }
        static int dumped = 0;
        if (std::getenv("QRDBG") && !r1.ok && (t == s.text || std::getenv("QRDBG")[0] == '2') && dumped < 4) {
          ++dumped;
          std::printf("MISS %s #%d v%d ec%d dim%d cand=%d\n", c.name, i, s.sym.version, s.sym.ecLevel, s.sym.dim, r1.nCand);
          double x, y;
          s.modToPix.map(3.5, 3.5, &x, &y);
          std::printf("  truth TL finder %.1f,%.1f", x, y);
          s.modToPix.map(s.sym.dim - 3.5, 3.5, &x, &y);
          std::printf(" TR %.1f,%.1f", x, y);
          s.modToPix.map(3.5, s.sym.dim - 3.5, &x, &y);
          std::printf(" BL %.1f,%.1f\n", x, y);
          se::qr::g_debug = 1;
          ImageView iv{s.y8.data(), s.w, s.h, s.w};
          Candidate cc[8];
          const int n = localizeQR(iv, 1.0f, cc, 8, gScratch.data(), gScratch.size());
          se::qr::g_debug = 0;
          for (int k = 0; k < n && k < 3; ++k) {
            std::printf(" cand %d score %.2f mod %.2f p0 %.0f,%.0f p1 %.0f,%.0f p3 %.0f,%.0f\n", k, cc[k].score, cc[k].moduleEstimatePx,
                        cc[k].quad.p[0].x, cc[k].quad.p[0].y, cc[k].quad.p[1].x, cc[k].quad.p[1].y, cc[k].quad.p[3].x, cc[k].quad.p[3].y);
            se::qr::g_debug = 1;
            QrOptions o; o.effort = 1;
            decodeQR(iv, cc[k], o, mask, gScratch.data(), gScratch.size());
            se::qr::g_debug = 0;
          }
          char fn[128];
          std::snprintf(fn, sizeof fn, "/tmp/claude-501/miss_%d.pgm", dumped);
          writePgm(fn, s.y8, s.w, s.h);
        }
      }
      std::printf("| %s | %d | %.1f%% | %.1f%% | %.1f%% | %d / %d |\n", c.name, N, 100.0 * zx / N, 100.0 * o0 / N,
                  100.0 * o1 / N, wz, wo);
      std::fflush(stdout);
      if (c.hard) { hardN += N; hardZx += zx; hardOurs += o1; }
    }
    if (hardN)
      std::printf("| **hard buckets (all)** | %d | %.1f%% | | %.1f%% | |\n\n", hardN, 100.0 * hardZx / hardN,
                  100.0 * hardOurs / hardN);

    // negatives
    if (NNEG > 0) {
      std::mt19937 rng(99);
      int wrongZx = 0, wrongOurs = 0, corruptedOkZx = 0, corruptedOkOurs = 0, corruptedN = 0;
      std::vector<uint8_t> y8;
      for (int i = 0; i < NNEG; ++i) {
        const int type = i % 6;
        std::string truth;
        makeNegative(type, rng, y8, 640, 360, &truth);
        std::string t;
        const bool zxOk = zxingReadQR(y8.data(), 640, 360, &t) > 0;
        OurResult r = runOurs(y8, 640, 360, nullptr, 1);
        if (!r.ok && std::getenv("QRROI")) {  // ROI + 2x upsample path on a central box (ML false positive)
          static Arena ua;
          if (!ua.capacity()) ua.init(size_t(8) << 20);
          Candidate roi;
          const float bx = 120 + (i % 7) * 20.f, by = 60 + (i % 5) * 20.f;
          roi.quad.p[0] = {bx, by}; roi.quad.p[1] = {bx + 220, by}; roi.quad.p[2] = {bx + 220, by + 220}; roi.quad.p[3] = {bx, by + 220};
          ImageView iv{y8.data(), 640, 360, 640};
          Candidate cc[8];
          const int nr = localizeQRInRois(iv, 1.0f, &roi, 1, cc, 8, gScratch.data(), gScratch.size(), 0.15f, &ua);
          QrOptions o;
          o.effort = 1;
          for (int k = 0; k < nr && !r.ok; ++k) {
            DecodeResult dr = decodeQR(iv, cc[k], o, nullptr, gScratch.data(), gScratch.size());
            if (dr.status == Status::Ok) { r.ok = true; r.text.assign(dr.text, dr.textLen); }
          }
        }
        if (type == 5) ++corruptedN;
        if (zxOk) { if (type == 5 && t == truth) ++corruptedOkZx; else ++wrongZx; }
        if (r.ok) { if (type == 5 && r.text == truth) ++corruptedOkOurs; else ++wrongOurs; }
      }
      std::printf("Negatives: %d images (clutter, grids, random module fields, fake QRs with random data/format,\n"
                  "text strokes, real QRs with 35%% modules flipped). Wrong-content results: zxing %d, ours %d.\n"
                  "(corrupted real QRs correctly read anyway: zxing %d/%d, ours %d/%d)\n\n",
                  NNEG, wrongZx, wrongOurs, corruptedOkZx, corruptedN, corruptedOkOurs, corruptedN);
    }
  }

  // timings
  if (!noPerf) {
    std::printf("| version | localizeQR 640x360 (ms, mean) | decodeQR L0 true candidate (ms, mean) | decoded |\n|---|---|---|---|\n");
    double locAll = 0;
    int locN = 0;
    for (int v = 1; v <= 10; ++v) {
      SceneParams p;
      p.minVersion = p.maxVersion = v;
      p.modPx = v <= 6 ? 4.0f : 3.0f;
      p.maxAngle = 0.4f;
      std::mt19937 rng(500 + v);
      double loc = 0, dec = 0;
      int ok = 0, reps = 30;
      for (int i = 0; i < reps; ++i) {
        Scene s;
        makeScene(p, rng, &s);
        ImageView iv{s.y8.data(), s.w, s.h, s.w};
        Candidate c[8];
        int n = 0;
        double t0 = nowMs();
        for (int k = 0; k < 5; ++k) n = localizeQR(iv, 1.0f, c, 8, gScratch.data(), gScratch.size());
        loc += (nowMs() - t0) / 5;
        QrOptions opt;
        for (int j = 0; j < n; ++j) {
          double t1 = nowMs();
          DecodeResult d;
          for (int k = 0; k < 5; ++k) d = decodeQR(iv, c[j], opt, nullptr, gScratch.data(), gScratch.size());
          const double dt = (nowMs() - t1) / 5;
          if (d.status == Status::Ok) { dec += dt; ++ok; break; }
        }
      }
      locAll += loc;
      locN += reps;
      std::printf("| v%d | %.3f | %.3f | %d/%d |\n", v, loc / reps, ok ? dec / ok : 0.0, ok, reps);
    }
    std::printf("localizeQR mean over all: %.3f ms\n", locAll / locN);
  }
  return 0;
}
