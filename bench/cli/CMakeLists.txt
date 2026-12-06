# se-bench: native still-image benchmark CLI (docs/07, P2.3). Written by agent C, owned by agent I (wave 2).
# Engines: zxing-vanilla (always), ours (only when the C ABI target se_api exists).
if (EMSCRIPTEN)
  return()  # native tool only
endif()

add_executable(se-bench
  src/main.cpp
  src/engine_zxing.cpp
  src/negatives.cpp
  src/soak.cpp
  src/stb_impl.cpp)
target_include_directories(se-bench PRIVATE src third_party)
target_compile_features(se-bench PRIVATE cxx_std_20)
target_compile_options(se-bench PRIVATE -Wall -Wextra)
target_compile_definitions(se-bench PRIVATE SE_ROOT_DIR="${SE_ROOT}")
target_link_libraries(se-bench PRIVATE ZXing)
find_package(Threads)
if (Threads_FOUND)
  target_link_libraries(se-bench PRIVATE Threads::Threads)
endif()

# zxing headers use throw; se_api propagates se_flags (-fno-exceptions) PUBLIC, so re-enable it for the zxing adapter.
set_source_files_properties(src/engine_zxing.cpp PROPERTIES COMPILE_OPTIONS "-fexceptions")

if (TARGET se_api)
  target_sources(se-bench PRIVATE src/engine_ours.cpp)
  target_link_libraries(se-bench PRIVATE se_api)
  target_compile_definitions(se-bench PRIVATE SE_BENCH_HAVE_OURS=1)
  message(STATUS "se-bench: 'ours' engine enabled (se_api)")
else()
  message(STATUS "se-bench: se_api not built, only zxing-vanilla")
endif()

# --ml-only (localizer recall / FP / latency): needs core/ml (agent F). Added by agent I.
if (TARGET se_ml)
  target_sources(se-bench PRIVATE src/ml_only.cpp)
  target_link_libraries(se-bench PRIVATE se_ml)
  target_compile_definitions(se-bench PRIVATE SE_BENCH_HAVE_ML=1)
  message(STATUS "se-bench: --ml-only enabled (se_ml)")
endif()

# se-probe: preprocessing experiments (agent L). Needs se_api (which pulls in preprocess).
if (TARGET se_api)
  add_executable(se-probe src/probe.cpp src/stb_impl.cpp)
  target_include_directories(se-probe PRIVATE src third_party)
  target_link_libraries(se-probe PRIVATE se_api)
endif()
