// Engine adapter interface for se-bench. One instance per worker thread (engines need not be thread-safe).
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace bench {

struct Detection {
  std::string symbology;  // "qr" | "code128" | other zxing name, lower case
  std::string text;       // raw UTF-8 text (the bench escapes it zxing-style before comparing)
  float quad[8] = {};     // TL, TR, BR, BL (x, y)
};

struct DecodeOutput {
  std::vector<Detection> detections;
  // Optional per-stage timings (ms), e.g. {"localize", 1.2}. Reported with --per-stage.
  std::vector<std::pair<std::string, double>> stages;
};

class Engine {
 public:
  virtual ~Engine() = default;
  // Decode a single still image (Y8, tightly packed: stride == w). Full effort, no temporal state.
  virtual void decode(const uint8_t* y, int w, int h, DecodeOutput& out) = 0;
  // One frame of a video stream (soak / temporal runs). Default: a still decode. Live engines (ours-live) keep
  // tracker / fusion state across calls; tsMs increases monotonically, budgetMs is the per-frame deadline.
  virtual void decodeFrame(const uint8_t* y, int w, int h, double tsMs, double budgetMs, DecodeOutput& out) {
    (void)tsMs;
    (void)budgetMs;
    decode(y, w, h, out);
  }
  // Suite runs: called (untimed) before each image and each --repeat pass, so no temporal state carries over from
  // an unrelated image. Default: nothing to do (stateless still engines). Never called by the soak.
  virtual void reset() {}
  // Soak: remove every wall-clock dependence (budget caps) so a run is reproducible. Default: nothing to do.
  virtual void setDeterministic() {}
};

using EngineFactory = std::function<std::unique_ptr<Engine>()>;

struct EngineInfo {
  std::string name;
  std::string description;
  EngineFactory make;
};

// Registry, populated by static registrars in each adapter's .cpp.
std::vector<EngineInfo>& engineRegistry();

struct EngineRegistrar {
  EngineRegistrar(const char* name, const char* desc, EngineFactory f) {
    engineRegistry().push_back({name, desc, std::move(f)});
  }
};

}  // namespace bench
