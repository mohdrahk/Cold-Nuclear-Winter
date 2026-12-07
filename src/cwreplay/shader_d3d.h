// Direct3D 12 shaders for the native renderer (docs/NATIVE_PORT.md, "Direct3D 12 fallback"). The
// renderer's GLSL goes to SPIR-V with shaderc as for Vulkan; for Direct3D 12 that SPIR-V is
// translated to HLSL by SPIRV-Cross (refs/SPIRV-Cross) and compiled to DXBC, shader model 5.1, by
// d3dcompiler_47.dll, which is part of Windows. Windows builds with SPIRV-Cross only (CW_D3D12).

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace cw::replay
{
    // True when d3dcompiler_47.dll loads and has D3DCompile.
    bool d3dShaderCompilerAvailable();

    // SPIR-V (as shaderc writes it) to DXBC for SDL's Direct3D 12 backend. SDL's register layout
    // is the SPIR-V one with the descriptor set as the register space, which SPIRV-Cross keeps,
    // and its vertex inputs are TEXCOORD<location>, SPIRV-Cross's default. Returns an empty
    // vector and sets error on failure. CWREPLAY_HLSL_DUMP=FOLDER writes each HLSL there.
    //
    // Direct3D 12 links a vertex shader to a fragment shader by packed signature registers, where
    // Vulkan matches by location: SPIRV-Cross lists the varyings in location order and the
    // compiler packs them in that order, so a fragment shader must declare its vertex shader's
    // outputs from location 0 up to the last one it reads (the shadow receiver declares uv for
    // this). Pipeline creation fails with E_INVALIDARG otherwise.
    std::vector<uint8_t> spirvToDxbc(const std::vector<uint8_t> &spirv, bool vertex, const char *name, std::string &error);
}
