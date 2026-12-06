add_library(se_localize STATIC linear1d.cpp)
target_link_libraries(se_localize PUBLIC se_flags)

# The 1D localizer tests render synthetic codes with the decode1d test generator.
if (SE_BUILD_TESTS AND (SE_MODULES STREQUAL "all" OR "decode1d" IN_LIST SE_MODULES))
  se_add_test(test_localize SOURCES tests/linear1d_test.cpp LIBS se_localize se_decode1d_testgen)
  if (EMSCRIPTEN)
    target_link_options(test_localize PRIVATE -sSTACK_SIZE=1MB)
  endif()
endif()
