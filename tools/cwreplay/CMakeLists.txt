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

# Direct3D 12 fallback (Windows, docs/NATIVE_PORT.md): SPIRV-Cross's core and HLSL sources from
# KhronosGroup/SPIRV-Cross (Apache-2.0), cloned into refs/SPIRV-Cross; tested at
# 41c2648c7d1d45b9c97922af2f6ad75e26802c29. Without it the renderer is Vulkan only.
set(CW_SPIRV_CROSS "${CW_ROOT}/refs/SPIRV-Cross" CACHE PATH "SPIRV-Cross source")
set(CW_D3D12 OFF)
if(WIN32 AND EXISTS "${CW_SPIRV_CROSS}/spirv_hlsl.cpp")
  set(CW_D3D12 ON)
  add_library(cw-spirv-cross STATIC
    "${CW_SPIRV_CROSS}/spirv_cross.cpp"
    "${CW_SPIRV_CROSS}/spirv_parser.cpp"
    "${CW_SPIRV_CROSS}/spirv_cross_parsed_ir.cpp"
    "${CW_SPIRV_CROSS}/spirv_cfg.cpp"
    "${CW_SPIRV_CROSS}/spirv_glsl.cpp"
    "${CW_SPIRV_CROSS}/spirv_hlsl.cpp")
  target_include_directories(cw-spirv-cross PUBLIC "${CW_SPIRV_CROSS}")
  if(MSVC)
    target_compile_options(cw-spirv-cross PRIVATE /W0 /utf-8)
  endif()
endif()
message(STATUS "cwreplay: Direct3D 12 fallback ${CW_D3D12}")
function(cw_d3d12 target)
  if(CW_D3D12)
    target_sources(${target} PRIVATE "${CW_ROOT}/src/cwreplay/shader_d3d.cpp")
    target_compile_definitions(${target} PRIVATE CW_D3D12)
    target_link_libraries(${target} PRIVATE cw-spirv-cross)
  endif()
endfunction()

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
cw_d3d12(cwreplay)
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
cw_d3d12(cw-native)
target_include_directories(cw-native PRIVATE "${CW_ROOT}/src" "${CW_SDL3}/include" "${CW_DEPS}/include")
target_link_libraries(cw-native PRIVATE "${CW_SDL3}/lib/SDL3.lib" "${CW_DEPS}/lib/shaderc_shared.lib")
if(MSVC)
  target_compile_options(cw-native PRIVATE /W3 /utf-8)
endif()
