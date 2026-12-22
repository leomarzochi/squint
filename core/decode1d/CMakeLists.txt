add_library(se_decode1d STATIC code128.cpp)
target_link_libraries(se_decode1d PUBLIC se_flags)
target_compile_options(se_decode1d PRIVATE ${SE_OPT_SIZE})

if (SE_BUILD_TESTS)
  # Test-only helpers: Code 128 encoder/renderer, negatives, pipeline harness, zxing baseline.
  add_library(se_decode1d_testgen STATIC tests/code128_gen.cpp tests/harness.cpp tests/zxing_baseline.cpp)
  if (NOT EMSCRIPTEN)
    set_source_files_properties(tests/zxing_baseline.cpp PROPERTIES COMPILE_OPTIONS "-fexceptions;-frtti")
  endif()
  target_link_libraries(se_decode1d_testgen PUBLIC se_flags se_decode1d se_localize ZXing)

  se_add_test(test_decode1d SOURCES tests/code128_test.cpp LIBS se_decode1d se_decode1d_testgen)
  if (EMSCRIPTEN)
    target_link_options(test_decode1d PRIVATE -sSTACK_SIZE=1MB)  # production stack (docs/06)
  endif()

  # Read-rate / false-read / timing bench (not a ctest): prints the tables used in status/D.md.
  add_executable(bench_decode1d tests/bench_main.cpp)
  target_link_libraries(bench_decode1d PRIVATE se_flags se_decode1d se_decode1d_testgen)
  target_compile_definitions(bench_decode1d PRIVATE SE_TEST_DATA_DIR="${SE_ROOT}/core/tests/data"
                                                    SE_ROOT_DIR="${SE_ROOT}")
  if (EMSCRIPTEN)
    target_link_options(bench_decode1d PRIVATE -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sEXIT_RUNTIME=1 -sSTACK_SIZE=1MB)
  endif()
endif()
