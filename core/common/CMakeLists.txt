add_library(se_common INTERFACE)
target_link_libraries(se_common INTERFACE se_flags)
se_add_test(test_common SOURCES types_test.cpp LIBS se_common)
