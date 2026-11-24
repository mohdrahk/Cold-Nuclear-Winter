# cwreplay (docs/NATIVE_PORT.md, R2): a scene-capture viewer on SDL3 GPU. Built on its own,
# not with the game:
#
#   cmake -S tools/cwreplay -B build/cwreplay -G Ninja -DCMAKE_BUILD_TYPE=Release
#         [-DCW_SDL3=<SDL3 install with GPU support>] [-DCW_DEPS=<folder with shaderc>]
#
# CW_SDL3: SDL 3.4.18 built from its release zip with GPU on (the default, build/sdl3-gpu;
# see docs/NATIVE_PORT.md, R2). PCSX2's own SDL3 is built with SDL_VIDEO=OFF and has no GPU API.
# CW_DEPS: shaderc, from PCSX2's dependency build (docs/PCSX2_GS.md). Run with SDL3.dll and
# shaderc_shared.dll beside the exe (copied after the build).

cmake_minimum_required(VERSION 3.20)
project(cwreplay CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(CW_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(CW_DEPS "${CW_ROOT}/build/wt-pcsx2-gs/build/pcsx2-gs/deps" CACHE PATH "shaderc")
set(CW_SDL3 "${CW_ROOT}/build/sdl3-gpu" CACHE PATH "SDL3 with GPU support")

add_executable(cwreplay
  "${CW_ROOT}/src/cwreplay/main.cpp"
  "${CW_ROOT}/src/cwasset/cwasset.cpp"
  "${CW_ROOT}/src/cwasset/scene_ring.cpp"
  "${CW_ROOT}/src/runtime/disc/disc.cpp")
# SDL3's include folder first, so its headers win over the copy in CW_DEPS.
target_include_directories(cwreplay PRIVATE "${CW_ROOT}/src" "${CW_SDL3}/include" "${CW_DEPS}/include")
target_link_libraries(cwreplay PRIVATE "${CW_SDL3}/lib/SDL3.lib" "${CW_DEPS}/lib/shaderc_shared.lib")
if(MSVC)
  target_compile_options(cwreplay PRIVATE /W3 /utf-8)
endif()
add_custom_command(TARGET cwreplay POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CW_SDL3}/bin/SDL3.dll" "${CW_DEPS}/bin/shaderc_shared.dll"
          "$<TARGET_FILE_DIR:cwreplay>")

# cw-native.dll (R5): the same viewer inside the game's window, loaded by coldwinter.exe when
# [display] native = true. Beside the game it needs SDL3.dll built with GPU support (this
# folder's, the same 3.4.18 PCSX2 pins) and shaderc_shared.dll.
add_library(cw-native SHARED
  "${CW_ROOT}/src/cwreplay/main.cpp"
  "${CW_ROOT}/src/cwreplay/native_dll.cpp"
  "${CW_ROOT}/src/cwasset/cwasset.cpp"
  "${CW_ROOT}/src/cwasset/scene_ring.cpp"
  "${CW_ROOT}/src/runtime/disc/disc.cpp")
target_compile_definitions(cw-native PRIVATE CW_NATIVE_DLL)
target_include_directories(cw-native PRIVATE "${CW_ROOT}/src" "${CW_SDL3}/include" "${CW_DEPS}/include")
target_link_libraries(cw-native PRIVATE "${CW_SDL3}/lib/SDL3.lib" "${CW_DEPS}/lib/shaderc_shared.lib")
if(MSVC)
  target_compile_options(cw-native PRIVATE /W3 /utf-8)
endif()
