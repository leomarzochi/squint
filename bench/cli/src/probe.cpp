// se-probe: preprocessing experiments on bench images (agent L). Not part of the bench report.
//   se-probe <list.tsv> [mode]
//   list.tsv rows: path \t symbology \t text \t angle_deg \t motion_px \t x0 y0 x1 y1 (GT bbox)
// For each row: crops the GT bbox (+margin), applies a deblur variant (mode), pastes the crop back
// and runs se_decode_image on the result. Prints per-row PSF estimate vs truth and the read result.
//  mode: none | est | oracle | oracle-lin | est-lin  (lin = linear-light deconvolution)
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "api/api.h"
#include "decode1d/code128.h"
#include "mem/arena.h"
#include "preprocess/preprocess.h"
#include "stb_image.h"

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: se-probe list.tsv [mode]\n");
    return 2;
  }
  const std::string mode = argc > 2 ? argv[2] : "est";
  FILE* f = fopen(argv[1], "r");
  if (!f) return 1;
  se_config cfg;
  memset(&cfg, 0, sizeof cfg);
  cfg.symbologies = SE_SYM_QR | SE_SYM_CODE128;
  cfg.max_width = 2048;
  cfg.max_height = 2048;
  se_engine* e = se_create(&cfg);
  se::Arena arena;
  arena.init(64 << 20);
  char line[4096];
  int n = 0, ok = 0;
  while (fgets(line, sizeof line, f)) {
    char path[1024], sym[32], text[1024];
    float ang, mot, x0, y0, x1, y1, scan = 0, qlen = 0, qhgt = 0;
    if (sscanf(line, "%1023[^\t]\t%31[^\t]\t%1023[^\t]\t%f\t%f\t%f %f %f %f", path, sym, text, &ang, &mot, &x0, &y0, &x1,
               &y1) < 9)
      continue;
    {
      const char* t = line;
      for (int k = 0; k < 6 && t; ++k) t = strchr(t + 1, '\t');
      if (t) scan = float(atof(t + 1));
      if (t) t = strchr(t + 1, '\t');
      if (t) qlen = float(atof(t + 1));
      if (t) t = strchr(t + 1, '\t');
      if (t) qhgt = float(atof(t + 1));
    }
    int w, h, c;
    uint8_t* img = stbi_load(path, &w, &h, &c, 1);
    if (!img) continue;
    const float side = std::max(x1 - x0, y1 - y0);
    const float m = std::max(12.f, (std::string(sym) == "qr" ? 0.15f : 0.3f) * side);
    const int bx0 = std::max(0, int(x0 - m)), by0 = std::max(0, int(y0 - m));
    const int bx1 = std::min(w, int(x1 + m)), by1 = std::min(h, int(y1 + m));
    se::ImageView full{img, w, h, w};
    se::ImageView src = se::subView(full, bx0, by0, bx1 - bx0, by1 - by0);
    arena.reset();
    const float scanR = scan * 3.14159265f / 180.f;
    const bool is1d = mode.find("1d") != std::string::npos && std::string(sym) == "code128";
    se::MotionPsf psf = is1d ? se::estimateMotionPsf(src, arena, std::fmod(scanR + 6.2831853f, 3.14159265f))
                             : se::estimateMotionPsf(src, arena);
    float useA = psf.angleRad, useL = psf.lengthPx;
    if (mode.rfind("oracle", 0) == 0) {
      useA = ang * 3.14159265f / 180.f;
      useL = mot;
      if (is1d) {
        useL = mot * std::fabs(std::cos(useA - scanR));
        useA = scanR;
      }
    }
    if (mode.rfind("sweep", 0) == 0 && std::string(sym) == "code128") {
      // Rotated crop with the bars vertical (GT box extended like the pipeline: 0.3 / 0.15).
      const float L = std::sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0));  // unused bound
      (void)L;
      const float ca = std::cos(scanR), sa = std::sin(scanR);
      const float cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1);
      // Code length/height from the GT quad edges.
      const float len = qlen, hgt = qhgt;
      const float hw = 0.5f * len * 1.6f, hh = 0.5f * hgt * 1.3f;
      se::Quad q;
      auto P = [&](float u, float v) { return se::PointF{cx + u * ca - v * sa, cy + u * sa + v * ca}; };
      q.p[0] = P(-hw, -hh);
      q.p[1] = P(hw, -hh);
      q.p[2] = P(hw, hh);
      q.p[3] = P(-hw, hh);
      const int oW = std::max(32, std::min(2048, int(2 * hw))), oH = std::max(16, std::min(96, int(2 * hh)));
      se::ImageView rc = arena.allocImage(oW, oH);
      se::cropRotated(full, q, oW, oH, rc);
      const float snr = getenv("SNR") ? float(atof(getenv("SNR"))) : 100.f;
      float gain = 0;
      useL = se::estimateBlurLength1D(rc, snr, arena, 16.f, &gain);
      useA = scanR;
      psf.lengthPx = useL;
      psf.confidence = gain;
    }
    if (mode == "pipe1d" && std::string(sym) == "code128") {
      const float ca = std::cos(scanR), sa = std::sin(scanR);
      const float cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1);
      const float hw = 0.5f * qlen * 1.6f, hh = 0.5f * qhgt * 1.3f;
      se::Quad q;
      auto P = [&](float u, float v) { return se::PointF{cx + u * ca - v * sa, cy + u * sa + v * ca}; };
      q.p[0] = P(-hw, -hh);
      q.p[1] = P(hw, -hh);
      q.p[2] = P(hw, hh);
      q.p[3] = P(-hw, hh);
      const int oW = std::max(32, std::min(2048, int(2 * hw))), oH = std::max(16, std::min(96, int(2 * hh)));
      se::ImageView rc = arena.allocImage(oW, oH), rd = arena.allocImage(oW, oH);
      se::cropRotated(full, q, oW, oH, rc);
      se::MotionPsf p1 = se::estimateMotionPsf(rc, arena, 0.f);
      const float snr = getenv("SNR") ? float(atof(getenv("SNR"))) : 1000.f;
      if (p1.lengthPx >= 2.5f && p1.confidence > 0.2f) se::wienerDeblur1D(rc, rd, 0.f, p1.lengthPx, snr, arena);
      else se::gaussianDeblur(rc, rd, 1.6f, snr, arena);
      uint8_t* b2 = se_frame_buffer(e, oW, oH);
      const int st2 = se_frame_stride(e);
      for (int r = 0; r < oH; ++r) memcpy(b2 + size_t(r) * st2, rd.row(r), size_t(oW));
      int direct = 0;
      {
        se::Code128Options o;
        o.gs1Prefix = false;
        static std::vector<uint8_t> scr(se::decodeCode128ScratchBytes(o) * 4);
        se::Candidate c;
        c.kind = se::CandidateKind::Linear1D;
        const float u0 = 0.3f / 1.6f * oW, u1 = 1.3f / 1.6f * oW, v0 = 0.15f / 1.3f * oH, v1 = 1.15f / 1.3f * oH;
        c.quad.p[0] = {u0, v0};
        c.quad.p[1] = {u1, v0};
        c.quad.p[2] = {u1, v1};
        c.quad.p[3] = {u0, v1};
        c.moduleEstimatePx = (u1 - u0) / 200.f;
        for (int lv = 0; lv < 2 && !direct; ++lv) {
          o.level = lv;
          se::DecodeResult r = se::decodeCode128(rd, c, o, nullptr, scr.data(), scr.size());
          direct = r.status == se::Status::Ok;
        }
      }
      int k = 0, hit = 0;
      if (se_decode_image(e, oW, oH) > 0) {
        const se_result* res = se_results(e, &k);
        for (int i = 0; i < k; ++i) hit |= res[i].status == 0;
      }
      ++n;
      ok += hit;
      printf("%s\t%d\tdirect %d\tL %.1f c %.2f an %.2f %dx%d\n", path, hit, direct, p1.lengthPx, p1.confidence, p1.anisotropy, oW, oH);
      if (getenv("DUMP")) {
        std::string o = std::string(getenv("DUMP")) + "/" + std::to_string(n) + ".pgm";
        FILE* g = fopen(o.c_str(), "wb");
        fprintf(g, "P5 %d %d 255\n", oW * 1, oH * 2);
        for (int r = 0; r < oH; ++r) fwrite(rc.row(r), 1, oW, g);
        for (int r = 0; r < oH; ++r) fwrite(rd.row(r), 1, oW, g);
        fclose(g);
      }
      stbi_image_free(img);
      continue;
    }
    if (getenv("LSCALE")) useL *= float(atof(getenv("LSCALE")));
    if (mode == "vsmooth") {
      const int R = getenv("VR") ? atoi(getenv("VR")) : 2;
      se::ImageView dst = arena.allocImage(src.w, src.h);
      for (int y = 0; y < src.h; ++y)
        for (int x = 0; x < src.w; ++x) {
          int a = 0, c = 0;
          for (int k = -R; k <= R; ++k) {
            const int yy = y + k;
            if (yy < 0 || yy >= src.h) continue;
            a += src.row(yy)[x];
            ++c;
          }
          dst.row(y)[x] = uint8_t(a / c);
        }
      for (int y = 0; y < src.h; ++y) memcpy(src.row(y), dst.row(y), size_t(src.w));
    } else if (mode == "stretch" || mode == "clahe") {
      se::ImageView dst = arena.allocImage(src.w, src.h);
      if (mode == "stretch") se::percentileStretch(src, dst, 0.02f, 0.98f);
      else se::claheLite(src, dst, arena);
      for (int y = 0; y < src.h; ++y) memcpy(src.row(y), dst.row(y), size_t(src.w));
    } else if (mode != "none" && useL >= 1.5f) {
      se::ImageView dst = arena.allocImage(src.w, src.h);
      const float snr = getenv("SNR") ? float(atof(getenv("SNR"))) : 100.f;
      se::wienerDeblur1D(src, dst, useA, useL, snr, arena);
      for (int y = 0; y < src.h; ++y) memcpy(src.row(y), dst.row(y), size_t(src.w));
    }
    uint8_t* buf = se_frame_buffer(e, w, h);
    const int stride = se_frame_stride(e);
    for (int r = 0; r < h; ++r) memcpy(buf + size_t(r) * stride, img + size_t(r) * w, size_t(w));
    int cnt = se_decode_image(e, w, h) > 0 ? 0 : -1;
    bool hit = false;
    if (cnt == 0) {
      int k = 0;
      const se_result* res = se_results(e, &k);
      for (int i = 0; i < k; ++i)
        if (res[i].status == 0) hit = true;
    }
    ++n;
    ok += hit;
    printf("%s\t%d\ttrue %.0f/%.1f\test %.0f/%.1f c%.2f\tuse %.1f\n", path, hit ? 1 : 0, ang, mot,
           psf.angleRad * 180 / 3.14159265, psf.lengthPx, psf.confidence, useL);
    stbi_image_free(img);
  }
  printf("TOTAL %d/%d\n", ok, n);
  se_destroy(e);
  return 0;
}
