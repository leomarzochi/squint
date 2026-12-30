// se-bench: native still-image benchmark (docs/07). See bench/README.md.
//
//   se-bench --suite quick|full|zxing|<dir> --engine zxing-vanilla|ours [--out report.json]
//            [--per-stage] [--threads N] [--repeat N] [--limit N] [--buckets a,b] [--datasets DIR] [--quiet]
//            [--live-twice]   ours-live only: each still fed twice in a row (2-frame confirmation measured),
//                             deterministic (no budget cap)
//   se-bench --ml-only --suite ... [--out ml.json]   localizer recall / FP per frame / latency (core/ml), see ml_only.cpp
//   se-bench --soak N --engine ours-live [--soak-clip 30] [--soak-size 640x360] [--soak-first-clip C] [--soak-seed S] [--soak-kinds a,b]
//            [--budget-ms 30] [--soak-dump DIR] [--threads N] [--out soak.json]   false-read soak (soak.cpp)
//   se-bench --soak-repro CLIP[:FRAME] [--soak-seed S] [--soak-dump DIR]          regenerate a soak clip as PGM
//
// A suite dir contains bucket subdirs, each with manifest.json (written by ml/synth or bench/fetch.sh):
//   {"bucket": "...", "items": [{"file", "symbology": "qr"|"code128"|null, "text_escaped"|"text", ...}]}
// A dir that itself has manifest.json is treated as a single bucket.
#include "engine.h"
#include "json.h"
#include "ml_only.h"
#include "negatives.h"
#include "soak.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#include <stdlib.h>  // getloadavg

#include "stb_image.h"

namespace fs = std::filesystem;
using namespace bench;

namespace bench {
std::vector<EngineInfo>& engineRegistry() {
  static std::vector<EngineInfo> r;
  return r;
}
}  // namespace bench

#ifndef SE_ROOT_DIR
#define SE_ROOT_DIR "."
#endif

struct Item {
  std::string bucket, file, path, symbology, expected;  // expected = escaped text, "" for negatives
  bool positive = false;
  bool hasQuad = false;
  float quad[8] = {};  // GT quad (manifest "quad": [[x,y]*4]), used by --ml-only
};

struct Outcome {
  bool ok = false;
  int nResults = 0, nFalse = 0;
  double ms = 0;
  bool loadFailed = false;
  std::string got;  // wrong results "sym:text | ..." (escaped), for failure analysis
  std::vector<std::pair<std::string, double>> stages;
};

static bool readFile(const fs::path& p, std::string& out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  std::stringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

static bool loadBucket(const fs::path& dir, std::vector<Item>& items, std::string& bucketName) {
  std::string txt;
  if (!readFile(dir / "manifest.json", txt)) return false;
  Json j;
  if (!JsonParser(txt).parse(j) || j.type != Json::Obj) {
    fprintf(stderr, "bad manifest: %s\n", (dir / "manifest.json").c_str());
    return false;
  }
  bucketName = j.str("bucket", dir.filename().string());
  auto* arr = j.get("items");
  if (!arr || arr->type != Json::Arr) return false;
  for (auto& it : arr->a) {
    Item x;
    x.bucket = bucketName;
    x.file = it.str("file");
    x.path = (dir / x.file).string();
    auto* sym = it.get("symbology");
    x.positive = sym && sym->type == Json::Str;
    if (x.positive) {
      x.symbology = sym->s;
      auto* te = it.get("text_escaped");
      x.expected = (te && te->type == Json::Str) ? te->s : escapeNonGraphical(it.str("text"));
      auto* q = it.get("quad");
      if (q && q->type == Json::Arr && q->a.size() == 4) {
        x.hasQuad = true;
        for (int k = 0; k < 4; ++k) {
          const Json& pt = q->a[size_t(k)];
          if (pt.type != Json::Arr || pt.a.size() < 2) { x.hasQuad = false; break; }
          x.quad[2 * k] = float(pt.a[0].n);
          x.quad[2 * k + 1] = float(pt.a[1].n);
        }
      }
    }
    items.push_back(std::move(x));
  }
  return true;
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

struct Agg {
  int n = 0, nPos = 0, read = 0, results = 0, falseReads = 0, falseImages = 0, loadFailed = 0;
  std::vector<double> ms;
  std::map<std::string, std::vector<double>> stages;
  std::map<std::string, std::pair<int, int>> bySym;  // sym -> (n, read)
  void add(const Item& it, const Outcome& o) {
    ++n;
    if (o.loadFailed) { ++loadFailed; return; }
    if (it.positive) {
      ++nPos;
      read += o.ok;
      auto& s = bySym[it.symbology];
      s.first++;
      s.second += o.ok;
    }
    results += o.nResults;
    falseReads += o.nFalse;
    falseImages += o.nFalse > 0;
    ms.push_back(o.ms);
    for (auto& st : o.stages) stages[st.first].push_back(st.second);
  }
  std::string json(bool perStage, const std::string& ind) const {
    std::ostringstream s;
    s << "{\"n\": " << n << ", \"n_pos\": " << nPos << ", \"read\": " << read
      << ", \"read_rate\": " << (nPos ? fmt(double(read) / nPos) : "null") << ", \"results\": " << results
      << ", \"false_reads\": " << falseReads << ", \"false_read_images\": " << falseImages
      << ", \"false_read_rate\": " << (results ? fmt(double(falseReads) / results, 6) : "0")
      << ", \"ms_mean\": " << fmt(ms.empty() ? 0 : [&] { double t = 0; for (double v : ms) t += v; return t / ms.size(); }(), 3)
      << ", \"ms_median\": " << fmt(pct(ms, 0.5), 3) << ", \"ms_p95\": " << fmt(pct(ms, 0.95), 3)
      << ", \"load_failed\": " << loadFailed << ",\n" << ind << " \"by_symbology\": {";
    bool first = true;
    for (auto& kv : bySym) {
      s << (first ? "" : ", ") << jsonEscape(kv.first) << ": {\"n\": " << kv.second.first << ", \"read\": " << kv.second.second
        << ", \"read_rate\": " << fmt(kv.second.first ? double(kv.second.second) / kv.second.first : 0) << "}";
      first = false;
    }
    s << "}";
    if (perStage) {
      s << ",\n" << ind << " \"stages\": {";
      first = true;
      for (auto& kv : stages) {
        // log2-spaced histogram from 1/16 ms to 1 s
        std::vector<int> hist(15, 0);
        for (double v : kv.second) {
          int b = int(std::floor(std::log2(std::max(v, 1e-6)) + 4));
          hist[std::clamp(b, 0, 14)]++;
        }
        s << (first ? "" : ", ") << "\n" << ind << "  " << jsonEscape(kv.first) << ": {\"n\": " << kv.second.size()
          << ", \"ms_median\": " << fmt(pct(kv.second, 0.5), 3) << ", \"ms_p95\": " << fmt(pct(kv.second, 0.95), 3)
          << ", \"hist_log2ms_from_-4\": [";
        for (size_t i = 0; i < hist.size(); ++i) s << (i ? "," : "") << hist[i];
        s << "]}";
        first = false;
      }
      s << "}";
    }
    s << "}";
    return s.str();
  }
};

static void usage() {
  fprintf(stderr,
          "usage: se-bench --suite quick|full|zxing|<dir> [--engine NAME] [--out report.json]\n"
          "                [--per-stage] [--threads N] [--repeat N] [--limit N] [--buckets a,b,...] [--datasets DIR] [--quiet]\n"
          "                [--live-twice]   (ours-live: each still fed twice as consecutive frames of one track, no budget cap)\n"
          "       se-bench --ml-only --suite ... [--out ml.json] [--threads N] [--repeat N]   (ML localizer recall/FP/latency)\n"
          "       se-bench --soak N [--engine ours-live] [--soak-clip 30] [--soak-size 640x360] [--soak-seed S]\n"
          "                [--soak-kinds text,texture,fabric,grid,stripes,fake-code128,fake-qr,mixed] [--budget-ms 30] [--soak-deterministic]\n"
          "                [--soak-dump DIR] [--threads N] [--out soak.json]          (false-read soak on negatives)\n"
          "       se-bench --soak-repro CLIP[:FRAME] [--soak-seed S] [--soak-dump DIR]\n"
          "engines:\n");
  for (auto& e : engineRegistry()) fprintf(stderr, "  %-14s %s\n", e.name.c_str(), e.description.c_str());
}

int main(int argc, char** argv) {
  std::string suite = "quick", engineName = "zxing-vanilla", outPath, datasets = std::string(SE_ROOT_DIR) + "/bench/datasets";
  std::string bucketFilter;
  bool perStage = false, quiet = false, mlOnly = false, liveTwice = false;
  SoakOptions soak;
  soak.frames = 0;
  std::string repro;
  int threads = 1, limit = 0, repeat = 1;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) { usage(); exit(2); }
      return argv[++i];
    };
    if (a == "--suite") suite = next();
    else if (a == "--engine") engineName = next();
    else if (a == "--out") outPath = next();
    else if (a == "--per-stage") perStage = true;
    else if (a == "--threads") threads = std::max(1, atoi(next().c_str()));
    else if (a == "--limit") limit = atoi(next().c_str());
    else if (a == "--repeat") repeat = std::max(1, atoi(next().c_str()));
    else if (a == "--buckets") bucketFilter = "," + next() + ",";
    else if (a == "--datasets") datasets = next();
    else if (a == "--quiet") quiet = true;
    else if (a == "--live-twice") liveTwice = true;
    else if (a == "--ml-only") mlOnly = true;
    else if (a == "--soak") soak.frames = atoll(next().c_str());
    else if (a == "--soak-clip") soak.clipLen = std::max(1, atoi(next().c_str()));
    else if (a == "--soak-size") { std::string v = next(); if (sscanf(v.c_str(), "%dx%d", &soak.w, &soak.h) != 2) { usage(); return 2; } }
    else if (a == "--soak-first-clip") soak.firstClip = atoll(next().c_str());
    else if (a == "--soak-seed") soak.seed = strtoull(next().c_str(), nullptr, 10);
    else if (a == "--soak-dump") soak.dumpDir = next();
    else if (a == "--budget-ms") soak.budgetMs = atof(next().c_str());
    else if (a == "--soak-repro") repro = next();
    else if (a == "--soak-deterministic") { soak.deterministic = true; soak.budgetMs = 1e9; }
    else if (a == "--soak-positive-control") soak.positiveControl = true;
    else if (a == "--soak-kinds") {
      std::stringstream ss(next());
      std::string k;
      while (std::getline(ss, k, ',')) {
        int id = NegativeGenerator::kindFromName(k);
        if (id < 0) { fprintf(stderr, "unknown soak kind %s\n", k.c_str()); return 2; }
        soak.kinds.push_back(id);
      }
    }
    else if (a == "--list-engines" || a == "-h" || a == "--help") { usage(); return a == "--list-engines" ? 0 : 2; }
    else { fprintf(stderr, "unknown arg %s\n", a.c_str()); usage(); return 2; }
  }
  const EngineInfo* einfo = nullptr;
  for (auto& e : engineRegistry())
    if (e.name == engineName || (engineName == "zxing" && e.name == "zxing-vanilla")) einfo = &e;
  if (!repro.empty()) {
    long long clip = atoll(repro.c_str());
    int frame = repro.find(':') != std::string::npos ? atoi(repro.substr(repro.find(':') + 1).c_str()) : -1;
    return soakRepro(soak, clip, frame, soak.dumpDir.empty() ? std::string("soak-repro") : soak.dumpDir);
  }
  if (!einfo && !mlOnly) { fprintf(stderr, "unknown engine '%s'\n", engineName.c_str()); usage(); return 2; }
  if (liveTwice && engineName != "ours-live") { fprintf(stderr, "--live-twice needs --engine ours-live\n"); return 2; }
  if (soak.frames > 0) {
    soak.threads = threads;
    soak.outPath = outPath;
    soak.quiet = quiet;
    return runSoak(*einfo, soak);
  }
#ifndef SE_BENCH_HAVE_ML
  if (mlOnly) { fprintf(stderr, "--ml-only needs core/ml (build with SE_MODULES including ml)\n"); return 2; }
#endif

  fs::path suiteDir;
  if (suite == "quick" || suite == "full") suiteDir = fs::path(datasets) / ("synth-" + suite);
  else if (suite == "zxing") suiteDir = fs::path(datasets) / "zxing-samples";
  else suiteDir = suite;
  if (!fs::is_directory(suiteDir)) {
    fprintf(stderr, "suite dir not found: %s (generate with: python3 -m ml.synth --bench %s, or bench/fetch.sh)\n",
            suiteDir.c_str(), suite.c_str());
    return 2;
  }

  // ---- load manifests
  std::vector<Item> items;
  std::vector<std::string> bucketOrder;
  std::vector<fs::path> dirs;
  if (fs::exists(suiteDir / "manifest.json")) dirs.push_back(suiteDir);
  else {
    // keep suite.json order when present, else alphabetical
    std::string sj;
    if (readFile(suiteDir / "suite.json", sj)) {
      Json j;
      if (JsonParser(sj).parse(j))
        if (auto* b = j.get("buckets"))
          for (auto& x : b->a) dirs.push_back(suiteDir / x.s);
    }
    if (dirs.empty()) {
      for (auto& d : fs::directory_iterator(suiteDir))
        if (d.is_directory() && fs::exists(d.path() / "manifest.json")) dirs.push_back(d.path());
      std::sort(dirs.begin(), dirs.end());
    }
  }
  for (auto& d : dirs) {
    std::string name;
    std::vector<Item> bi;
    if (!loadBucket(d, bi, name)) { fprintf(stderr, "skip %s (no/bad manifest)\n", d.c_str()); continue; }
    if (!bucketFilter.empty() && bucketFilter.find("," + name + ",") == std::string::npos) continue;
    if (limit > 0 && int(bi.size()) > limit) {
      // keep both symbologies: take every k-th item
      std::vector<Item> sub;
      double step = double(bi.size()) / limit;
      for (int k = 0; k < limit; ++k) sub.push_back(bi[size_t(k * step)]);
      bi.swap(sub);
    }
    bucketOrder.push_back(name);
    for (auto& x : bi) items.push_back(std::move(x));
  }
  if (items.empty()) { fprintf(stderr, "no items\n"); return 2; }

#ifdef SE_BENCH_HAVE_ML
  if (mlOnly) {
    std::vector<MlItem> ml;
    ml.reserve(items.size());
    for (auto& it : items) {
      MlItem m;
      m.bucket = it.bucket; m.file = it.file; m.path = it.path; m.positive = it.positive; m.hasQuad = it.hasQuad;
      memcpy(m.quad, it.quad, sizeof m.quad);
      ml.push_back(std::move(m));
    }
    MlRunOptions mo;
    mo.threads = threads; mo.repeat = repeat; mo.quiet = quiet; mo.outPath = outPath; mo.suite = suite;
    mo.suiteDir = fs::absolute(suiteDir).lexically_normal().string();
    return runMlOnly(ml, bucketOrder, mo);
  }
#endif

  // ---- run
  std::vector<Outcome> outcomes(items.size());
  std::atomic<size_t> nextIdx{0}, done{0};
  std::mutex logMu;
  auto t0 = std::chrono::steady_clock::now();
  auto worker = [&]() {
    auto eng = einfo->make();
    if (!eng) return;
    if (liveTwice) eng->setDeterministic();  // no blurry/failing-frame 12 ms cap: read counts reproducible
    DecodeOutput out;
    while (true) {
      size_t i = nextIdx.fetch_add(1);
      if (i >= items.size()) break;
      const Item& it = items[i];
      Outcome& o = outcomes[i];
      int w, h, c;
      unsigned char* px = stbi_load(it.path.c_str(), &w, &h, &c, 1);
      if (!px) {
        o.loadFailed = true;
        std::lock_guard<std::mutex> g(logMu);
        fprintf(stderr, "load failed: %s\n", it.path.c_str());
        continue;
      }
      // --repeat N: decode N times, keep the fastest wall time (robust to preemption on a loaded host);
      // results and stages come from the last run. reset() (untimed) drops live state of the previous image / pass.
      double best = 1e300;
      for (int r = 0; r < repeat; ++r) {
        out.detections.clear();
        out.stages.clear();
        eng->reset();
        auto a = std::chrono::steady_clock::now();
        eng->decode(px, w, h, out);
        // --live-twice: the same still again as the next frame of the same track (live 2-frame confirmation);
        // the image counts as read if either frame read it (detections of both frames, duplicates dropped; ms = both frames)
        if (liveTwice) {
          eng->decode(px, w, h, out);
          std::vector<Detection> uniq;
          for (size_t k = 0; k < out.detections.size(); ++k) {
            bool dup = false;
            for (auto& u : uniq) dup = dup || (u.symbology == out.detections[k].symbology && u.text == out.detections[k].text);
            if (!dup) uniq.push_back(out.detections[k]);
          }
          out.detections.swap(uniq);
        }
        auto b = std::chrono::steady_clock::now();
        best = std::min(best, std::chrono::duration<double, std::milli>(b - a).count());
      }
      stbi_image_free(px);
      o.ms = best;
      o.nResults = int(out.detections.size());
      for (auto& d : out.detections) {
        std::string esc = escapeNonGraphical(d.text);
        bool match = it.positive && esc == it.expected && (d.symbology == it.symbology);
        if (match) o.ok = true;
        else {
          o.nFalse++;
          // record the WRONG texts (symbology:text), so false reads next to a correct read stay visible
          if (o.got.size() < 512) o.got += (o.got.empty() ? "" : " | ") + d.symbology + ":" + esc;
        }
      }
      o.stages = out.stages;
      size_t k = ++done;
      if (!quiet && (k % 200 == 0 || k == items.size())) {
        std::lock_guard<std::mutex> g(logMu);
        fprintf(stderr, "\r  %zu/%zu", k, items.size());
        if (k == items.size()) fprintf(stderr, "\n");
      }
    }
  };
  std::vector<std::thread> pool;
  for (int t = 0; t < threads; ++t) pool.emplace_back(worker);
  for (auto& t : pool) t.join();
  double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

  // ---- aggregate
  std::map<std::string, Agg> agg;
  Agg total, totalPos;
  for (size_t i = 0; i < items.size(); ++i) {
    agg[items[i].bucket].add(items[i], outcomes[i]);
    total.add(items[i], outcomes[i]);
  }
  // hard buckets = everything except clean / negatives / angle-0 / small-module-3px
  Agg hard;
  for (size_t i = 0; i < items.size(); ++i) {
    const auto& b = items[i].bucket;
    if (b != "clean" && b != "negatives" && b != "angle-0" && b != "small-module-3px") hard.add(items[i], outcomes[i]);
  }

  // ---- console table
  printf("%-22s %6s %8s %7s %9s %9s\n", "bucket", "n", "read%", "false", "med ms", "p95 ms");
  for (auto& b : bucketOrder) {
    auto& a = agg[b];
    printf("%-22s %6d %8s %7d %9.2f %9.2f\n", b.c_str(), a.n, a.nPos ? fmt(100.0 * a.read / a.nPos, 1).c_str() : "-",
           a.falseReads, pct(a.ms, 0.5), pct(a.ms, 0.95));
  }
  printf("%-22s %6d %8s %7d %9.2f %9.2f\n", "TOTAL", total.n, fmt(total.nPos ? 100.0 * total.read / total.nPos : 0, 1).c_str(),
         total.falseReads, pct(total.ms, 0.5), pct(total.ms, 0.95));
  printf("engine=%s suite=%s images=%zu threads=%d repeat=%d wall=%.1fs\n", einfo->name.c_str(), suite.c_str(), items.size(), threads,
         repeat, wall);

  // ---- JSON
  double load1 = -1;
  {
    double la[3];
    if (getloadavg(la, 3) > 0) load1 = la[0];
  }
  if (!outPath.empty()) {
    std::ostringstream s;
    char date[64];
    time_t now = time(nullptr);
    strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", localtime(&now));
    s << "{\n \"schema\": 1,\n \"tool\": \"se-bench\",\n \"engine\": " << jsonEscape(einfo->name)
      << ",\n \"engine_description\": " << jsonEscape(einfo->description) << ",\n \"suite\": " << jsonEscape(suite)
      << ",\n \"suite_dir\": " << jsonEscape(fs::absolute(suiteDir).lexically_normal().string()) << ",\n \"date\": \"" << date
      << "\",\n \"threads\": " << threads << ",\n \"repeat\": " << repeat << ",\n \"loadavg_1m\": " << fmt(load1, 2) << ",\n \"wall_s\": " << fmt(wall, 2) << ",\n \"limit\": " << limit
      << ",\n \"bucket_order\": [";
    for (size_t i = 0; i < bucketOrder.size(); ++i) s << (i ? ", " : "") << jsonEscape(bucketOrder[i]);
    s << "],\n \"buckets\": {";
    for (size_t i = 0; i < bucketOrder.size(); ++i)
      s << (i ? "," : "") << "\n  " << jsonEscape(bucketOrder[i]) << ": " << agg[bucketOrder[i]].json(perStage, "  ");
    s << "\n },\n \"overall\": " << total.json(perStage, " ") << ",\n \"hard\": " << hard.json(false, " ")
      << ",\n \"images\": [";
    for (size_t i = 0; i < items.size(); ++i) {
      auto& o = outcomes[i];
      s << (i ? "," : "") << "\n  [" << jsonEscape(items[i].bucket + "/" + items[i].file) << ", " << (o.ok ? 1 : 0) << ", "
        << fmt(o.ms, 2) << ", " << o.nFalse << (o.nFalse ? ", " + jsonEscape(o.got) : "") << "]";
    }
    s << "\n ]\n}\n";
    std::ofstream f(outPath);
    f << s.str();
    if (!f) { fprintf(stderr, "cannot write %s\n", outPath.c_str()); return 1; }
    fprintf(stderr, "wrote %s\n", outPath.c_str());
  }
  return 0;
}
