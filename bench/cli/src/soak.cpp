// False-read soak: streams generated negative clips through an engine and counts every result as wrong content.
// Clip c uses seed hash(opt.seed, c) and kind (c mod #kinds), so any reported frame can be regenerated exactly with
// `se-bench --soak-repro <clip>:<frame> --soak-seed S` (writes a PGM).
#include "soak.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#include <stdlib.h>  // getloadavg

#include "json.h"
#include "negatives.h"

namespace bench {
namespace fs = std::filesystem;

namespace {

struct KindStats {
  long long clips = 0, frames = 0, results = 0, falseFrames = 0, falseClips = 0;
};

struct FalseRead {
  long long clip;
  int frame, kind;
  std::string symbology, text, variant;
};

static std::string fmt(double v, int prec = 4) {
  if (!std::isfinite(v)) return "null";
  char b[64];
  snprintf(b, sizeof b, "%.*f", prec, v);
  return b;
}

static double pct(std::vector<float>& v, double p) {
  if (v.empty()) return 0;
  size_t k = size_t(p * (v.size() - 1));
  std::nth_element(v.begin(), v.begin() + long(k), v.end());
  return v[k];
}

static void writePgm(const std::string& path, const uint8_t* y, int w, int h) {
  std::ofstream f(path, std::ios::binary);
  f << "P5\n" << w << " " << h << "\n255\n";
  f.write(reinterpret_cast<const char*>(y), std::streamsize(size_t(w) * h));
}

}  // namespace

uint64_t soakClipSeed(uint64_t base, long long clip) {
  uint64_t z = base + uint64_t(clip) * 0x9E3779B97F4A7C15ull;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

int runSoak(const EngineInfo& engine, const SoakOptions& opt) {
  std::vector<int> kinds = opt.kinds;
  if (kinds.empty())
    for (int k = 0; k < NegativeGenerator::kNumKinds; ++k) kinds.push_back(k);
  const long long nClips = opt.firstClip + (opt.frames + opt.clipLen - 1) / opt.clipLen;
  if (!opt.dumpDir.empty()) fs::create_directories(opt.dumpDir);

  std::atomic<long long> nextClip{opt.firstClip}, framesDone{0};
  std::mutex mu;
  std::map<int, KindStats> stats;
  std::vector<FalseRead> falses;
  std::vector<float> engMs, genMs;
  int dumps = 0;
  auto t0 = std::chrono::steady_clock::now();
  double la0[3] = {-1, -1, -1};
  getloadavg(la0, 3);
  std::vector<double> loadSamples;

  auto worker = [&]() {
    auto eng = engine.make();
    if (!eng) return;
    if (opt.deterministic) eng->setDeterministic();
    NegativeGenerator gen(opt.w, opt.h);
    gen.positiveControl = opt.positiveControl;
    std::vector<uint8_t> frame(size_t(opt.w) * opt.h);
    DecodeOutput out;
    std::vector<float> myEng, myGen;
    std::map<int, KindStats> my;
    double ts = 0;
    while (true) {
      long long c = nextClip.fetch_add(1);
      if (c >= nClips) break;
      int kind = kinds[size_t(c % (long long)kinds.size())];
      auto g0 = std::chrono::steady_clock::now();
      gen.beginClip(soakClipSeed(opt.seed, c), kind);
      double clipGen = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g0).count();
      KindStats& ks = my[kind];
      ks.clips++;
      bool clipFalse = false;
      int len = int(std::min<long long>(opt.clipLen, opt.frames - (c - opt.firstClip) * opt.clipLen));
      ts += 1000;  // scene cut: 1 s gap between clips
      for (int t = 0; t < len; ++t) {
        auto a = std::chrono::steady_clock::now();
        gen.renderFrame(t, frame.data());
        auto b = std::chrono::steady_clock::now();
        out.detections.clear();
        out.stages.clear();
        ts += 33.333;
        eng->decodeFrame(frame.data(), opt.w, opt.h, ts, opt.budgetMs, out);
        auto e = std::chrono::steady_clock::now();
        myGen.push_back(float(std::chrono::duration<double, std::milli>(b - a).count() + (t == 0 ? clipGen : 0)));
        myEng.push_back(float(std::chrono::duration<double, std::milli>(e - b).count()));
        ks.frames++;
        if (!out.detections.empty()) {
          ks.results += (long long)out.detections.size();
          ks.falseFrames++;
          clipFalse = true;
          std::lock_guard<std::mutex> g(mu);
          for (auto& d : out.detections)
            if (falses.size() < 1000) falses.push_back({c, t, kind, d.symbology, escapeNonGraphical(d.text), gen.variant()});
          if (!opt.dumpDir.empty() && dumps < opt.maxDumps) {
            char name[128];
            snprintf(name, sizeof name, "/false_%s_c%lld_f%d.pgm", NegativeGenerator::kindName(kind), c, t);
            writePgm(opt.dumpDir + name, frame.data(), opt.w, opt.h);
            ++dumps;
          }
        }
      }
      ks.falseClips += clipFalse;
      long long fd = (framesDone += len);
      if (!opt.quiet && (fd / 10000 != (fd - len) / 10000)) {
        double la[3];
        getloadavg(la, 3);
        std::lock_guard<std::mutex> g(mu);
        loadSamples.push_back(la[0]);
        double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        long long nf = (long long)falses.size();
        fprintf(stderr, "  %lld/%lld frames, %.0f s, %.0f fps, false results so far %lld, load %.1f\n", fd, opt.frames, el,
                fd / el, nf, la[0]);
      }
    }
    std::lock_guard<std::mutex> g(mu);
    for (auto& kv : my) {
      auto& s = stats[kv.first];
      s.clips += kv.second.clips; s.frames += kv.second.frames; s.results += kv.second.results;
      s.falseFrames += kv.second.falseFrames; s.falseClips += kv.second.falseClips;
    }
    engMs.insert(engMs.end(), myEng.begin(), myEng.end());
    genMs.insert(genMs.end(), myGen.begin(), myGen.end());
  };
  std::vector<std::thread> pool;
  for (int t = 0; t < opt.threads; ++t) pool.emplace_back(worker);
  for (auto& t : pool) t.join();
  double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  double la1[3] = {-1, -1, -1};
  getloadavg(la1, 3);
  double laMean = la0[0];
  if (!loadSamples.empty()) {
    laMean = 0;
    for (double v : loadSamples) laMean += v;
    laMean /= loadSamples.size();
  }

  KindStats tot;
  for (auto& kv : stats) {
    tot.clips += kv.second.clips; tot.frames += kv.second.frames; tot.results += kv.second.results;
    tot.falseFrames += kv.second.falseFrames; tot.falseClips += kv.second.falseClips;
  }
  double engMed = pct(engMs, 0.5), engP95 = pct(engMs, 0.95), genMed = pct(genMs, 0.5);
  printf("false-read soak: engine=%s frames=%lld clips=%lld (%d frames each) size=%dx%d seed=%llu budget=%.0fms threads=%d\n",
         engine.name.c_str(), tot.frames, tot.clips, opt.clipLen, opt.w, opt.h, opt.seed, opt.budgetMs, opt.threads);
  printf("%-14s %8s %9s %9s %12s %11s\n", "kind", "clips", "frames", "results", "false frames", "false clips");
  for (auto& kv : stats)
    printf("%-14s %8lld %9lld %9lld %12lld %11lld\n", NegativeGenerator::kindName(kv.first), kv.second.clips, kv.second.frames,
           kv.second.results, kv.second.falseFrames, kv.second.falseClips);
  printf("%-14s %8lld %9lld %9lld %12lld %11lld\n", "TOTAL", tot.clips, tot.frames, tot.results, tot.falseFrames, tot.falseClips);
  printf("wrong-content results per frame: %.3g (upper 95%% bound if 0: %.3g)\n", double(tot.results) / std::max(1LL, tot.frames),
         3.0 / std::max(1LL, tot.frames));
  printf("engine ms/frame median %.2f p95 %.2f; generator ms/frame median %.2f; wall %.0f s; loadavg_1m start %.1f mean %.1f end %.1f\n",
         engMed, engP95, genMed, wall, la0[0], laMean, la1[0]);
  for (size_t i = 0; i < falses.size() && i < 20; ++i)
    printf("  FALSE clip %lld frame %d kind %s [%s] %s: %s\n", falses[i].clip, falses[i].frame,
           NegativeGenerator::kindName(falses[i].kind), falses[i].variant.c_str(), falses[i].symbology.c_str(),
           falses[i].text.c_str());

  if (!opt.outPath.empty()) {
    std::ostringstream s;
    char date[64];
    time_t now = time(nullptr);
    strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", localtime(&now));
    s << "{\n \"schema\": 1,\n \"tool\": \"se-bench\",\n \"mode\": \"soak\",\n \"engine\": " << jsonEscape(engine.name)
      << ",\n \"date\": \"" << date << "\",\n \"frames\": " << tot.frames << ",\n \"clips\": " << tot.clips
      << ",\n \"clip_len\": " << opt.clipLen << ",\n \"width\": " << opt.w << ",\n \"height\": " << opt.h
      << ",\n \"seed\": " << opt.seed << ",\n \"budget_ms\": " << fmt(opt.budgetMs, 1) << ",\n \"threads\": " << opt.threads
      << ",\n \"wall_s\": " << fmt(wall, 1) << ",\n \"loadavg_1m\": {\"start\": " << fmt(la0[0], 2) << ", \"mean\": "
      << fmt(laMean, 2) << ", \"end\": " << fmt(la1[0], 2) << "},\n \"engine_ms_median\": " << fmt(engMed, 3)
      << ",\n \"engine_ms_p95\": " << fmt(engP95, 3) << ",\n \"generator_ms_median\": " << fmt(genMed, 3)
      << ",\n \"results\": " << tot.results << ",\n \"false_frames\": " << tot.falseFrames
      << ",\n \"false_clips\": " << tot.falseClips << ",\n \"false_per_frame\": "
      << fmt(double(tot.results) / std::max(1LL, tot.frames), 9) << ",\n \"by_kind\": {";
    bool first = true;
    for (auto& kv : stats) {
      s << (first ? "" : ",") << "\n  " << jsonEscape(NegativeGenerator::kindName(kv.first)) << ": {\"clips\": "
        << kv.second.clips << ", \"frames\": " << kv.second.frames << ", \"results\": " << kv.second.results
        << ", \"false_frames\": " << kv.second.falseFrames << ", \"false_clips\": " << kv.second.falseClips << "}";
      first = false;
    }
    s << "\n },\n \"false_reads\": [";
    for (size_t i = 0; i < falses.size(); ++i)
      s << (i ? "," : "") << "\n  {\"clip\": " << falses[i].clip << ", \"frame\": " << falses[i].frame << ", \"kind\": "
        << jsonEscape(NegativeGenerator::kindName(falses[i].kind)) << ", \"variant\": " << jsonEscape(falses[i].variant)
        << ", \"symbology\": " << jsonEscape(falses[i].symbology) << ", \"text\": " << jsonEscape(falses[i].text) << "}";
    s << "\n ]\n}\n";
    std::ofstream f(opt.outPath);
    f << s.str();
    if (!f) { fprintf(stderr, "cannot write %s\n", opt.outPath.c_str()); return 1; }
    fprintf(stderr, "wrote %s\n", opt.outPath.c_str());
  }
  return 0;
}

// Writes the frames of one clip (or one frame) as PGM for inspection.
int soakRepro(const SoakOptions& opt, long long clip, int frame, const std::string& outDir) {
  std::vector<int> kinds = opt.kinds;
  if (kinds.empty())
    for (int k = 0; k < NegativeGenerator::kNumKinds; ++k) kinds.push_back(k);
  int kind = kinds[size_t(clip % (long long)kinds.size())];
  NegativeGenerator gen(opt.w, opt.h);
  gen.beginClip(soakClipSeed(opt.seed, clip), kind);
  std::vector<uint8_t> y(size_t(opt.w) * opt.h);
  fs::create_directories(outDir);
  for (int t = 0; t < opt.clipLen; ++t) {
    if (frame >= 0 && t != frame) continue;
    gen.renderFrame(t, y.data());
    char name[160];
    snprintf(name, sizeof name, "/clip%lld_%s_f%02d.pgm", clip, NegativeGenerator::kindName(kind), t);
    writePgm(outDir + name, y.data(), opt.w, opt.h);
  }
  printf("clip %lld kind %s variant [%s] -> %s\n", clip, NegativeGenerator::kindName(kind), gen.variant().c_str(), outDir.c_str());
  return 0;
}

}  // namespace bench
