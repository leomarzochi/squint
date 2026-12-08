// clip_replay: native/WASM real-time replay of .seclip clips through se_process_frame (agent K tool).
// Models the browser worker: a frame that arrives while the engine is busy is dropped (latest wins).
//   clip_replay [--budget ms] [--tier n] [--loop k] [--expect text]... [--reads] clip.seclip ...
//   --expect: ground truth (repeatable; overrides the header's `expected`). --reads: print every read.
// Prints per clip: frames processed / dropped, ms median / p95 / max, frame index of the first read
// (f2fr, 1-based like bench/web), wrong reads, and the median per-stage ms.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "api/api.h"
#include "api/engine.h"
#include "sched/scheduler.h"
#include "sched/tools/seclip_header.h"

using se::seclip::SeclipHeader;
using se::seclip::parseSeclipHeader;

namespace {

struct Clip {
  int w = 0, h = 0, n = 0;
  std::vector<double> ts;
  std::vector<std::string> expected;  // empty: any read counts
  std::vector<uint8_t> px;
};

bool loadClip(const char* path, Clip* c) {
  FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  char magic[8];
  uint32_t hl = 0;
  if (std::fread(magic, 1, 8, f) != 8 || std::memcmp(magic, "SECLIP01", 8) != 0 || std::fread(&hl, 4, 1, f) != 1) {
    std::fclose(f);
    return false;
  }
  std::string hdr(hl, ' ');
  if (std::fread(hdr.data(), 1, hl, f) != hl) {
    std::fclose(f);
    return false;
  }
  SeclipHeader H;
  if (!parseSeclipHeader(hdr, &H)) {
    std::fclose(f);
    return false;
  }
  c->w = H.width;
  c->h = H.height;
  c->ts = H.timestampsMs;
  c->expected = H.expected;
  std::fseek(f, 0, SEEK_END);
  const long sz = std::ftell(f);
  const size_t fb = static_cast<size_t>(c->w) * c->h;
  c->n = fb ? static_cast<int>((sz - 12 - hl) / static_cast<long>(fb)) : 0;
  c->px.resize(fb * c->n);
  std::fseek(f, 12 + hl, SEEK_SET);
  const size_t got = std::fread(c->px.data(), 1, c->px.size(), f);
  std::fclose(f);
  if (got != c->px.size()) return false;
  while (static_cast<int>(c->ts.size()) < c->n) c->ts.push_back(c->ts.empty() ? 0 : c->ts.back() + 33.333);
  return c->w > 0 && c->n > 0;
}

double pct(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, static_cast<size_t>(p * (v.size() - 1) + 0.5))];
}

}  // namespace

int main(int argc, char** argv) {
  double budget = 0;
  int tier = 0, loops = 1;
  bool verbose = std::getenv("CLIP_VERBOSE") != nullptr;
  std::vector<const char*> files;
  std::vector<std::string> expectArg;
  bool printReads = false;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--budget") && i + 1 < argc) budget = std::atof(argv[++i]);
    else if (!std::strcmp(argv[i], "--tier") && i + 1 < argc) tier = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--loop") && i + 1 < argc) loops = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--expect") && i + 1 < argc) expectArg.push_back(argv[++i]);
    else if (!std::strcmp(argv[i], "--reads")) printReads = true;
    else files.push_back(argv[i]);
  }
  std::printf("%-30s %5s %5s %7s %7s %7s %5s %5s | stats track loc decode\n", "clip", "proc", "drop", "med", "p95", "max",
              "f2fr", "wrong");
  for (const char* path : files) {
    Clip c;
    if (!loadClip(path, &c)) {
      std::fprintf(stderr, "cannot read %s\n", path);
      return 1;
    }
    if (!expectArg.empty()) c.expected = expectArg;
    std::vector<double> ms, stg[4];
    int proc = 0, drop = 0, wrong = 0, f2fr = -1, hitFrames = 0;
    for (int L = 0; L < loops; ++L) {
      se_config cfg{};
      cfg.max_width = c.w;
      cfg.max_height = c.h;
      cfg.tier = tier;
      se_engine* e = se_create(&cfg);
      // policy experiments: CAP=ms STREAK=n FULL=n SHARP=f (0 / unset = BudgetPolicy defaults)
      {
        se::BudgetPolicy bp = e->sched.policy();
        if (const char* v = std::getenv("CAP")) bp.capMs = std::atof(v);
        if (const char* v = std::getenv("STREAK")) bp.failStreak = std::atoi(v);
        if (const char* v = std::getenv("FULL")) bp.fullEvery = std::atoi(v);
        if (const char* v = std::getenv("SHARP")) bp.blurSharp = static_cast<float>(std::atof(v));
        e->sched.setPolicy(bp);
      }
      double busyUntil = -1;
      for (int i = 0; i < c.n; ++i) {
        if (c.ts[i] < busyUntil) {  // engine busy: the frame is dropped
          if (L == 0) ++drop;
          continue;
        }
        uint8_t* buf = se_frame_buffer(e, c.w, c.h);
        const int stride = se_frame_stride(e);
        for (int y = 0; y < c.h; ++y)
          std::memcpy(buf + static_cast<size_t>(y) * stride, c.px.data() + (static_cast<size_t>(i) * c.h + y) * c.w, c.w);
        const double t0 = se::schedNowMs();
        const int n = se_process_frame(e, c.w, c.h, c.ts[i], budget);
        const double dt = se::schedNowMs() - t0;
        busyUntil = c.ts[i] + dt;
        ms.push_back(dt);
        const struct se_telemetry* T = se_telemetry(e);
        stg[0].push_back(T->stage_ms[SE_STAGE_STATS]);
        stg[1].push_back(T->stage_ms[SE_STAGE_TRACK]);
        stg[2].push_back(T->stage_ms[SE_STAGE_LOCALIZE]);
        stg[3].push_back(T->stage_ms[SE_STAGE_DECODE]);
        if (L == 0) ++proc;
        if (verbose && L == 0)
          std::printf("  f%02d %6.2f ms sharp %.2f steps %d flags %x loc %.2f dec %.2f n %d\n", i + 1, dt, T->sharpness,
                      T->cascade_steps, T->pipeline_flags, T->stage_ms[SE_STAGE_LOCALIZE], T->stage_ms[SE_STAGE_DECODE], n);
        int cnt = 0;
        const se_result* r = se_results(e, &cnt);
        bool hit = false;
        for (int k = 0; k < cnt; ++k) {
          const std::string txt(r[k].text, r[k].text_len);
          bool ok = c.expected.empty();
          for (const std::string& ex : c.expected) ok = ok || ex == txt;
          if (!ok && L == 0) {
            ++wrong;
            std::printf("  WRONG f%02d sym %d level %d source %d conf %.2f: %.*s\n", i + 1, r[k].symbology, r[k].level,
                        r[k].source, r[k].confidence, r[k].text_len, r[k].text);
          }
          if (ok && printReads && L == 0)
            std::printf("  READ f%02d sym %d level %d source %d conf %.2f: %s\n", i + 1, r[k].symbology, r[k].level, r[k].source,
                        r[k].confidence, txt.c_str());
          if (ok && f2fr < 0 && L == 0) f2fr = i + 1;
          hit = hit || ok;
        }
        if (hit && L == 0) ++hitFrames;
      }
      se_destroy(e);
    }
    const char* base = std::strrchr(path, '/');
    std::printf("%-30s %5d %5d %7.2f %7.2f %7.2f %5d %5d | %.2f %.2f %.2f %.2f | hits %d\n", base ? base + 1 : path, proc, drop,
                pct(ms, 0.5), pct(ms, 0.95), pct(ms, 1.0), f2fr, wrong, pct(stg[0], .5), pct(stg[1], .5), pct(stg[2], .5),
                pct(stg[3], .5), hitFrames);
  }
  return 0;
}
