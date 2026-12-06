add_library(se_preprocess STATIC stats.cpp contrast.cpp threshold.cpp glare.cpp temporal.cpp deblur.cpp)
target_link_libraries(se_preprocess PUBLIC se_flags se_mem se_frame)
se_add_test(test_preprocess SOURCES preprocess_test.cpp LIBS se_preprocess se_malloc_counter)

# Kernel timing tool (not a test): see status/A.md.
if (SE_BUILD_TESTS)
  add_executable(se_kernel_bench kernel_bench.cpp)
  target_link_libraries(se_kernel_bench PRIVATE se_preprocess)
  target_include_directories(se_kernel_bench PRIVATE ${SE_ROOT}/core)
  if (EMSCRIPTEN)
    target_link_options(se_kernel_bench PRIVATE -sALLOW_MEMORY_GROWTH=1)
  endif()
endif()
