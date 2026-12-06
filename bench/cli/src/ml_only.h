// se-bench --ml-only: localizer recall / FP per frame / latency per bucket using core/ml (docs/05).
#pragma once
#include <string>
#include <vector>

namespace bench {

struct MlItem {
  std::string bucket, file, path;
  bool positive = false;
  bool hasQuad = false;
  float quad[8] = {};  // GT quad TL,TR,BR,BL (without quiet zone), full-res px
};

struct MlRunOptions {
  int threads = 1, repeat = 1;
  bool quiet = false;
  std::string outPath, suite, suiteDir;
};

// Returns the process exit code. Defined only when core/ml is built (SE_BENCH_HAVE_ML).
int runMlOnly(const std::vector<MlItem>& items, const std::vector<std::string>& bucketOrder, const MlRunOptions& opt);

}  // namespace bench
