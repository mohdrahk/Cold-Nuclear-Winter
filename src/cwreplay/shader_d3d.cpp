// See shader_d3d.h.

#include "cwreplay/shader_d3d.h"

#include "spirv_hlsl.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3dcompiler.h>

#include <cstdlib>
#include <cstring>
#include <fstream>

namespace cw::replay
{
    namespace
    {
        pD3DCompile compileFunction()
        {
            static const pD3DCompile fn = [] {
                HMODULE module = LoadLibraryW(L"d3dcompiler_47.dll");
                return module ? reinterpret_cast<pD3DCompile>(GetProcAddress(module, "D3DCompile")) : nullptr;
            }();
            return fn;
        }
    }

    bool d3dShaderCompilerAvailable()
    {
        return compileFunction() != nullptr;
    }

    std::vector<uint8_t> spirvToDxbc(const std::vector<uint8_t> &spirv, bool vertex, const char *name, std::string &error)
    {
        const pD3DCompile compile = compileFunction();
        if (!compile)
        {
            error = "d3dcompiler_47.dll not found";
            return {};
        }
        std::string hlsl;
        try
        {
            std::vector<uint32_t> words(spirv.size() / 4);
            std::memcpy(words.data(), spirv.data(), words.size() * 4);
            spirv_cross::CompilerHLSL compiler(std::move(words));
            spirv_cross::CompilerHLSL::Options options;
            options.shader_model = 51; // register spaces, which SDL's layout needs
            compiler.set_hlsl_options(options);
            hlsl = compiler.compile();
        }
        catch (const std::exception &e)
        {
            error = std::string("SPIRV-Cross: ") + e.what();
            return {};
        }
        if (const char *dump = std::getenv("CWREPLAY_HLSL_DUMP"))
            std::ofstream(std::string(dump) + "/" + name + ".hlsl", std::ios::binary) << hlsl;

        ID3DBlob *code = nullptr, *messages = nullptr;
        const HRESULT hr = compile(hlsl.data(), hlsl.size(), name, nullptr, nullptr, "main", vertex ? "vs_5_1" : "ps_5_1",
                                   D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &messages);
        std::vector<uint8_t> out;
        if (SUCCEEDED(hr) && code)
        {
            const auto *bytes = static_cast<const uint8_t *>(code->GetBufferPointer());
            out.assign(bytes, bytes + code->GetBufferSize());
        }
        else
        {
            error = "D3DCompile failed";
            if (messages)
                error += std::string(": ") + static_cast<const char *>(messages->GetBufferPointer());
        }
        if (code)
            code->Release();
        if (messages)
            messages->Release();
        return out;
    }
}
