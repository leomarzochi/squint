#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "api/api.h"
#include "doctest.h"

namespace {

// ---- Minimal binary PGM (P5) loader (test only) ----------------------------------------------
bool loadPgm(const std::string& path, std::vector<uint8_t>& px, int& w, int& h) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  char magic[3] = {};
  int maxv = 0;
  bool ok = std::fscanf(f, "%2s", magic) == 1 && std::strcmp(magic, "P5") == 0;
  auto readInt = [&](int& v) {
    int c;
    while ((c = std::fgetc(f)) != EOF) {
      if (c == '#') {
        while ((c = std::fgetc(f)) != EOF && c != '\n') {
        }
      } else if (c > ' ') {
        std::ungetc(c, f);
        return std::fscanf(f, "%d", &v) == 1;
      }
    }
    return false;
  };
  ok = ok && readInt(w) && readInt(h) && readInt(maxv) && maxv == 255;
  if (ok) {
    std::fgetc(f);
    px.resize(static_cast<size_t>(w) * h);
    ok = std::fread(px.data(), 1, px.size(), f) == px.size();
  }
  std::fclose(f);
  return ok;
}

std::string readFile(const std::string& path) {
  std::string s;
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return s;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
  std::fclose(f);
  return s;
}

// Copy a tightly packed Y8 image into the engine frame buffer (honouring its stride).
bool upload(se_engine* e, const std::vector<uint8_t>& px, int w, int h) {
  uint8_t* buf = se_frame_buffer(e, w, h);
  if (!buf) return false;
  const int stride = se_frame_stride(e);
  for (int y = 0; y < h; ++y) std::memcpy(buf + static_cast<size_t>(y) * stride, px.data() + static_cast<size_t>(y) * w, w);
  return true;
}

// ---- Code 128 (code set B) renderer -----------------------------------------------------------
const char* const kC128[107] = {
    "212222", "222122", "222221", "121223", "121322", "131222", "122213", "122312", "132212", "221213", "221312",
    "231212", "112232", "122132", "122231", "113222", "123122", "123221", "223211", "221132", "221231", "213212",
    "223112", "312131", "311222", "321122", "321221", "312212", "322112", "322211", "212123", "212321", "232121",
    "111323", "131123", "131321", "112313", "132113", "132311", "211313", "231113", "231311", "112133", "112331",
    "132131", "113123", "113321", "133121", "313121", "211331", "231131", "213113", "213311", "213131", "311123",
    "311321", "331121", "312113", "312311", "332111", "314111", "221411", "431111", "111224", "111422", "121124",
    "121421", "141122", "141221", "112214", "112412", "122114", "122411", "142112", "142211", "241211", "221114",
    "413111", "241112", "134111", "111242", "121142", "121241", "114212", "124112", "124211", "411212", "421112",
    "421211", "212141", "214121", "412121", "111143", "111341", "131141", "114113", "114311", "411113", "411311",
    "113141", "114131", "311141", "411131", "211412", "211214", "211232", "2331112"};

// Module sequence (true = bar) for `text` in code set B, with 10-module quiet zones.
std::vector<bool> code128B(const std::string& text) {
  std::vector<int> vals = {104};
  int check = 104;
  for (size_t i = 0; i < text.size(); ++i) {
    int v = text[i] - 32;
    vals.push_back(v);
    check += v * static_cast<int>(i + 1);
  }
  vals.push_back(check % 103);
  vals.push_back(106);
  std::vector<bool> m(10, false);
  for (int v : vals) {
    bool bar = true;
    for (const char* p = kC128[v]; *p; ++p, bar = !bar) m.insert(m.end(), *p - '0', bar);
  }
  m.insert(m.end(), 10, false);
  return m;
}

std::vector<uint8_t> renderBars(const std::vector<bool>& mods, int modulePx, int h, int& w, uint8_t dark, uint8_t light) {
  w = static_cast<int>(mods.size()) * modulePx;
  std::vector<uint8_t> px(static_cast<size_t>(w) * h);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) px[static_cast<size_t>(y) * w + x] = mods[x / modulePx] ? dark : light;
  return px;
}

std::string dataDir() {
  if (const char* d = std::getenv("SE_GOLDEN_DIR")) return d;  // e.g. the full converted sample set
  return std::string(SE_TEST_DATA_DIR) + "/api";
}

}  // namespace

TEST_CASE("ABI layout and introspection") {
  CHECK(se_abi_version() == SE_ABI_VERSION);
  CHECK(se_sizeof_config() == 64);
  CHECK(se_sizeof_result() == 4160);
  CHECK(se_sizeof_telemetry() == 128);
  CHECK(std::strncmp(se_version(), "0.2.0+", 6) == 0);
  CHECK(std::strstr(se_version(), "+ml1") != nullptr);
  for (const char* p : kC128) {
    int s = 0;
    for (const char* c = p; *c; ++c) s += *c - '0';
    CHECK(s == (std::strlen(p) == 7 ? 13 : 11));
  }
}

TEST_CASE("create / frame buffer / config / destroy") {
  se_engine* d = se_create(nullptr);
  CHECK(d != nullptr);
  se_destroy(d);
  se_config cfg;
  std::memset(&cfg, 0, sizeof cfg);
  cfg.max_width = 1280;
  cfg.max_height = 720;
  se_engine* e = se_create(&cfg);
  REQUIRE(e);
  CHECK(se_frame_buffer(e, 1280, 720) != nullptr);
  CHECK(reinterpret_cast<uintptr_t>(se_frame_buffer(e, 720, 1280)) % 64 == 0);
  CHECK(se_frame_stride(e) == 720);
  CHECK(se_frame_buffer(e, 1281, 720) == nullptr);
  CHECK(se_frame_buffer(e, 100, 50) != nullptr);
  CHECK(se_frame_stride(e) == 112);
  CHECK(se_process_frame(e, 99, 50, 0, 30) < 0);  // size mismatch with the frame buffer
  int n = -1;
  se_results(e, &n);
  CHECK(n == 0);
  se_set_config(e, &cfg);
  se_destroy(e);
  se_destroy(nullptr);
}

TEST_CASE("Code128 rendered in the test decodes (Y8 and RGBA paths) with telemetry") {
  se_engine* e = se_create(nullptr);
  REQUIRE(e);
  const std::string text = "SE-128 test 42";
  int w = 0;
  const int h = 80;
  auto px = renderBars(code128B(text), 3, h, w, 20, 230);
  // Embed in a larger gray frame.
  const int W = 640, H = 360, ox = (W - w) / 2, oy = 140;
  std::vector<uint8_t> frame(static_cast<size_t>(W) * H, 128);
  for (int y = 0; y < h; ++y) std::memcpy(&frame[static_cast<size_t>(oy + y) * W + ox], &px[static_cast<size_t>(y) * w], w);
  REQUIRE(upload(e, frame, W, H));
  int n = se_process_frame(e, W, H, 1234.5, 30.0);
  REQUIRE(n == 1);
  int cnt = 0;
  const se_result* r = se_results(e, &cnt);
  REQUIRE(cnt == 1);
  CHECK(r[0].symbology == 2);
  CHECK(std::string(r[0].text, r[0].text_len) == text);
  CHECK(r[0].text[r[0].text_len] == 0);
  CHECK(r[0].confidence >= 0.5f);
  CHECK(r[0].confidence <= 1.0f);
  CHECK(r[0].track_id > 0);
  CHECK(r[0].quad[0] >= ox - 2);
  CHECK(r[0].quad[0] <= ox + 40);
  const struct se_telemetry* t = se_telemetry(e);
  CHECK(t->frame_count == 1);
  CHECK(t->result_count == 1);
  CHECK(t->ts_ms == 1234.5);
  CHECK(t->width == W);
  CHECK(t->p98 >= 200);
  CHECK(t->p2 <= 40);
  CHECK(t->stage_ms[SE_STAGE_TOTAL] >= t->stage_ms[SE_STAGE_DECODE]);
  CHECK(t->last_status == 0);

  // RGBA path
  uint8_t* rgba = se_rgba_buffer(e, W, H);
  REQUIRE(rgba);
  for (size_t i = 0; i < frame.size(); ++i) {
    rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = frame[i];
    rgba[4 * i + 3] = 255;
  }
  REQUIRE(se_ingest_rgba(e, W, H) == 0);
  // same code, same track, inside the 1500 ms cool-down: decoded but not reported again (docs/04 §8)
  CHECK(se_process_frame(e, W, H, 1300, 30) == 0);
  CHECK(se_telemetry(e)->result_count == 0);
  {
    se_config cc;
    std::memset(&cc, 0, sizeof cc);
    cc.duplicate_cooldown_ms = -1;  // continuous: every read is reported
    se_set_config(e, &cc);
  }
  REQUIRE(se_ingest_rgba(e, W, H) == 0);
  CHECK(se_process_frame(e, W, H, 1333, 30) == 1);

  // ROI excluding the code -> nothing found
  se_config c;
  std::memset(&c, 0, sizeof c);
  c.roi_x = 0;
  c.roi_y = 0;
  c.roi_w = 1;
  c.roi_h = 0.3f;
  se_set_config(e, &c);
  REQUIRE(upload(e, frame, W, H));
  CHECK(se_process_frame(e, W, H, 0, 30) == 0);
  CHECK(se_telemetry(e)->last_status == 1);
  // symbology mask QR only -> Code128 ignored
  c.roi_w = 0;
  c.symbologies = SE_SYM_QR;
  se_set_config(e, &c);
  CHECK(se_decode_image(e, W, H) == 0);
  se_destroy(e);
}

TEST_CASE("golden: zxing blackbox QR + Code128 subset via se_decode_image") {
  const std::string dir = dataDir();
  const std::string manifest = readFile(dir + "/manifest.txt");
  REQUIRE_MESSAGE(!manifest.empty(), "missing " << dir << "/manifest.txt");
  se_config cfg;
  std::memset(&cfg, 0, sizeof cfg);
  cfg.max_width = 4096;
  cfg.max_height = 4096;
  se_engine* e = se_create(&cfg);
  REQUIRE(e);
  int total = 0, ok = 0, okQr = 0, nQr = 0;
  size_t pos = 0;
  while (pos < manifest.size()) {
    size_t eol = manifest.find('\n', pos);
    if (eol == std::string::npos) eol = manifest.size();
    std::string line = manifest.substr(pos, eol - pos);
    pos = eol + 1;
    size_t sp = line.find(' ');
    if (sp == std::string::npos) continue;
    const std::string file = line.substr(0, sp), sym = line.substr(sp + 1);
    std::vector<uint8_t> px;
    int w, h;
    REQUIRE_MESSAGE(loadPgm(dir + "/" + file, px, w, h), file);
    const std::string expect = readFile(dir + "/" + file.substr(0, file.size() - 4) + ".txt");
    ++total;
    const bool isQr = sym == "QR";
    nQr += isQr;
    bool hit = false;
    if (upload(e, px, w, h) && se_decode_image(e, w, h) > 0) {
      int n = 0;
      const se_result* r = se_results(e, &n);
      for (int i = 0; i < n; ++i)
        hit |= r[i].symbology == (isQr ? 1 : 2) && std::string(r[i].text, r[i].text_len) == expect;
    }
    ok += hit;
    okQr += hit && isQr;
    if (!hit) MESSAGE("not decoded: " << file);
  }
  std::printf("golden: %d/%d decoded (QR %d/%d, Code128 %d/%d) from %s\n", ok, total, okQr, nQr, ok - okQr, total - nQr,
              dir.c_str());
  CHECK(total > 0);
  CHECK(ok >= 0.95 * total);
  se_destroy(e);
}

// Real iPhone 17 Pro Max frame (bench/web/clips/real Good_code_128, 1920x1080 recording, 1200x800 crop):
// Code 128 rotated 90 deg on a box label, text and box edges around it. Live (tier 2, 30 ms) must read it
// within 3 frames, landscape and transposed to portrait; still mode reads it too. status/T.md.
TEST_CASE("real frame: Code 128 on a box label, live and still") {
  std::vector<uint8_t> px;
  int w = 0, h = 0;
  REQUIRE(loadPgm(std::string(SE_TEST_DATA_DIR) + "/real/c128_box_1080p_crop.pgm", px, w, h));
  std::vector<uint8_t> tr(px.size());
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) tr[static_cast<size_t>(x) * h + y] = px[static_cast<size_t>(y) * w + x];
  const std::string expect = "YQGK16842";
#if defined(__EMSCRIPTEN__) && !defined(__wasm_simd128__)
  const double budgetMs = 150.0;  // scalar WASM is several times slower: 30 ms is not a meaningful live budget there
#else
  const double budgetMs = 30.0;
#endif
  auto hasRead = [&](se_engine* e) {
    int n = 0;
    const se_result* r = se_results(e, &n);
    for (int i = 0; i < n; ++i)
      if (r[i].symbology == SE_SYM_CODE128 && std::string(r[i].text, r[i].text_len) == expect) return true;
    return false;
  };
  for (int orient = 0; orient < 2; ++orient) {
    const std::vector<uint8_t>& img = orient ? tr : px;
    const int iw = orient ? h : w, ih = orient ? w : h;
    se_config cfg;
    std::memset(&cfg, 0, sizeof cfg);
    cfg.max_width = 1920;
    cfg.max_height = 1920;
    cfg.tier = 2;
    se_engine* e = se_create(&cfg);
    REQUIRE(e);
    int first = -1;
    for (int f = 0; f < 3 && first < 0; ++f) {
      REQUIRE(upload(e, img, iw, ih));
      if (se_process_frame(e, iw, ih, 33.3 * f, budgetMs) > 0 && hasRead(e)) first = f;
    }
    CHECK_MESSAGE(first >= 0, "live, orientation " << orient);
    REQUIRE(upload(e, img, iw, ih));
    CHECK_MESSAGE((se_decode_image(e, iw, ih) > 0 && hasRead(e)), "still, orientation " << orient);
    se_destroy(e);
  }
}
