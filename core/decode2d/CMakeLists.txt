add_library(se_decode2d STATIC
  qr_tables.cpp
  qr_finder.cpp
  qr_sampler.cpp
  qr_decode.cpp
  qr_zxing_bridge.cpp
)
target_link_libraries(se_decode2d PUBLIC se_flags se_common se_frame PRIVATE ZXing)
# zxing headers use `throw`: only the bridge TUs that include them are compiled with exceptions.
# In WASM use the root's zxing EH mode (SE_ZXING_EH_FLAGS: -fwasm-exceptions or -fexceptions).
if (EMSCRIPTEN AND SE_ZXING_EH_FLAGS)
  set(_se_d2_eh ${SE_ZXING_EH_FLAGS} -fcxx-exceptions)
else()
  set(_se_d2_eh -fexceptions -fcxx-exceptions)
endif()
set_source_files_properties(qr_zxing_bridge.cpp tests/zx_ref.cpp PROPERTIES COMPILE_OPTIONS "${_se_d2_eh}")
# Bit-stream / RS decoding is cold next to the finder and sampler (which keep -O3).
set_property(SOURCE qr_decode.cpp qr_tables.cpp qr_zxing_bridge.cpp APPEND PROPERTY COMPILE_OPTIONS ${SE_OPT_SIZE})

if (SE_BUILD_TESTS)
  # Test helpers (encoder, renderer, degradations, zxing reference): heap allocation allowed here.
  add_library(se_decode2d_testutil STATIC tests/qr_synth.cpp tests/qr_scene.cpp tests/zx_ref.cpp)
  target_link_libraries(se_decode2d_testutil PUBLIC se_flags se_decode2d PRIVATE ZXing)

  se_add_test(test_decode2d
    SOURCES tests/test_encoder.cpp tests/test_rs.cpp tests/test_qr.cpp
    LIBS se_decode2d_testutil se_decode2d)

  # Read-rate / perf bench (not a ctest): qr_bench [--n N] [--out file.md]
  add_executable(qr_bench tests/qr_bench.cpp)
  target_link_libraries(qr_bench PRIVATE se_flags se_decode2d_testutil se_decode2d se_preprocess)
  target_compile_definitions(qr_bench PRIVATE SE_TEST_DATA_DIR="${SE_ROOT}/core/tests/data")
  if (EMSCRIPTEN)
    target_link_options(qr_bench PRIVATE -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sEXIT_RUNTIME=1)
  endif()
endif()
