// ml_dump (agent K tool, not a test): runs the int8 CNN on every 160x120 frame of an images.npy
// (uint8, shape (N,120,160), as written by ml/localizer/dataset.py) and writes the raw int32 head
// [N][15][20][8] to out.bin, for post-processing / calibration experiments in Python.
//   ml_dump images.npy out.bin
#include <cstdio>
#include <cstring>
#include <vector>

#include "ml/localizer.h"

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: ml_dump images.npy out.bin\n");
    return 2;
  }
  FILE* f = std::fopen(argv[1], "rb");
  if (!f) return 1;
  char magic[8];
  if (std::fread(magic, 1, 8, f) != 8) return 1;
  uint16_t hl = 0;
  if (magic[6] == 1) {
    if (std::fread(&hl, 2, 1, f) != 1) return 1;
  } else {
    uint32_t h4 = 0;
    if (std::fread(&h4, 4, 1, f) != 1) return 1;
    hl = static_cast<uint16_t>(h4);
  }
  std::vector<char> hdr(hl + 1, 0);
  if (std::fread(hdr.data(), 1, hl, f) != hl) return 1;
  const size_t fb = static_cast<size_t>(se::ml::kInW) * se::ml::kInH;
  std::vector<uint8_t> img(fb);
  std::vector<uint8_t> scratch(se::ml::localizerScratchBytes());
  std::vector<int32_t> head(se::ml::kGridW * se::ml::kGridH * se::ml::kHeadC);
  FILE* o = std::fopen(argv[2], "wb");
  if (!o) return 1;
  int n = 0;
  while (std::fread(img.data(), 1, fb, f) == fb) {
    const se::ImageView v{img.data(), se::ml::kInW, se::ml::kInH, se::ml::kInW};
    if (se::ml::runLocalizerGraph(v, head.data(), scratch.data(), scratch.size()) != se::Status::Ok) return 1;
    std::fwrite(head.data(), sizeof(int32_t), head.size(), o);
    ++n;
  }
  std::fclose(o);
  std::fclose(f);
  std::printf("%d frames\n", n);
  return 0;
}
