cmake_minimum_required(VERSION 3.25)
project(squint LANGUAGES C CXX)

# ---- Options -------------------------------------------------------------
# SE_VARIANT: native | simd-st | simd-mt | scalar-st  (WASM variants need the Emscripten toolchain)
set(SE_VARIANT "native" CACHE STRING "Build variant")
option(SE_BUILD_TESTS "Build unit tests" ON)
# Native builds map the wasm_simd128.h intrinsics through SIMDe (third_party/simde) so SIMD kernels
# are tested natively too. OFF => native uses the scalar paths only.
option(SE_USE_SIMDE "Native: compile SIMD kernels via SIMDe" ON)
# Debug counter of operator new calls (core/mem/malloc_counter.h). Tests can assert zero
# allocations in the per-frame hot path after warm-up.
option(SE_DEBUG_MALLOC_COUNTER "Count heap allocations (debug)" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(SE_ROOT ${CMAKE_CURRENT_SOURCE_DIR})

# ---- Common flags for OUR code (not third_party) ---------------------------
add_library(se_flags INTERFACE)
target_include_directories(se_flags INTERFACE ${SE_ROOT}/core)
target_compile_options(se_flags INTERFACE -Wall -Wextra -fno-exceptions -fno-rtti)
if (EMSCRIPTEN)
  # Whole-program LTO for every WASM object, zxing included: ~10 KB gz smaller; scalar-st fast-bucket p95 +2.5 to 4.4% (under the 5% gate).
  add_compile_options(-flto)
  add_link_options(-flto)
  if (SE_VARIANT STREQUAL "simd-st" OR SE_VARIANT STREQUAL "simd-mt")
    target_compile_options(se_flags INTERFACE -msimd128)
    target_link_options(se_flags INTERFACE -msimd128)
    # Also for third_party (zxing): plain SIMD128 only, never -mrelaxed-simd (Safari 16.4).
    add_compile_options(-msimd128)
  endif()
  if (SE_VARIANT STREQUAL "simd-mt")
    target_compile_options(se_flags INTERFACE -pthread)
    target_link_options(se_flags INTERFACE -pthread)
    # Every object linked into a shared-memory module needs atomics/bulk-memory, zxing included.
    add_compile_options(-pthread)
  endif()
elseif (SE_USE_SIMDE)
  target_include_directories(se_flags INTERFACE ${SE_ROOT}/third_party/simde)
  target_compile_definitions(se_flags INTERFACE SE_USE_SIMDE=1)
endif()
if (SE_DEBUG_MALLOC_COUNTER)
  target_compile_definitions(se_flags INTERFACE SE_DEBUG_MALLOC_COUNTER=1)
endif()
# SE_OPT_SIZE: -Os for cold WASM code (setup, decoders, orchestration), where -O3 buys no measurable
# speed (docs/06). Modules add it with target_compile_options(<t> PRIVATE ${SE_OPT_SIZE}); hot kernels
# (frame, preprocess, localize, ml, QR finder/sampler) keep -O3. Empty for native builds.
set(SE_OPT_SIZE "")
if (EMSCRIPTEN AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(SE_OPT_SIZE -Os)
endif()

# ---- Third party ---------------------------------------------------------
# zxing-cpp: readers only, no writers/examples/C-API. Owned by the foundation module owner.
set(ZXING_READERS ON CACHE BOOL "" FORCE)
set(ZXING_WRITERS OFF CACHE STRING "" FORCE)
set(ZXING_C_API OFF CACHE BOOL "" FORCE)
set(ZXING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZXING_BLACKBOX_TESTS OFF CACHE BOOL "" FORCE)
set(ZXING_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
# v1 scope: QR + Code 128 only (docs/00-v1-scope.md). 1D stays on for Code128 tables/decoders.
foreach(fmt AZTEC DATAMATRIX MAXICODE PDF417)
  set(ZXING_ENABLE_${fmt} OFF CACHE BOOL "" FORCE)
endforeach()
set(ZXING_ENABLE_1D ON CACHE BOOL "" FORCE)
set(ZXING_ENABLE_QRCODE ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/zxing-cpp EXCLUDE_FROM_ALL)
# zxing throws AND catches internally (e.g. QRDecoder on malformed bit streams), so in WASM it needs
# real exception catching or a bad symbol aborts the module. Our own code stays -fno-exceptions;
# only zxing and core/api/zxing_bridge.cpp get these flags.
#   wasm: native WASM EH (-fwasm-exceptions): small/fast; Chrome 95+, Safari 15.2+, Firefox 100+.
#   js:   Emscripten JS-based EH (-fexceptions): works on every WASM browser, larger/slower.
if (EMSCRIPTEN)
  if (SE_VARIANT STREQUAL "scalar-st")
    set(_se_eh_default "js")   # fallback variant targets the oldest browsers
  else()
    set(_se_eh_default "wasm")
  endif()
  set(SE_WASM_EH "${_se_eh_default}" CACHE STRING "zxing exception handling in WASM: wasm | js")
  if (SE_WASM_EH STREQUAL "wasm")
    set(SE_ZXING_EH_FLAGS -fwasm-exceptions)
  else()
    set(SE_ZXING_EH_FLAGS -fexceptions)
  endif()
  target_compile_options(ZXing PRIVATE ${SE_ZXING_EH_FLAGS})
  target_link_options(ZXing INTERFACE ${SE_ZXING_EH_FLAGS})
  # zxing forces PIC; the engine is one static module, so plain non-PIC code is smaller.
  set_target_properties(ZXing PROPERTIES POSITION_INDEPENDENT_CODE OFF)
  # ODReader links every 1D reader, but we only ask zxing for Code 128: the others never run.
  # -Os them, outside zxing's PCH (built at -O3).
  set(_se_zx_cold_1d CodabarReader Code39Reader Code93Reader DataBarCommon DataBarReader DataBarExpandedReader
                     DataBarLimitedReader DXFilmEdgeReader ITFReader TelepenReader MultiUPCEANReader UPCEANCommon)
  list(TRANSFORM _se_zx_cold_1d REPLACE "(.+)" "third_party/zxing-cpp/core/src/oned/OD\\1.cpp")
  set_source_files_properties(${_se_zx_cold_1d} DIRECTORY third_party/zxing-cpp/core
    PROPERTIES COMPILE_OPTIONS "${SE_OPT_SIZE}" SKIP_PRECOMPILE_HEADERS ON)
endif()

add_library(doctest INTERFACE)
target_include_directories(doctest INTERFACE ${SE_ROOT}/third_party/doctest)

# ---- Testing helper --------------------------------------------------------
# se_add_test(<name> SOURCES a.cpp b.cpp LIBS se_x se_y)
# Native: runs the binary. WASM: runs it under node (NODERAWFS for test data access).
enable_testing()
function(se_add_test name)
  cmake_parse_arguments(T "" "" "SOURCES;LIBS" ${ARGN})
  if (NOT SE_BUILD_TESTS)
    return()
  endif()
  add_executable(${name} ${SE_ROOT}/core/common/test_main.cpp ${T_SOURCES})
  # REQUIRE/CHECK_THROWS etc. need this in every TU when built with -fno-exceptions
  # (test_main.cpp defines it itself, so only set it on the test's own sources).
  set_source_files_properties(${T_SOURCES} PROPERTIES COMPILE_DEFINITIONS DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)
  target_link_libraries(${name} PRIVATE se_flags doctest ${T_LIBS})
  target_compile_definitions(${name} PRIVATE SE_TEST_DATA_DIR="${SE_ROOT}/core/tests/data")
  if (EMSCRIPTEN)
    target_link_options(${name} PRIVATE -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sEXIT_RUNTIME=1)
    add_test(NAME ${name} COMMAND node $<TARGET_FILE:${name}>)
  else()
    add_test(NAME ${name} COMMAND ${name})
  endif()
endfunction()

# ---- Core modules ----------------------------------------------------------
# Convention: each core/<mod>/CMakeLists.txt defines STATIC library se_<mod>
# (linking se_flags PUBLIC) and its tests via se_add_test(test_<mod> ...).
# Modules are added only if their directory has a CMakeLists.txt, so owners can work in parallel.
# SE_MODULES: "all" or a ;-list (e.g. "common;frame;decode1d") so parallel owners can build
# only their own modules while others are mid-change.
set(SE_MODULES "all" CACHE STRING "Core modules to build")
foreach(mod common simd mem frame preprocess localize decode1d decode2d ml track sched api)
  if (NOT SE_MODULES STREQUAL "all" AND NOT mod IN_LIST SE_MODULES)
    continue()
  endif()
  if (EXISTS ${SE_ROOT}/core/${mod}/CMakeLists.txt)
    add_subdirectory(core/${mod})
  endif()
endforeach()

# SE_EXTRA_DIRS: non-core subprojects to add (owners building in parallel may set e.g. "wasm").
set(SE_EXTRA_DIRS "wasm;bench/cli" CACHE STRING "Extra subdirectories (wasm, bench/cli)")
foreach(dir ${SE_EXTRA_DIRS})
  if (EXISTS ${SE_ROOT}/${dir}/CMakeLists.txt)
    add_subdirectory(${dir})
  endif()
endforeach()
