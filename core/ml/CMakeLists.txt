# ML localizer runtime (agent F): int8 CNN kernels, graph runner, post-processing.
add_library(se_ml STATIC kernels_scalar.cpp kernels_simd.cpp localizer.cpp)
target_link_libraries(se_ml PUBLIC se_flags)
if (NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  target_compile_options(se_ml PRIVATE -O3)
endif()

se_add_test(test_ml SOURCES ml_test.cpp LIBS se_ml)

# Timing tool (not a test): ml_bench [iterations]
add_executable(ml_bench ml_bench.cpp)
target_link_libraries(ml_bench PRIVATE se_ml)
target_compile_definitions(ml_bench PRIVATE SE_TEST_DATA_DIR="${SE_ROOT}/core/tests/data")
if (EMSCRIPTEN)
  target_link_options(ml_bench PRIVATE -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sEXIT_RUNTIME=1)
endif()

# Head dump for calibration experiments (agent K, not a test): ml_dump images.npy out.bin
if (NOT EMSCRIPTEN)
  add_executable(ml_dump ml_dump.cpp)
  target_link_libraries(ml_dump PRIVATE se_ml)
endif()
