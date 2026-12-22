# se_api: the C ABI (docs/08) + the per-frame pipeline (pipeline.cpp, agent G). zxing_bridge.cpp is
# the only TU of this module that includes zxing headers and is built with exceptions (see SE_WASM_EH in
# the root CMakeLists.txt); the rest uses -fno-exceptions.
add_library(se_api STATIC api.cpp pipeline.cpp zxing_bridge.cpp)
target_link_libraries(se_api PUBLIC se_flags se_mem se_frame se_preprocess se_sched se_track se_localize
                                    se_decode1d se_decode2d se_ml PRIVATE ZXing)
target_compile_definitions(se_api PRIVATE SE_VARIANT_NAME="${SE_VARIANT}")
target_compile_options(se_api PRIVATE ${SE_OPT_SIZE})
if (EMSCRIPTEN)
  set_source_files_properties(zxing_bridge.cpp PROPERTIES COMPILE_OPTIONS "${SE_ZXING_EH_FLAGS};-fcxx-exceptions")
else()
  set_source_files_properties(zxing_bridge.cpp PROPERTIES COMPILE_OPTIONS "-fexceptions;-fcxx-exceptions")
endif()

se_add_test(test_api SOURCES api_test.cpp LIBS se_api se_malloc_counter)
if (EMSCRIPTEN AND TARGET test_api)
  target_link_options(test_api PRIVATE -sSTACK_SIZE=1MB)  # production stack (docs/06)
endif()

# End-to-end pipeline tests on synthetic frame sequences (uses the decode1d / decode2d test generators).
if (SE_BUILD_TESTS AND TARGET se_decode1d_testgen AND TARGET se_decode2d_testutil)
  se_add_test(test_pipeline SOURCES pipeline_test.cpp LIBS se_api se_malloc_counter se_decode1d_testgen se_decode2d_testutil)
  if (EMSCRIPTEN)
    target_link_options(test_pipeline PRIVATE -sSTACK_SIZE=1MB)
  endif()
endif()
