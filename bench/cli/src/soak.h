// se-bench --soak N: false-read soak on procedurally generated negative clips (negatives.h). docs/07, roadmap P6.4.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "engine.h"

namespace bench {

struct SoakOptions {
  long long frames = 200000;
  long long firstClip = 0;  // --soak-first-clip: start at this clip (same per-clip seeds), for repros
  int clipLen = 30, w = 640, h = 360, threads = 1;
  unsigned long long seed = 20261127;
  double budgetMs = 30;
  std::vector<int> kinds;  // empty = all
  std::string outPath, dumpDir;
  int maxDumps = 50;
  bool quiet = false;
  bool deterministic = false;    // --soak-deterministic: no deadline, no budget cap -> same result every run (use --threads 1)
  bool positiveControl = false;  // --soak-positive-control (fake-code128 with valid checksum)
};

int runSoak(const EngineInfo& engine, const SoakOptions& opt);
// Regenerates clip `clip` (all frames if frame < 0) as PGMs in outDir.
int soakRepro(const SoakOptions& opt, long long clip, int frame, const std::string& outDir);
uint64_t soakClipSeed(uint64_t base, long long clip);

}  // namespace bench
