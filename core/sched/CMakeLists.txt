# se_sched: per-frame deadline, cost model, work queue, adaptive degradation, tier config (agent G).
add_library(se_sched STATIC scheduler.cpp)
target_link_libraries(se_sched PUBLIC se_flags)
target_compile_options(se_sched PRIVATE ${SE_OPT_SIZE})
se_add_test(test_sched SOURCES scheduler_test.cpp LIBS se_sched)

# clip_replay (agent K): real-time .seclip replay through se_process_frame (needs the api module).
if (SE_MODULES STREQUAL "all" OR "api" IN_LIST SE_MODULES)
  add_executable(clip_replay tools/clip_replay.cpp)
  target_link_libraries(clip_replay PRIVATE se_flags se_api se_sched)
  if (EMSCRIPTEN)
    target_link_options(clip_replay PRIVATE -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sEXIT_RUNTIME=1)
  endif()
endif()
