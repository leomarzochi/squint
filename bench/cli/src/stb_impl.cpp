// stb_image implementation unit (public domain, bench/cli/third_party/stb_image.h v2.30). PNG/JPEG/PGM only.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNM
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include "stb_image.h"
