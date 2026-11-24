# MinGW / llvm-mingw build of the Windows host and the recompiled game, for the first-start
# build (docs/FIRST_START.md). tools/windows/CMakeLists.txt stays the MSVC build.
#
#   cmake -S tools/mingw -B build/mingw/host -G Ninja -DCMAKE_BUILD_TYPE=Release
#         -DCMAKE_C_COMPILER=<mingw gcc or clang> -DCMAKE_CXX_COMPILER=<mingw g++ or clang++>
#
# CW_GAME_DLL=ON (the release layout) builds game.dll from the generated code and a
# coldwinter.exe without game code. The exe exports the runtime symbols listed in
# config/runtime_exports.def; the DLL imports them through an import library made from the
# same list with llvm-dlltool.
cmake_minimum_required(VERSION 3.21)
project(ColdWinterMingw C CXX)

get_filename_component(CW_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(CW_GENERATED_DIR "${CW_ROOT}/build/win/measure/recomp-out" CACHE PATH "Generated game code")
set(CW_UNITY_BATCH_SIZE 64 CACHE STRING "Generated functions per unity translation unit")
option(CW_GAME_DLL "Build game.dll; the host loads it at startup" ON)
set(CW_RUNTIME_EXPORTS "${CW_ROOT}/config/runtime_exports.def" CACHE PATH "Symbols the game DLL imports")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# CPU keeps the quick test free of Vulkan; -DPS2X_GS_BACKEND=PARALLEL_GS is what the release uses.
set(PS2X_GS_BACKEND CPU CACHE STRING "GS backend: CPU or PARALLEL_GS")
# GCC's LTO builds a TLS init function per partition for ps2_vu_detail::regionCounters and the
# VU program shards collide at link. The runtime is fast enough without whole-program LTO.
set(PS2X_ENABLE_LTO OFF CACHE BOOL "" FORCE)
foreach(off PS2X_ENABLE_AGRESSIVE_LOGS PS2X_ENABLE_IOP_RPC_TRACE PS2X_ENABLE_FFMPEG PS2X_ENABLE_DEBUG_UI
            PS2X_ENABLE_SCCACHE PS2X_BUILD_RECOMP PS2X_BUILD_ANALYZER PS2X_BUILD_TEST PS2X_BUILD_STUDIO)
  set(${off} OFF CACHE BOOL "" FORCE)
endforeach()
set(PS2X_BUILD_RUNTIME ON CACHE BOOL "" FORCE)
# The compiled VU routines: without them the 3D levels run interpreted.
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
list(APPEND CW_HOST_CPP "${CW_ROOT}/src/cwasset/scene_ring.cpp") # R5 live ring
set(CW_DISC_CPP "${CW_ROOT}/src/runtime/disc/disc.cpp")

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(CW_BIGOBJ -Wa,-mbig-obj)
  set(CW_STATIC_RT -static-libgcc -static-libstdc++)
else()
  set(CW_BIGOBJ "")
  # llvm-mingw links libc++ and libunwind as DLLs by default; -static keeps the release
  # self-contained, as the MSVC build is (KERNEL32 and the other system DLLs remain).
  set(CW_STATIC_RT -static)
endif()

# One generated function is 5 MB; GCC's COFF sections need -mbig-obj for it, and the
# optimiser is slow on it, so it is built at -O1 in its own object.
set(CW_HUGE_CPP "${CW_GENERATED_DIR}/FUN_002d3648_0x2d3648.cpp")
list(REMOVE_ITEM CW_GENERATED_CPP "${CW_HUGE_CPP}")
add_library(cw_huge OBJECT "${CW_HUGE_CPP}")
target_include_directories(cw_huge PRIVATE "${CW_GENERATED_DIR}")
target_link_libraries(cw_huge PRIVATE ps2_runtime)
target_compile_options(cw_huge PRIVATE -O1 ${CW_BIGOBJ} -w)

# The generated code only needs the runtime's headers; the runtime itself comes from the exe.
set(CW_GEN_INCLUDES
  "${CW_GENERATED_DIR}"
  "${CW_ROOT}/refs/PS2Recomp/ps2xRuntime/include"
  "${CW_ROOT}/refs/PS2Recomp/ps2xIOP/include"
  "${CW_ROOT}/refs/PS2Recomp/ps2xRuntime/src/lib"
  "${CW_ROOT}/refs/PS2Recomp/ps2xRuntime/src/lib/Kernel")

if(CW_GAME_DLL)
  get_filename_component(CW_COMPILER_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
  find_program(CW_DLLTOOL NAMES llvm-dlltool dlltool HINTS "${CW_COMPILER_DIR}" REQUIRED)
  set(CW_IMPLIB "${CMAKE_BINARY_DIR}/libcoldwinter.dll.a")
  add_custom_command(OUTPUT "${CW_IMPLIB}"
    COMMAND "${CW_DLLTOOL}" -m i386:x86-64 -d "${CW_RUNTIME_EXPORTS}" -l "${CW_IMPLIB}"
    DEPENDS "${CW_RUNTIME_EXPORTS}"
    COMMENT "Import library for the runtime exports"
    VERBATIM)
  add_custom_target(cw_import_lib DEPENDS "${CW_IMPLIB}")
  set(CW_GAME_DEFS "")
  set(CW_EXE_SOURCES ${CW_HOST_CPP} ${CW_DISC_CPP})

  add_library(cw_game SHARED ${CW_GENERATED_CPP} ${CW_GAME_CPP} $<TARGET_OBJECTS:cw_huge>)
  target_include_directories(cw_game PRIVATE ${CW_GEN_INCLUDES})
  target_compile_options(cw_game PRIVATE -O2 ${CW_BIGOBJ} -w)
  target_link_options(cw_game PRIVATE -Wl,--export-all-symbols ${CW_STATIC_RT})
  target_link_libraries(cw_game PRIVATE "${CW_IMPLIB}")
  add_dependencies(cw_game cw_import_lib)
  # No "lib" prefix: the host looks for game.dll beside the exe.
  set_target_properties(cw_game PROPERTIES OUTPUT_NAME game PREFIX ""
    UNITY_BUILD ON UNITY_BUILD_MODE BATCH UNITY_BUILD_BATCH_SIZE "${CW_UNITY_BATCH_SIZE}")
  set_source_files_properties(${CW_GAME_CPP} PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
  set_source_files_properties("${CW_GENERATED_DIR}/register_functions.cpp" PROPERTIES
    SKIP_UNITY_BUILD_INCLUSION ON COMPILE_OPTIONS -O0)
else()
  set(CW_GAME_DEFS CW_STATIC_GAME)
  set(CW_EXE_SOURCES ${CW_HOST_CPP} ${CW_DISC_CPP} ${CW_GAME_CPP} ${CW_GENERATED_CPP} $<TARGET_OBJECTS:cw_huge>)
endif()

add_executable(coldwinter ${CW_EXE_SOURCES})
target_compile_definitions(coldwinter PRIVATE ${CW_GAME_DEFS} NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(coldwinter PRIVATE
  "${CW_ROOT}/src/runtime" "${CW_ROOT}/src/host" "${CW_GENERATED_DIR}")
# raylib for the F10 overlay's drawing; the runtime already links it, this adds its headers.
target_link_libraries(coldwinter PRIVATE ps2_runtime winhttp raylib)
target_compile_options(coldwinter PRIVATE -O2 ${CW_BIGOBJ} -w)
set_target_properties(coldwinter PROPERTIES
  UNITY_BUILD ON
  UNITY_BUILD_MODE BATCH
  UNITY_BUILD_BATCH_SIZE "${CW_UNITY_BATCH_SIZE}")
# The host's own sources have helper clashes in anonymous namespaces; keep them apart.
set_source_files_properties(${CW_HOST_CPP} ${CW_DISC_CPP} PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
if(CW_GAME_DLL)
  # Export exactly the names the DLL imports, so the two match at load.
  target_link_options(coldwinter PRIVATE
    "-Wl,${CW_RUNTIME_EXPORTS}" -Wl,--stack,33554432 ${CW_STATIC_RT})
else()
  target_link_options(coldwinter PRIVATE
    -Wl,--stack,33554432 -Wl,--allow-multiple-definition ${CW_STATIC_RT})
  set_source_files_properties("${CW_GENERATED_DIR}/register_functions.cpp" PROPERTIES
    SKIP_UNITY_BUILD_INCLUSION ON COMPILE_OPTIONS -O0)
endif()
