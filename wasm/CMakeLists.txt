# engine-<variant>.js/.wasm: se_api + core modules as an ES6 module factory (docs/06 build flags).
if (NOT EMSCRIPTEN)
  return()
endif()
if (NOT TARGET se_api)
  message(STATUS "wasm/: se_api not in SE_MODULES, skipping the engine target")
  return()
endif()

set(SE_ENGINE_EXPORTS
  _se_create _se_frame_buffer _se_frame_stride _se_rgba_buffer _se_ingest_rgba _se_process_frame
  _se_results _se_telemetry _se_decode_image _se_set_config _se_destroy _se_abi_version
  _se_sizeof_config _se_sizeof_result _se_sizeof_telemetry _se_version _se_config_alloc
  _se_config_free _se_bench_tier _malloc _free)
list(JOIN SE_ENGINE_EXPORTS "," _exports)

# Closure needs a Java runtime (google-closure-compiler --platform=java); OFF by default here.
option(SE_WASM_CLOSURE "Run the closure compiler on the JS glue" OFF)

# The glue is an ES module with a .js name: tell node so (browsers/bundlers ignore this file).
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/package.json "{ \"type\": \"module\" }\n")

add_executable(engine engine_main.cpp)
target_link_libraries(engine PRIVATE se_flags se_api)
set_target_properties(engine PROPERTIES OUTPUT_NAME "engine-${SE_VARIANT}" SUFFIX ".js")
target_link_options(engine PRIVATE
  -O3
  -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createEngine
  -sENVIRONMENT=worker,node
  -sALLOW_MEMORY_GROWTH=0 -sINITIAL_MEMORY=48MB -sSTACK_SIZE=1MB
  -sFILESYSTEM=0 -sASSERTIONS=0
  "-sEXPORTED_FUNCTIONS=${_exports}"
  "-sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP32,HEAPF32,HEAPF64,UTF8ToString"
)
if (SE_WASM_CLOSURE)
  target_link_options(engine PRIVATE --closure=1)
endif()
if (SE_VARIANT STREQUAL "simd-mt")
  target_link_options(engine PRIVATE -sPTHREAD_POOL_SIZE=3)
endif()

if (SE_BUILD_TESTS)
  add_test(NAME wasm_smoke_${SE_VARIANT}
    COMMAND node ${CMAKE_CURRENT_SOURCE_DIR}/smoke_test.mjs $<TARGET_FILE:engine> ${SE_ROOT}/core/tests/data/api)
endif()
