// se-bench --ml-only: runs se::ml::runLocalizer (core/ml, agent F) on every image of a suite and reports, per bucket,
// localizer recall, false positives per frame and latency (resize to 160x120 + CNN + post-processing).
//
// Matching rule = ml/localizer/evaluate.py (status/F.md), evaluated on a ~320 px wide sample grid:
//   - a candidate is a true region if >= 30% of its area lies on a GT code, else it is a false positive;
//   - a GT code is recalled if one candidate covers >= 50% of its visible (in-frame) area;
//   - GT codes with < 30% of their area visible (or < 12 grid cells) are don't-care.
// The localizer runs with minScore = 0 so one pass yields the whole score sweep; the headline numbers use the
// shipped operating point (defaultLocalizerParams().minScore, 0.314 for weights v1).
#include "ml_only.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#include <stdlib.h>  // getloadavg

#include "json.h"
#include "ml/localizer.h"
#include "stb_image.h"

namespace bench {
namespace {

struct CandRec {
  float score;
  bool onCode;
};

struct MlOutcome {
  bool loadFailed = false;
  double msTotal = 0, msResize = 0;
  std::vector<CandRec> cands;
  std::vector<float> gtBest;  // per care-GT: best covering candidate score, -1 = none
};

// Point-in-convex-polygon (either winding).
static bool inQuad(const float* q, float x, float y) {
  int pos = 0, neg = 0;
  for (int i = 0; i < 4; ++i) {
    float ax = q[2 * i], ay = q[2 * i + 1], bx = q[2 * ((i + 1) & 3)], by = q[2 * ((i + 1) & 3) + 1];
    float c = (bx - ax) * (y - ay) - (by - ay) * (x - ax);
    pos += c > 0;
    neg += c < 0;
  }
  return pos == 0 || neg == 0;
}

static double shoelace(const float* q) {
  double a = 0;
  for (int i = 0; i < 4; ++i) {
    int j = (i + 1) & 3;
    a += double(q[2 * i]) * q[2 * j + 1] - double(q[2 * j]) * q[2 * i + 1];
  }
  return std::fabs(a) * 0.5;
}

static double pct(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  double idx = p * (v.size() - 1);
  size_t lo = size_t(std::floor(idx)), hi = size_t(std::ceil(idx));
  return v[lo] + (v[hi] - v[lo]) * (idx - lo);
}

static std::string fmt(double v, int prec = 4) {
  if (!std::isfinite(v)) return "null";
  char b[64];
  snprintf(b, sizeof b, "%.*f", prec, v);
  return b;
}

struct MlAgg {
  int frames = 0, care = 0, loadFailed = 0;
  std::vector<double> ms, msResize;
  std::vector<CandRec> cands;
  std::vector<float> gtBest;
  void add(const MlOutcome& o) {
    if (o.loadFailed) { ++loadFailed; return; }
    ++frames;
    ms.push_back(o.msTotal);
    msResize.push_back(o.msResize);
    cands.insert(cands.end(), o.cands.begin(), o.cands.end());
    gtBest.insert(gtBest.end(), o.gtBest.begin(), o.gtBest.end());
    care += int(o.gtBest.size());
  }
  void at(float thr, int& recalled, int& fp, int& nc) const {
    recalled = fp = nc = 0;
    for (float g : gtBest) recalled += g >= thr;
    for (auto& c : cands)
      if (c.score >= thr) { ++nc; fp += !c.onCode; }
  }
  std::string json(float thr, bool sweep) const {
    int rec, fp, nc;
    at(thr, rec, fp, nc);
    std::ostringstream s;
    s << "{\"frames\": " << frames << ", \"gt\": " << care << ", \"recalled\": " << rec
      << ", \"recall\": " << (care ? fmt(double(rec) / care) : "null") << ", \"fp\": " << fp
      << ", \"fp_per_frame\": " << fmt(frames ? double(fp) / frames : 0) << ", \"cands_per_frame\": "
      << fmt(frames ? double(nc) / frames : 0) << ", \"ms_median\": " << fmt(pct(ms, 0.5), 3)
      << ", \"ms_p95\": " << fmt(pct(ms, 0.95), 3) << ", \"resize_ms_median\": " << fmt(pct(msResize, 0.5), 3)
      << ", \"load_failed\": " << loadFailed;
    if (sweep) {
      s << ", \"sweep\": [";
      bool first = true;
      for (float t : {0.0f, 0.2f, 0.25f, 0.3f, 0.314f, 0.35f, 0.4f, 0.45f, 0.5f, 0.6f, 0.7f, 0.8f, 0.9f}) {
        at(t, rec, fp, nc);
        s << (first ? "" : ", ") << "{\"min_score\": " << fmt(t, 3) << ", \"recall\": "
          << (care ? fmt(double(rec) / care) : "null") << ", \"fp_per_frame\": " << fmt(frames ? double(fp) / frames : 0)
          << "}";
        first = false;
      }
      s << "]";
    }
    s << "}";
    return s.str();
  }
};

}  // namespace

int runMlOnly(const std::vector<MlItem>& items, const std::vector<std::string>& bucketOrder, const MlRunOptions& opt) {
  const float thr = se::ml::defaultLocalizerParams().minScore;
  std::vector<MlOutcome> outcomes(items.size());
  std::atomic<size_t> nextIdx{0}, done{0};
  std::mutex logMu;
  auto t0 = std::chrono::steady_clock::now();

  auto worker = [&]() {
    const size_t scratchBytes = se::ml::localizerScratchBytes();
    std::vector<uint8_t> scratch(scratchBytes);
    std::vector<uint8_t> small(size_t(se::ml::kInW) * se::ml::kInH);
    se::ImageView sv{small.data(), se::ml::kInW, se::ml::kInH, se::ml::kInW};
    se::ml::LocalizerParams params = se::ml::defaultLocalizerParams();
    params.minScore = 0;  // keep everything; thresholds are applied in the sweep
    constexpr int kMaxCands = 32;
    se::Candidate cands[kMaxCands];
    std::vector<uint8_t> gtMask, cMask;
    while (true) {
      size_t i = nextIdx.fetch_add(1);
      if (i >= items.size()) break;
      const MlItem& it = items[i];
      MlOutcome& o = outcomes[i];
      int w, h, c;
      unsigned char* px = stbi_load(it.path.c_str(), &w, &h, &c, 1);
      if (!px) {
        o.loadFailed = true;
        std::lock_guard<std::mutex> g(logMu);
        fprintf(stderr, "load failed: %s\n", it.path.c_str());
        continue;
      }
      se::ImageView src{px, w, h, w};
      float sx = float(w) / se::ml::kInW, sy = float(h) / se::ml::kInH;
      int n = 0;
      double best = 1e300, bestResize = 1e300;
      for (int r = 0; r < opt.repeat; ++r) {
        auto a = std::chrono::steady_clock::now();
        se::ml::resizeTo160x120(src, sv);
        auto b = std::chrono::steady_clock::now();
        n = se::ml::runLocalizer(sv, sx, sy, cands, kMaxCands, scratch.data(), scratchBytes, params);
        auto e = std::chrono::steady_clock::now();
        best = std::min(best, std::chrono::duration<double, std::milli>(e - a).count());
        bestResize = std::min(bestResize, std::chrono::duration<double, std::milli>(b - a).count());
      }
      stbi_image_free(px);
      o.msTotal = best;
      o.msResize = bestResize;
      if (n < 0) n = 0;

      // Sample grid ~320 px wide (F evaluates on a 320x240 mask for 640x480 frames).
      const float step = std::max(1.0f, float(w) / 320.0f);
      const int gw = int(w / step), gh = int(h / step);
      bool care = false;
      int vis = 0;
      if (it.positive && it.hasQuad) {
        gtMask.assign(size_t(gw) * gh, 0);
        for (int y = 0; y < gh; ++y)
          for (int x = 0; x < gw; ++x)
            if (inQuad(it.quad, (x + 0.5f) * step, (y + 0.5f) * step)) { gtMask[size_t(y) * gw + x] = 1; ++vis; }
        double fa = shoelace(it.quad) / (double(step) * step);
        care = vis >= 0.3 * fa && vis >= 12;
      }
      float gbest = -1;
      for (int k = 0; k < n; ++k) {
        const float* q = &cands[k].quad.p[0].x;
        int ca = 0, inter = 0;
        // bounding box of the candidate on the grid
        float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
        for (int v = 0; v < 4; ++v) {
          minx = std::min(minx, q[2 * v]); maxx = std::max(maxx, q[2 * v]);
          miny = std::min(miny, q[2 * v + 1]); maxy = std::max(maxy, q[2 * v + 1]);
        }
        int x0 = std::max(0, int(minx / step) - 1), x1 = std::min(gw - 1, int(maxx / step) + 1);
        int y0 = std::max(0, int(miny / step) - 1), y1 = std::min(gh - 1, int(maxy / step) + 1);
        for (int y = y0; y <= y1; ++y)
          for (int x = x0; x <= x1; ++x)
            if (inQuad(q, (x + 0.5f) * step, (y + 0.5f) * step)) {
              ++ca;
              if (!gtMask.empty() && gtMask[size_t(y) * gw + x]) ++inter;
            }
        ca = std::max(ca, 1);
        bool onCode = !gtMask.empty() && inter >= 0.3 * ca;
        o.cands.push_back({cands[k].score, onCode});
        if (care && inter >= 0.5 * vis) gbest = std::max(gbest, cands[k].score);
      }
      if (care) o.gtBest.push_back(gbest);
      gtMask.clear();
      size_t kd = ++done;
      if (!opt.quiet && (kd % 500 == 0 || kd == items.size())) {
        std::lock_guard<std::mutex> g(logMu);
        fprintf(stderr, "\r  %zu/%zu", kd, items.size());
        if (kd == items.size()) fprintf(stderr, "\n");
      }
    }
  };
  std::vector<std::thread> pool;
  for (int t = 0; t < opt.threads; ++t) pool.emplace_back(worker);
  for (auto& t : pool) t.join();
  double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

  std::map<std::string, MlAgg> agg;
  MlAgg total, positives;
  for (size_t i = 0; i < items.size(); ++i) {
    agg[items[i].bucket].add(outcomes[i]);
    total.add(outcomes[i]);
    if (items[i].bucket != "negatives") positives.add(outcomes[i]);
  }

  printf("ML localizer (core/ml, weights v1), operating point min_score=%.3f\n", thr);
  printf("%-22s %6s %6s %8s %8s %8s %8s %8s\n", "bucket", "frames", "gt", "recall%", "FP/frm", "cand/frm", "med ms", "p95 ms");
  auto row = [&](const std::string& name, const MlAgg& a) {
    int rec, fp, nc;
    a.at(thr, rec, fp, nc);
    printf("%-22s %6d %6d %8s %8.3f %8.3f %8.2f %8.2f\n", name.c_str(), a.frames, a.care,
           a.care ? fmt(100.0 * rec / a.care, 1).c_str() : "-", a.frames ? double(fp) / a.frames : 0,
           a.frames ? double(nc) / a.frames : 0, pct(a.ms, 0.5), pct(a.ms, 0.95));
  };
  for (auto& b : bucketOrder) row(b, agg[b]);
  row("POSITIVE BUCKETS", positives);
  row("TOTAL", total);
  double la[3] = {-1, -1, -1};
  getloadavg(la, 3);
  printf("suite=%s images=%zu threads=%d repeat=%d wall=%.1fs loadavg_1m=%.2f\n", opt.suite.c_str(), items.size(),
         opt.threads, opt.repeat, wall, la[0]);

  if (!opt.outPath.empty()) {
    std::ostringstream s;
    char date[64];
    time_t now = time(nullptr);
    strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", localtime(&now));
    s << "{\n \"schema\": 1,\n \"tool\": \"se-bench\",\n \"mode\": \"ml-only\",\n \"engine\": \"ml-localizer-v1\",\n"
      << " \"suite\": " << jsonEscape(opt.suite) << ",\n \"suite_dir\": " << jsonEscape(opt.suiteDir) << ",\n \"date\": \""
      << date << "\",\n \"threads\": " << opt.threads << ",\n \"repeat\": " << opt.repeat << ",\n \"loadavg_1m\": "
      << fmt(la[0], 2) << ",\n \"wall_s\": " << fmt(wall, 2) << ",\n \"min_score\": " << fmt(thr, 3)
      << ",\n \"match_rule\": \"cand TP if >=30% on code; GT recalled if one cand covers >=50% of visible area; GT <30% visible = don't care\""
      << ",\n \"bucket_order\": [";
    for (size_t i = 0; i < bucketOrder.size(); ++i) s << (i ? ", " : "") << jsonEscape(bucketOrder[i]);
    s << "],\n \"buckets\": {";
    for (size_t i = 0; i < bucketOrder.size(); ++i)
      s << (i ? "," : "") << "\n  " << jsonEscape(bucketOrder[i]) << ": " << agg[bucketOrder[i]].json(thr, false);
    s << "\n },\n \"positive_buckets\": " << positives.json(thr, true) << ",\n \"overall\": " << total.json(thr, true)
      << "\n}\n";
    std::ofstream f(opt.outPath);
    f << s.str();
    if (!f) { fprintf(stderr, "cannot write %s\n", opt.outPath.c_str()); return 1; }
    fprintf(stderr, "wrote %s\n", opt.outPath.c_str());
  }
  return 0;
}

}  // namespace bench
