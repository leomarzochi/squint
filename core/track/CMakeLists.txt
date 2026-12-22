# se_track: Kalman quad tracker, confirmation + dedupe, frame history ring (agent G).
# Links se_decode2d for the per-track QrFusionAccumulator.
add_library(se_track STATIC tracker.cpp)
target_link_libraries(se_track PUBLIC se_flags se_decode2d)
target_compile_options(se_track PRIVATE ${SE_OPT_SIZE})
se_add_test(test_track SOURCES tracker_test.cpp LIBS se_track)
