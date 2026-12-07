# Cold Winter runtime: the disc layer, its test and the runtime host.
#
#   tools/ps2recomp/setup.sh --runtime        # PS2Recomp's stock runtime
#                                             # (PS2X_GS_BACKEND=CPU|PARALLEL_GS)
#   cmake -S . -B build/host -G Ninja -DCMAKE_CXX_COMPILER=clang++
#   ninja -C build/host && ctest --test-dir build/host
#
# The game code itself is not built here: tools/recomp/build_game.py builds
# it into its own library, which the host loads at start (docs/RECOMP.md).
cmake_minimum_required(VERSION 3.21)
project(coldwinter LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(PS2RECOMP_DIR "${CMAKE_SOURCE_DIR}/refs/PS2Recomp" CACHE PATH "PS2Recomp checkout (tools/ps2recomp/setup.sh)")
set(PS2RECOMP_BUILD "${PS2RECOMP_DIR}/out/recomp" CACHE PATH "PS2Recomp build folder")

enable_testing()

add_library(cw_disc STATIC src/runtime/disc/disc.cpp)
target_include_directories(cw_disc PUBLIC src/runtime)
if(NOT MSVC)
  target_compile_options(cw_disc PRIVATE -Wall -Wextra)
endif()

add_executable(test_disc tests/test_disc.cpp)
target_link_libraries(test_disc PRIVATE cw_disc)
add_test(NAME disc COMMAND test_disc "${CMAKE_CURRENT_BINARY_DIR}/test_disc_work")

add_executable(test_pad_spec tests/test_pad_spec.cpp)
target_include_directories(test_pad_spec PRIVATE src/host)
add_test(NAME pad_spec COMMAND test_pad_spec)

foreach(piece settings game_stamp update_logic)
    add_executable(test_${piece} tests/test_${piece}.cpp src/host/${piece}.cpp)
    target_include_directories(test_${piece} PRIVATE src/host)
    target_compile_features(test_${piece} PRIVATE cxx_std_20)
    add_test(NAME ${piece} COMMAND test_${piece})
endforeach()

add_executable(test_netgame_link tests/test_netgame_link.cpp src/host/netgame_link.cpp src/host/game_stamp.cpp)
target_include_directories(test_netgame_link PRIVATE src/host)
target_compile_features(test_netgame_link PRIVATE cxx_std_20)
add_test(NAME netgame_link COMMAND test_netgame_link)

add_executable(test_overlay_logic tests/test_overlay_logic.cpp src/host/overlay_logic.cpp src/host/settings.cpp)
target_include_directories(test_overlay_logic PRIVATE src/host)
target_compile_features(test_overlay_logic PRIVATE cxx_std_20)
add_test(NAME overlay_logic COMMAND test_overlay_logic)

# The updater end to end (tests/updater): the same updater code built as 0.1.1 and 0.2.0, run
# against a local fake release server. Windows only, like the updater.
if(WIN32)
  find_package(Python3 COMPONENTS Interpreter)
  foreach(side old new)
    add_executable(update_cli_${side} tests/updater/update_cli.cpp src/host/updater.cpp
      src/host/update_logic.cpp src/host/game_stamp.cpp)
    target_include_directories(update_cli_${side} PRIVATE src/host)
    target_compile_features(update_cli_${side} PRIVATE cxx_std_20)
    target_link_libraries(update_cli_${side} PRIVATE winhttp)
    if(MINGW)
      target_link_options(update_cli_${side} PRIVATE -static)
    endif()
  endforeach()
  target_compile_definitions(update_cli_old PRIVATE CW_VERSION="0.1.1")
  target_compile_definitions(update_cli_new PRIVATE CW_VERSION="0.2.0")
  if(Python3_Interpreter_FOUND)
    add_test(NAME updater_e2e COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/updater/test_updater_e2e.py"
      --old $<TARGET_FILE:update_cli_old> --new $<TARGET_FILE:update_cli_new>)
  endif()
endif()

add_executable(test_settings_loading tests/test_settings_loading.cpp src/host/settings.cpp)
target_include_directories(test_settings_loading PRIVATE src/host)
target_compile_features(test_settings_loading PRIVATE cxx_std_20)
add_test(NAME settings_loading COMMAND test_settings_loading)

# The host needs the stock runtime built by tools/ps2recomp/setup.sh --runtime.
set(_rt "${PS2RECOMP_BUILD}/ps2xRuntime/libps2_runtime.a")
set(_iop "${PS2RECOMP_BUILD}/ps2xIOP/libps2_iop.a")
file(GLOB_RECURSE _raylib "${PS2RECOMP_BUILD}/_deps/*/libraylib.a")
# The GS backend the runtime was built with, from its build cache. With
# PARALLEL_GS the runtime also needs paraLLEl-GS and Granite, in the order
# PS2Recomp's own runner links them. volk loads libvulkan at run time, so
# there is no -lvulkan.
set(_gs_backend CPU)
if(EXISTS "${PS2RECOMP_BUILD}/CMakeCache.txt")
  file(STRINGS "${PS2RECOMP_BUILD}/CMakeCache.txt" _gs_line REGEX "^PS2X_GS_BACKEND:")
  if(_gs_line)
    string(REGEX REPLACE "^[^=]*=" "" _gs_backend "${_gs_line}")
  endif()
endif()
set(_gs_libs)
if(_gs_backend STREQUAL "PARALLEL_GS")
  set(_pgs "${PS2RECOMP_BUILD}/_deps/parallel_gs-build")
  set(_gs_libs
    "${_pgs}/gs/libparallel-gs.a"
    "${_pgs}/Granite/vulkan/libgranite-vulkan.a"
    "${_pgs}/Granite/third_party/libgranite-volk.a"
    "${_pgs}/Granite/util/libgranite-util.a"
    rt
    "${_pgs}/Granite/math/libgranite-math.a")
  foreach(_lib IN LISTS _gs_libs)
    if(_lib MATCHES "/" AND NOT EXISTS "${_lib}")
      message(STATUS "paraLLEl-GS library missing (${_lib}); rerun tools/ps2recomp/setup.sh --runtime")
      set(_rt "${_lib}") # skips the host below
    endif()
  endforeach()
endif()

if(EXISTS "${_rt}" AND EXISTS "${_iop}" AND _raylib)
  list(GET _raylib 0 _raylib)
  message(STATUS "coldwinter host: runtime GS backend ${_gs_backend}")
  add_executable(coldwinter
    src/host/main.cpp src/host/audio_watch.cpp src/host/bink_watch.cpp src/host/disc_io.cpp
    src/host/game_stamp.cpp src/host/heap.cpp src/host/movies.cpp src/host/netgame_link.cpp src/host/overlay.cpp
    src/host/movie_skip.cpp src/host/native_renderer.cpp src/host/overlay_logic.cpp src/host/karma_watch.cpp src/host/karma_vanilla.cpp
    src/host/pad_script.cpp src/host/recorder.cpp src/host/rwa.cpp src/host/rw_watch.cpp
    src/host/scene_capture.cpp src/host/settings.cpp src/cwasset/scene_ring.cpp
    src/host/sif_log.cpp src/host/rw_world.cpp src/host/start_level.cpp src/host/trace.cpp src/host/update_logic.cpp
    src/host/updater.cpp src/host/update_prompt.cpp src/host/widescreen.cpp
    src/host/frame_rate.cpp src/host/load_speed.cpp)
  target_include_directories(coldwinter PRIVATE
    "${PS2RECOMP_DIR}/ps2xRuntime/include" "${PS2RECOMP_DIR}/ps2xIOP/include"
    "${PS2RECOMP_BUILD}/_deps/raylib-src/src")
  target_compile_options(coldwinter PRIVATE -march=x86-64-v2)
  # The whole runtime goes in, with its symbols exported: the game library
  # is loaded at start and resolves the runtime functions it calls against
  # the executable.
  target_link_options(coldwinter PRIVATE -fuse-ld=lld -Wl,--export-dynamic)
  target_link_libraries(coldwinter PRIVATE cw_disc
    -Wl,--whole-archive "${_rt}" -Wl,--no-whole-archive ${_gs_libs} "${_iop}" "${_raylib}"
    X11 GL pthread dl m)
else()
  message(STATUS "PS2Recomp runtime not built (${_rt}); skipping the coldwinter host")
endif()
