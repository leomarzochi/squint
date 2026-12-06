# se_malloc_counter: counting global operator new/delete (debug aid, see malloc_counter.h).
add_library(se_malloc_counter STATIC malloc_counter.cpp)
target_link_libraries(se_malloc_counter PUBLIC se_flags)

# se_mem carries weak no-op counter functions; linking se_malloc_counter overrides them.
add_library(se_mem STATIC arena.cpp malloc_counter_stub.cpp)
target_link_libraries(se_mem PUBLIC se_flags)
if (SE_DEBUG_MALLOC_COUNTER)
  target_link_libraries(se_mem PUBLIC se_malloc_counter)
endif()

# Tests always link the real counter so the zero-allocation assertions run in every build.
se_add_test(test_mem SOURCES arena_test.cpp LIBS se_malloc_counter se_mem)
