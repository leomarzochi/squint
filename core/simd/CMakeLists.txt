add_library(se_simd INTERFACE)
target_link_libraries(se_simd INTERFACE se_flags)
se_add_test(test_simd SOURCES simd_test.cpp LIBS se_simd)
