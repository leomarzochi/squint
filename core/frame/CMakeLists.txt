add_library(se_frame STATIC frame_ops.cpp)
target_link_libraries(se_frame PUBLIC se_flags se_mem)
se_add_test(test_frame SOURCES frame_ops_test.cpp LIBS se_frame se_malloc_counter)
