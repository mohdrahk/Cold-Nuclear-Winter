# Native Windows build: one executable with the runtime (paraLLEl-GS on Vulkan,
# CPU rasterizer as fallback), the host and the recompiled game, compiled with
# MSVC as Burnout Dominator Reversed's port is. See tools/windows/build.ps1.
#
# Generated code is not built from the disc here yet: CW_GENERATED_DIR holds
# tools/recomp/recompile.sh's output. Phase 6 does this at first start.
cmake_minimum_required(VERSION 3.21)
project(ColdWinterWindows C CXX)

get_filename_component(CW_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(CW_GENERATED_DIR "${CW_ROOT}/build/win/data/recomp" CACHE PATH "Generated game code")
set(CW_UNITY_BATCH_SIZE 64 CACHE STRING "Generated functions per unity translation unit")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(PS2X_GS_BACKEND PARALLEL_GS CACHE STRING "" FORCE)
# The log options default to ON and add a tracker call to every generated function.
foreach(off PS2X_ENABLE_AGRESSIVE_LOGS PS2X_ENABLE_IOP_RPC_TRACE PS2X_BUILD_RECOMP PS2X_BUILD_ANALYZER PS2X_BUILD_TEST PS2X_BUILD_STUDIO
            PS2X_ENABLE_FFMPEG PS2X_ENABLE_DEBUG_UI PS2X_ENABLE_SCCACHE)
  set(${off} OFF CACHE BOOL "" FORCE)
endforeach()
set(PS2X_BUILD_RUNTIME ON CACHE BOOL "" FORCE)
# VU0 and VU1 programs recorded by a run with PS2_VU_PROGRAM_PROFILE set are compiled to
# C++. They come from the game: they stay in build/, never in the repository.
set(CW_VU_PROGRAMS "${CW_ROOT}/build/win/vu-programs" CACHE PATH "Recorded VU programs")
if(EXISTS "${CW_VU_PROGRAMS}/entries.txt")
  set(PS2X_VU_PROGRAM_PROFILES "${CW_VU_PROGRAMS}" CACHE STRING "" FORCE)
endif()
add_subdirectory("${CW_ROOT}/refs/PS2Recomp" ps2recomp EXCLUDE_FROM_ALL)

file(GLOB CW_GENERATED_CPP CONFIGURE_DEPENDS "${CW_GENERATED_DIR}/*.cpp")
if(NOT CW_GENERATED_CPP)
  message(FATAL_ERROR "No generated code in ${CW_GENERATED_DIR}")
endif()
file(GLOB CW_GAME_CPP CONFIGURE_DEPENDS "${CW_ROOT}/src/game/*.cpp")
file(GLOB CW_HOST_CPP CONFIGURE_DEPENDS "${CW_ROOT}/src/host/*.cpp")
set(CW_DISC_CPP "${CW_ROOT}/src/runtime/disc/disc.cpp")

# One generated function is 5 MB. /d2OptimizeHugeFunctions runs for hours on it
# (over 50 minutes and 27 GB without finishing), so it gets its own object, built
# without the flag. MSVC leaves it unoptimized, which makes its stack frame large:
# hence the 32 MB thread stacks below.
set(CW_HUGE_CPP "${CW_GENERATED_DIR}/FUN_002d3648_0x2d3648.cpp")
list(REMOVE_ITEM CW_GENERATED_CPP "${CW_HUGE_CPP}")
add_library(cw_huge OBJECT "${CW_HUGE_CPP}")
target_include_directories(cw_huge PRIVATE "${CW_GENERATED_DIR}")
target_link_libraries(cw_huge PRIVATE ps2_runtime)
target_compile_definitions(cw_huge PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(cw_huge PRIVATE /bigobj /utf-8 /FS /w)

add_executable(coldwinter ${CW_HOST_CPP} ${CW_DISC_CPP} ${CW_GAME_CPP} ${CW_GENERATED_CPP} $<TARGET_OBJECTS:cw_huge>)
target_link_options(coldwinter PRIVATE /STACK:33554432 /DEBUG)
# BDR_PROFILE=1 samples the game thread and names functions from the PDB (see
# refs/BurnoutDominator/docs/BOOT.md, section 10).
target_sources(coldwinter PRIVATE "${CW_ROOT}/refs/BurnoutDominator/src/burnout_profile.cpp")
set_source_files_properties("${CW_ROOT}/refs/BurnoutDominator/src/burnout_profile.cpp" PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
target_include_directories(coldwinter PRIVATE "${CW_ROOT}/refs/BurnoutDominator/src")
target_compile_definitions(coldwinter PRIVATE CW_PROFILE)
target_compile_definitions(coldwinter PRIVATE CW_STATIC_GAME NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(coldwinter PRIVATE "${CW_ROOT}/src/runtime" "${CW_ROOT}/src/host" "${CW_GENERATED_DIR}")
target_link_libraries(coldwinter PRIVATE ps2_runtime winhttp raylib)
target_compile_options(coldwinter PRIVATE /bigobj /utf-8 /FS /w)
# MSVC otherwise compiles the largest generated functions without optimization
# (warning C4883): frames of hundreds of KB on a 1 MB thread stack.
target_compile_options(coldwinter PRIVATE /d2OptimizeHugeFunctions)
set_target_properties(coldwinter PROPERTIES
  UNITY_BUILD ON
  UNITY_BUILD_MODE BATCH
  UNITY_BUILD_BATCH_SIZE "${CW_UNITY_BATCH_SIZE}")
# Only the generated functions go into unity files: the host's own sources
# have clashing helpers in anonymous namespaces.
set_source_files_properties(${CW_HOST_CPP} ${CW_DISC_CPP} ${CW_GAME_CPP} PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
# The table initializer, one statement per guest function, runs once at start;
# optimizing it takes longer than the rest of the build.
set_source_files_properties("${CW_GENERATED_DIR}/register_functions.cpp" PROPERTIES
  SKIP_UNITY_BUILD_INCLUSION ON COMPILE_OPTIONS /Od)
