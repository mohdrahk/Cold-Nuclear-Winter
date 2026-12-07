// cwreplay: R2 of docs/NATIVE_PORT.md. Draws a scene capture (src/host/scene_capture.cpp) with
// the game's own geometry and textures from the player's disc, on SDL3 GPU (Vulkan, or Direct3D 12
// when Vulkan can't start), the way Burnout 3 Native's b3replay draws its captures. A viewer for
// the native renderer's work.
//
//   cwreplay --disc ISO --level LEVELS/PS2/PRBR.DFF --capture FILE [--frame N]
//            [--offscreen OUT.bmp] [--scale S] [--gpu vulkan|direct3d12]
//
// Window: Left/Right step through the captured frames, Escape quits.
// --offscreen draws one frame without a window and writes a BMP (for checks).

#include "cwasset/cwasset.h"
#include "cwasset/scene_ring.h"
#include "cwreplay/embed.h"
#include "runtime/disc/disc.h"
#ifdef CW_D3D12
#include "cwreplay/shader_d3d.h"
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_gpu.h>
#include <shaderc/shaderc.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <stdexcept>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    const char *kVertexShader = R"(#version 450
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec2 inUv2;
layout(location = 3) in vec3 inNormal;
layout(location = 4) in vec4 inColour;
layout(location = 0) out vec2 uv;
layout(location = 1) out vec3 world;
layout(location = 2) out vec2 uv2;
layout(location = 3) out float viewDepth;
layout(location = 4) out vec3 normal;
layout(location = 5) out vec4 vcolour;
layout(location = 6) out vec2 envUv;
layout(location = 7) out vec3 vertexLight;
layout(set = 1, binding = 0) uniform Draw
{
    mat4 model;  // the atomic's LTM: RwMatrix rows right, up, at, pos as columns of a mat4
    vec4 right;  // camera LTM
    vec4 up;
    vec4 at;
    vec4 pos;
    vec4 params; // view window x, y; the camera's near plane (the fragment shader cuts there); far
    vec4 extra;  // x: the camera's projection, 2 for parallel (the pause menu, the front end);
                 // y, z: half a game pixel in clip space (1 / width, 1 / height)
};
// The fragment stage's material block, also given to this stage for per-vertex lighting.
layout(set = 1, binding = 1) uniform VertexLights
{
    vec4 materialColour, mode, lighting, ambient, counts;
    vec4 dirDir[4], dirCol[4];
    vec4 ptPos[8], ptCol[8], ptDir[8];
    vec4 fog, fogRange, env;
    vec4 uvx, uvy; // RpMatFX base UV transform: u' = dot(uvx.xyz, (u, v, 1)), v' likewise; uvy.w 1 when on
} L;
void main()
{
    vec4 w = model * vec4(inPos, 1.0);
    world = w.xyz;
    vec3 d = w.xyz - pos.xyz;
    float x = dot(d, right.xyz), y = dot(d, up.xyz), z = dot(d, at.xyz);
    // One depth range for every pass, so passes with different near planes share the buffer.
    float n = 0.05, f = params.w;
    // RenderWare: the camera's right vector points to screen left.
    if (extra.x > 1.5)
    {
        // Parallel: the view window is the half-size of the view in world units.
        gl_Position = vec4(-x / params.x, y / params.y, clamp(z / f, 0.0, 1.0), 1.0);
    }
    else
        gl_Position = vec4(-x / params.x, y / params.y, z * f / (f - n) - f * n / (f - n), z);
    // The GS samples a pixel at its whole coordinate, the GPU at its centre: half a game pixel
    // right and down puts the picture where the GS puts it (extra.y, z: 1 / the camera's size).
    gl_Position.xy += vec2(extra.y, -extra.z) * gl_Position.w;
    uv = L.uvy.w > 0.5 ? vec2(dot(L.uvx.xyz, vec3(inUv, 1.0)), dot(L.uvy.xyz, vec3(inUv, 1.0))) : inUv;
    uv2 = inUv2;
    viewDepth = z;
    normal = mat3(model) * inNormal;
    vcolour = inColour;
    // env.z 3: the GS's vertex colour, prelit times the material colour in whole steps of its
    // 0..128 scale (the VU program's FTOI0).
    if (L.env.z > 2.5)
        vcolour.rgb = floor(inColour.rgb * L.materialColour.rgb * 128.0) / 128.0;
    // MatFX environment map (librw's matfx_env.vert): the normal in camera space, x and y
    // scaled to 0..1.
    vec3 en = dot(normal, normal) > 1e-8 ? normalize(normal) : vec3(0.0);
    envUv = vec2(0.5 + 0.5 * dot(en, right.xyz), 0.5 - 0.5 * dot(en, up.xyz));
    // RenderWare's lights at the vertex, as the PS2 lights them (used for the rooms).
    vec3 vsum = L.ambient.rgb * L.lighting.z;
    for (int i = 0; i < int(L.counts.x); ++i)
        vsum += max(dot(en, -L.dirDir[i].xyz), 0.0) * L.dirCol[i].rgb * L.lighting.w;
    for (int i = 0; i < int(L.counts.y); ++i)
    {
        vec3 d = L.ptPos[i].xyz - w.xyz;
        float dist = length(d);
        if (dist >= L.ptPos[i].w || dist < 1e-4)
            continue;
        vec3 l = d / dist;
        if (L.ptDir[i].w != 0.0 && dot(-l, L.ptDir[i].xyz) < L.ptDir[i].w)
            continue;
        vsum += max(dot(en, l), 0.0) * (1.0 - dist / L.ptPos[i].w) * L.ptCol[i].rgb * L.lighting.w;
    }
    vertexLight = vsum;
}
)";

    // The 2D layer (RwIm2D: HUD, menus, text): screen-space vertices already in clip space,
    // a texture and the vertex colour.
    const char *kVertexShader2D = R"(#version 450
layout(location = 0) in vec2 inPos;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec4 inColour;
layout(location = 0) out vec2 uv;
layout(location = 1) out vec4 colour;
void main()
{
    gl_Position = vec4(inPos, 0.0, 1.0);
    uv = inUv;
    colour = inColour;
}
)";

    // The same with the 2D layer's depth: the game's Im2D z (0 to 65535, larger nearer, GS
    // ZTST GEQUAL) as 1 - z / 65535, tested LESS_OR_EQUAL against the 2D depth buffer.
    const char *kVertexShader2DZ = R"(#version 450
layout(location = 0) in vec2 inPos;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec4 inColour;
layout(location = 3) in float inDepth;
layout(location = 0) out vec2 uv;
layout(location = 1) out vec4 colour;
void main()
{
    gl_Position = vec4(inPos, inDepth, 1.0);
    uv = inUv;
    colour = inColour;
}
)";

    constexpr uint32_t kFloats2D = 9; // prepare2D's vertex: x, y, u, v, r, g, b, a, depth

    const char *kFragmentShader2D = R"(#version 450
layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 colour;
layout(location = 0) out vec4 outColour;
layout(set = 2, binding = 0) uniform sampler2D tex;
void main()
{
    outColour = texture(tex, uv) * colour;
}
)";

    // Shadows (docs/NATIVE_PORT.md, "Shadows"). A caster is drawn into its 128x128 shadow target
    // in its material's colour alone: the game sets it to black with the shadow's strength as
    // alpha (0xe6 to 0xfb) and pipeline 0xb18774 (0xb187a8 skinned) draws it untextured, unlit.
    const char *kFragmentShaderCaster = R"(#version 450
layout(location = 0) out vec4 colour;
layout(set = 3, binding = 0) uniform Material
{
    vec4 materialColour;
};
void main()
{
    colour = materialColour;
}
)";

    // A receiver (custom B, VU1 entry 0x590, pipeline 0xb1897c) draws the room again with S, T, Q
    // from a texture matrix (VU1 0x3ca..0x3cd): the shadow camera's perspective projection of the
    // vertex. ALPHA 0x89 (Cd x As) multiplies the frame by the target's alpha. Q is the depth
    // clamped at 0, so nothing behind the shadow camera gets a shadow, and a face the light is
    // behind (its plane test against VU1 0x3ce) is left out.
    const char *kFragmentShaderReceiver = R"(#version 450
layout(location = 0) in vec2 uv; // unused: Direct3D 12 links stages by register, see shader_d3d.h
layout(location = 1) in vec3 world;
layout(location = 0) out vec4 colour;
layout(set = 2, binding = 0) uniform sampler2D shadowTex;
layout(set = 3, binding = 0) uniform Shadow
{
    vec4 right, up, at, pos; // the shadow camera's LTM
    vec4 params;             // view window x, y; half a target pixel in clip space x, y
    vec4 eye;                // the main camera's position; w: the face rule (below)
    vec4 centre;             // the caster's centre (VU1 0x3ce; the light, 0x3cf, is pos)
};
void main()
{
    // Custom B leaves a triangle out only when both the caster's centre and the light are behind
    // its front (w 1, the default; 2 takes the other winding as the front). w 0 turns the normal
    // to the viewer and needs the light in front: CAR2 and BIO1 the same, PRBR's shadows on walls
    // facing the caster missing (CWREPLAY_SHADOW_FACE).
    vec3 n = cross(dFdx(world), dFdy(world));
    bool lit;
    if (eye.w < 0.5)
    {
        if (dot(n, eye.xyz - world) < 0.0)
            n = -n;
        lit = dot(n, pos.xyz - world) > 0.0;
    }
    else
    {
        if (dot(n, eye.xyz - world) < 0.0)
            n = -n;
        if (gl_FrontFacing == (eye.w > 1.5))
            n = -n;
        lit = dot(n, pos.xyz - world) > 0.0 || dot(n, centre.xyz - world) > 0.0;
    }
    vec3 d = world - pos.xyz;
    float x = dot(d, right.xyz), y = dot(d, up.xyz), z = dot(d, at.xyz);
    float a = 1.0;
    if (z > 1e-3 && lit)
    {
        // As the vertex shader projects a camera, so the target lines up with what it drew.
        vec2 ndc = vec2(-x / (z * params.x), y / (z * params.y)) + vec2(params.z, -params.w);
        a = texture(shadowTex, vec2(0.5 + 0.5 * ndc.x, 0.5 - 0.5 * ndc.y)).a;
    }
    colour = vec4(0.0, 0.0, 0.0, a);
}
)";

    const char *kFragmentShader = R"(#version 450
layout(location = 0) in vec2 uv;
layout(location = 1) in vec3 world;
layout(location = 2) in vec2 uv2;
layout(location = 3) in float viewDepth;
layout(location = 4) in vec3 normal;
layout(location = 5) in vec4 vcolour;
layout(location = 6) in vec2 envUv;
layout(location = 7) in vec3 vertexLight;
layout(location = 0) out vec4 colour;
layout(set = 2, binding = 0) uniform sampler2D tex;
layout(set = 2, binding = 1) uniform sampler2D lightmap;
layout(set = 3, binding = 0) uniform Material
{
    vec4 materialColour; // RpMaterial colour, 0..1
    vec4 mode;           // x: 1 with a lightmap; y: 1 for blended; z: 1 for a cut-out texture
                         // (2: a room, cut where alpha is 0);
                         // w: the camera's near plane
    vec4 lighting;       // x: 0 unlit, 1 the game's lights, 2 one fixed light (no lights captured);
                         // y: 1 to use the vertex colour (prelit, particles); z, w: the
                         // material's ambient and diffuse surface properties
    vec4 ambient;        // the ambient lights, summed
    vec4 counts;         // x: directional lights, y: point and spot lights; z: 1 or 2 to drop
                         // the faces of one winding (RenderWare's back-face culling, see below)
    vec4 dirDir[4];      // direction the light shines (its frame's at vector)
    vec4 dirCol[4];
    vec4 ptPos[8];       // position, radius
    vec4 ptCol[8];
    vec4 ptDir[8];       // spot: direction, w the cosine of the cone (0 for a point light)
    vec4 fog;            // RenderWare fog (render state 14): rgb colour, w 1 when on
    vec4 fogRange;       // x: the camera's fog plane, y: its far plane
    vec4 env;            // x: MatFX environment map coefficient (0 for none; the map is bound
                         // as the lightmap); y: 1 for RenderWare's lights on a room (lightmap)
};
void main()
{
    if ((counts.z > 0.5 && counts.z < 1.5 && !gl_FrontFacing) || (counts.z > 1.5 && gl_FrontFacing))
        discard;
    if (viewDepth < mode.w)
        discard; // nearer than the game's near plane for this pass: the game clips it
    // env.z 3: the material colour is already in the vertex colour (above), which the GS
    // interpolates and truncates per pixel.
    vec4 t = texture(tex, uv) * (env.z > 2.5 ? vec4(1.0, 1.0, 1.0, materialColour.a) : materialColour);
    float textureAlpha = t.a;
    if (mode.y < 0.5)
    {
        // Opaque: texture alpha is not coverage on Cold Winter's walls (they carry graded
        // alpha for other uses); only cut-out textures (grilles, bars) are alpha tested.
        if (mode.z > 1.5 ? t.a < 0.5 / 255.0 : (mode.z > 0.5 && t.a < 0.25))
            discard;
        t.a = 1.0;
    }
    vec4 vc = lighting.y > 0.5 ? vcolour : vec4(1.0);
    if (env.z > 2.5)
        vc.rgb = lighting.y > 0.5 ? floor(vcolour.rgb * 128.0) / 128.0 : floor(materialColour.rgb * 128.0) / 128.0;
    vec3 rgb;
    // RenderWare's lighting (rpGEOMETRYLIGHT): prelit colour, plus ambient times the material's
    // ambient, plus each light times the material's diffuse; directional lights by the normal;
    // point and spot lights fall off linearly to their radius. Clamped to 1.
    vec3 lit = vec3(1.0);
    if (lighting.x > 0.5 && lighting.x < 1.5)
    {
        vec3 nrm = dot(normal, normal) > 0.01 ? normalize(normal) : normalize(cross(dFdx(world), dFdy(world)));
        vec3 sum = (lighting.y > 0.5 ? vcolour.rgb : vec3(0.0)) + ambient.rgb * lighting.z;
        for (int i = 0; i < int(counts.x); ++i)
            sum += max(dot(nrm, -dirDir[i].xyz), 0.0) * dirCol[i].rgb * lighting.w;
        for (int i = 0; i < int(counts.y); ++i)
        {
            vec3 d = ptPos[i].xyz - world;
            float dist = length(d);
            if (dist >= ptPos[i].w || dist < 1e-4)
                continue;
            vec3 l = d / dist;
            if (ptDir[i].w != 0.0 && dot(-l, ptDir[i].xyz) < ptDir[i].w)
                continue;
            sum += max(dot(nrm, l), 0.0) * (1.0 - dist / ptPos[i].w) * ptCol[i].rgb * lighting.w;
        }
        lit = min(sum, vec3(1.0));
    }
    if (mode.x > 0.0)
    {
        // MatFX dual pass, srcBlend DESTCOLOR, dstBlend ZERO: base times lightmap times
        // mode.x (the scale, see CWREPLAY_LIGHTMAP_SCALE).
        rgb = min(t.rgb * texture(lightmap, uv2).rgb * mode.x, vec3(1.0));
    }
    else if (mode.x < 0.0)
    {
        // The GS's own second pass (custom A, ALPHA_2 0x52): Cd - Cs * Ad, the lightmap
        // subtracted in proportion to the frame buffer alpha the base pass wrote (the base
        // texture's alpha), times -mode.x. (Multiplying the base by the lights made the cell three
        // times too dark; the lights add to it instead, below.)
        // RenderWare's lights reach the room through that second pass: custom A sends its vertex
        // colour as 128 times (1 - the light at the vertex), so a lit vertex subtracts less of
        // the lightmap (BIO2's and FHQ2's VU1 captures, 2026-11-21: the base pass is always 128,
        // the subtract pass dips below 128 in the lamp's colour). Lit per vertex, as the PS2.
        vec3 keep = env.y > 0.5 ? max(vec3(1.0) - vertexLight, vec3(0.0)) : vec3(1.0);
        // Custom A sends the material's colour (x 128/255) as the vertex colour of both passes,
        // so the subtracted lightmap is scaled by it as the base is (PRBR's floor, 185 of 255:
        // the 0.72 to 0.77 measured there). env.w: 1 to apply it.
        vec3 lmColour = env.w > 0.5 ? materialColour.rgb : vec3(1.0);
        rgb = max(t.rgb - texture(lightmap, uv2).rgb * textureAlpha * -mode.x * keep * lmColour, vec3(0.0));
    }
    else if (lighting.x > 1.5)
    {
        // No lights in the capture (before version 4): one fixed light.
        vec3 nrm = dot(normal, normal) > 0.01 ? normalize(normal) : normalize(cross(dFdx(world), dFdy(world)));
        float light = abs(dot(nrm, normalize(vec3(0.3, 0.8, 0.5))));
        rgb = t.rgb * (0.45 + 0.55 * light);
    }
    else if (lighting.x > 0.5)
        rgb = t.rgb * lit;
    else
        rgb = t.rgb * vc.rgb; // unlit: the prelit or particle colour, else white
    // MatFX environment map, added at its coefficient. As re3's PS2-style MatFX: lit like the
    // base and with U mirrored (librw's envMapFlipU); plain additive put the streaks of Kim's
    // Km_EM1 in the wrong places and greyed her suit (PRBR 8.3 against 7.2 without, 6.8 so).
    if (env.x > 0.0)
        rgb += texture(lightmap, vec2(1.0 - envUv.x, envUv.y)).rgb * env.x * lit;
    if (fog.w > 0.5 && fogRange.y > fogRange.x)
    {
        // Linear from the camera's fog plane (none) to its far plane (all fog colour).
        float f = clamp((viewDepth - fogRange.x) / (fogRange.y - fogRange.x), 0.0, 1.0);
        rgb = mix(rgb, fog.rgb, f);
    }
    // The GS modulates texture by vertex colour in integers and drops the fraction; for additive
    // particles that adds up where many faint sprites overlap (PRBR's window: SoftGlow and
    // SpriteLightGeneric, frame 4290 6.44 to 6.04). env.z: 1 to truncate to 8 bits as the GS,
    // 2 to truncate the blend alpha as well (WIN1's smoke, 3.8 to 2.9).
    float outAlpha = t.a * vc.a;
    if (env.z > 0.5)
        rgb = floor(rgb * 255.0) / 255.0;
    if (env.z > 1.5)
    {
        // Alpha blended: the GS's blend alpha is (texture alpha x vertex alpha) >> 7, both on its
        // 0..128 scale (RenderWare's vertex alpha halved), so faint smoke loses most of its alpha.
        float ta = floor(t.a * 128.0 + 0.5), va = floor(vc.a * 255.0 * 0.5);
        outAlpha = floor(ta * va / 128.0) / 128.0;
    }
    colour = vec4(rgb, outAlpha);
}
)";

    struct Options
    {
        std::string disc, level = "LEVELS/PS2/PRBR.DFF", capture, offscreen;
        long frame = -1;
        std::string frames; // --frames all | a,b,c (offscreen, several frames)
        bool follow = false; // --follow: keep reading a capture the game is writing (R5)
        // --runs: the capture holds runs of consecutive frames (coldwinter --capture-run); a frame
        // the next game frame follows is drawn only as the post pass's history, and the last of
        // each run is primed from the first and saved (docs/NATIVE_PORT.md, "Runs").
        bool runs = false;
        std::string live;    // --live [NAME]: draw the running game from its shared memory ring (R5)
        std::string between; // --interpolate A,B,T: offscreen, frame A moved T of the way to B
        int scale = 2;
        std::string gpu; // --gpu vulkan|direct3d12, else CWREPLAY_GPU; either falls back to the other
    };

    // Errors end the viewer's loop, not the process: inside the game (cw-native.dll) an exit
    // would end the game too.
    [[noreturn]] void fail(const std::string &message)
    {
        throw std::runtime_error(message);
    }

    // The shader bytes the GPU device takes: SPIR-V for Vulkan, DXBC for Direct3D 12 (set with the
    // device, below).
    SDL_GPUShaderFormat g_shaderFormat = SDL_GPU_SHADERFORMAT_SPIRV;

    std::vector<uint8_t> shaderBytes(shaderc_compiler_t compiler, const char *source, shaderc_shader_kind kind, const char *name)
    {
        shaderc_compilation_result_t r =
            shaderc_compile_into_spv(compiler, source, std::strlen(source), kind, name, "main", nullptr);
        if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success)
            fail(std::string("shader ") + name + ": " + shaderc_result_get_error_message(r));
        const auto *bytes = reinterpret_cast<const uint8_t *>(shaderc_result_get_bytes(r));
        std::vector<uint8_t> out(bytes, bytes + shaderc_result_get_length(r));
        shaderc_result_release(r);
#ifdef CW_D3D12
        if (g_shaderFormat == SDL_GPU_SHADERFORMAT_DXBC)
        {
            std::string error;
            out = cw::replay::spirvToDxbc(out, kind == shaderc_glsl_vertex_shader, name, error);
            if (out.empty())
                fail(std::string("shader ") + name + ": " + error);
        }
#endif
        return out;
    }

    struct Vertex
    {
        float x, y, z, u, v, u2, v2, nx, ny, nz;
        float r = 1, g = 1, b = 1, a = 1; // prelit or particle colour
    };

    // The fragment shader's Material block (std140: vec4s).
    struct FragmentUniforms
    {
        float colour[4];
        float mode[4];
        float lighting[4];
        float ambient[4];
        float counts[4];
        float dirDir[4][4], dirCol[4][4];
        float ptPos[8][4], ptCol[8][4], ptDir[8][4];
        float fog[4];
        float fogRange[4];
        float env[4];
        float uvx[4], uvy[4]; // the vertex stage's MatFX UV transform (record 20)
    };

    // One disc geometry on the GPU: its vertices expanded per triangle, grouped by material.
    struct GpuGeometry
    {
        uint32_t first = 0, total = 0;
        bool skinned = false;
        std::vector<uint16_t> source; // skinned: the geometry vertex behind each expanded vertex
        struct Range
        {
            uint32_t first, count;
            SDL_GPUTexture *texture;
            SDL_GPUTexture *lightmap; // nullptr without
            float colour[4];
            bool blend;
            bool cutout; // at least 5% of the texels have alpha 0
            float surface[3]; // ambient, specular, diffuse
            uint16_t material; // index in the geometry, for the captured material colours
            SDL_GPUTexture *envMap = nullptr; // MatFX environment map, nullptr without
            float envCoefficient = 0.f;
            SDL_GPUTexture *additiveDual = nullptr; // an additive MatFX dual pass, nullptr without
        };
        bool lit = false;    // rpGEOMETRYLIGHT
        bool prelit = false; // per-vertex prelit colours
        std::vector<Range> ranges;
    };

    struct DrawUniforms
    {
        float model[16];
        float right[4], up[4], at[4], pos[4];
        float params[4];
        float extra[4];
    };

    // The GS samples a pixel at its whole coordinate, the GPU at its centre, so the native picture
    // sat half a game pixel up and left of the game's (CAR2 and BIO1 matched best moved by exactly
    // that). Both layers move by half a game pixel; CWREPLAY_NO_HALF_PIXEL turns it off.
    const bool kHalfPixel = std::getenv("CWREPLAY_NO_HALF_PIXEL") == nullptr;
    // Particles keep the GS's integer colour, and blended ones its integer alpha (see the fragment
    // shader); CWREPLAY_NO_TRUNC turns both off. Additive atomics do not: truncating them took BIO1 from 2.5 to 2.7.
    const bool gsTruncate = std::getenv("CWREPLAY_NO_TRUNC") == nullptr;
    const float pixelCentre = kHalfPixel ? 0.5f : 0.f;
    float halfPixel(int size) { return kHalfPixel && size > 0 ? 1.f / static_cast<float>(size) : 0.f; }

    void writeBmp(const std::string &path, int w, int h, const std::vector<uint8_t> &rgba)
    {
        std::ofstream out(path, std::ios::binary);
        const uint32_t size = 54u + static_cast<uint32_t>(w * h * 4);
        uint8_t header[54] = {'B', 'M'};
        auto put32 = [&](int at, uint32_t v) { std::memcpy(header + at, &v, 4); };
        put32(2, size);
        put32(10, 54);
        put32(14, 40);
        put32(18, static_cast<uint32_t>(w));
        put32(22, static_cast<uint32_t>(-h)); // top-down
        header[26] = 1;
        header[28] = 32;
        out.write(reinterpret_cast<const char *>(header), 54);
        std::vector<uint8_t> bgra(rgba.size());
        for (size_t i = 0; i + 3 < rgba.size(); i += 4)
        {
            bgra[i] = rgba[i + 2];
            bgra[i + 1] = rgba[i + 1];
            bgra[i + 2] = rgba[i];
            bgra[i + 3] = 255;
        }
        out.write(reinterpret_cast<const char *>(bgra.data()), static_cast<std::streamsize>(bgra.size()));
    }
}

int cwreplayRun(int argc, char **argv, const cw::replay::Embed *embed)
{
    Options o;
    auto stopping = [embed] { return embed && embed->stop && embed->stop->load(); };
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto value = [&]() -> std::string
        {
            if (i + 1 >= argc)
                fail("missing value for " + a);
            return argv[++i];
        };
        if (a == "--disc")
            o.disc = value();
        else if (a == "--level")
            o.level = value();
        else if (a == "--capture")
            o.capture = value();
        else if (a == "--frames")
            o.frames = value();
        else if (a == "--follow")
            o.follow = true;
        else if (a == "--runs")
            o.runs = true;
        else if (a == "--interpolate")
            o.between = value();
        else if (a == "--live")
            o.live = (i + 1 < argc && argv[i + 1][0] != '-') ? argv[++i] : cw::ring::kDefaultName;
        else if (a == "--frame")
            o.frame = std::stol(value());
        else if (a == "--offscreen")
            o.offscreen = value();
        else if (a == "--scale")
            o.scale = std::max(1, std::stoi(value()));
        else if (a == "--gpu")
            o.gpu = value();
        else
            fail("unknown option " + a);
    }
    if (o.gpu.empty())
        if (const char *g = std::getenv("CWREPLAY_GPU"))
            o.gpu = g;
    if (!o.gpu.empty() && o.gpu != "vulkan" && o.gpu != "direct3d12")
        fail("--gpu: vulkan or direct3d12, not " + o.gpu);
    if (embed)
    {
        // Inside the game: live, and the level files come from the game as it opens them.
        if (o.live.empty())
            o.live = cw::ring::kDefaultName;
        o.level.clear();
    }
    if (o.disc.empty() || (o.capture.empty() && o.live.empty()))
        fail("usage: cwreplay --disc ISO (--capture FILE | --live [NAME]) [--level PATH] [--frame N] "
             "[--offscreen OUT.bmp] [--scale S] [--gpu vulkan|direct3d12]");

    // ---- data
    std::string error;
    auto disc = cw::disc::mount(o.disc, &error);
    if (!disc)
        fail("disc: " + error);
    // Level files (the level, weapons, the front end): one entry each, never moved once loaded,
    // so geometries and textures can be pointed at. --level a,b,c loads them at start; live, each
    // .DFF the game opens arrives as a record 13 and is loaded then (R5).
    std::deque<cw::asset::Level> levels;
    std::map<std::string, const cw::asset::Texture *> textures; // lower-case name, first file wins
    std::multimap<std::string, const cw::asset::Texture *> texturesAll; // every file's, same names too
    std::set<std::string> loadedFiles;
    size_t levelGeometries = 0;
    auto loadFile = [&](const std::string &path) -> bool
    {
        std::string key = path;
        for (char &c : key)
            c = c == '/' ? '\\' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (const size_t semi = key.find(';'); semi != std::string::npos)
            key.resize(semi);
        if (const size_t colon = key.find(':'); colon != std::string::npos)
            key.erase(0, colon + 1);
        while (!key.empty() && key[0] == '\\')
            key.erase(0, 1);
        if (!loadedFiles.insert(key).second)
            return false;
        const auto file = cw::disc::readFile(*disc, key);
        if (!file)
            return false;
        levels.push_back(cw::asset::loadLevel(*file));
        levelGeometries += levels.back().geometries.size();
        for (const auto &[name, t] : levels.back().textures)
            textures.emplace(name, &t);
        for (const auto &[name, t] : levels.back().textures)
            texturesAll.emplace(name, &t);
        std::printf("loaded %s: %zu geometries, %zu textures\n", key.c_str(), levels.back().geometries.size(),
                    levels.back().textures.size());
        return true;
    };
    {
        std::string part;
        for (char c : o.level + ",")
        {
            if (c != ',')
            {
                part.push_back(c);
                continue;
            }
            if (!part.empty() && !loadFile(part) && !loadedFiles.count(part))
                fail("no " + part + " on the disc");
            part.clear();
        }
    }
    cw::asset::Capture capture;
    // An atomic drawing the geometry at `address` (its world matrix and bounding sphere), to tell
    // apart disc copies that differ only in place; nullptr if none in the frames held.
    auto atomicUsing = [&](uint32_t address) -> const cw::asset::CaptureAtomic *
    {
        for (auto f = capture.frames.rbegin(); f != capture.frames.rend(); ++f)
            for (const auto &a : f->atomics)
                if (a.geometry == address && a.sphere[3] > 0.f)
                    return &a;
        return nullptr;
    };
    // waiting (if given): set, and nullptr returned, when several disc copies fit and no atomic in
    // the frames held draws the geometry yet, so there is nothing to tell the copies apart by.
    auto matchAny = [&](const cw::asset::CaptureGeometry &g, bool *waiting = nullptr) -> const cw::asset::Geometry *
    {
        std::vector<const cw::asset::Geometry *> same;
        for (const auto &l : levels)
            for (const cw::asset::Geometry *d : cw::asset::matches(l, g))
                same.push_back(d);
        if (same.size() > 1)
            if (const cw::asset::CaptureAtomic *a = atomicUsing(g.address))
            {
                // The copy whose box centre, placed by the atomic's matrix, is nearest the
                // atomic's world sphere, among those whose bounding radius is the sphere's
                // (RenderWare keeps the geometry's radius unscaled: the in-game menus' arrows,
                // scale 0.0017, still have radius 21.3).
                const cw::asset::Geometry *best = nullptr;
                float bestD = 0.f;
                bool bestRadius = false;
                for (const cw::asset::Geometry *d : same)
                {
                    if (d->positions.empty())
                        continue;
                    float lo[3] = {d->positions[0], d->positions[1], d->positions[2]}, hi[3] = {lo[0], lo[1], lo[2]};
                    for (size_t i = 0; i + 2 < d->positions.size(); i += 3)
                        for (int k = 0; k < 3; ++k)
                        {
                            lo[k] = std::min(lo[k], d->positions[i + k]);
                            hi[k] = std::max(hi[k], d->positions[i + k]);
                        }
                    const float c[3] = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
                    float r2 = 0.f;
                    for (size_t i = 0; i + 2 < d->positions.size(); i += 3)
                    {
                        const float dx = d->positions[i] - c[0], dy = d->positions[i + 1] - c[1], dz = d->positions[i + 2] - c[2];
                        r2 = std::max(r2, dx * dx + dy * dy + dz * dz);
                    }
                    const bool radius = std::fabs(std::sqrt(r2) - a->sphere[3]) <= 0.05f * a->sphere[3] + 0.5f;
                    if (best && bestRadius && !radius)
                        continue;
                    float dist = 0.f;
                    for (int k = 0; k < 3; ++k)
                    {
                        const float w = c[0] * a->ltm[k] + c[1] * a->ltm[4 + k] + c[2] * a->ltm[8 + k] + a->ltm[12 + k];
                        dist += (w - a->sphere[k]) * (w - a->sphere[k]);
                    }
                    if (std::getenv("CWREPLAY_DEBUG"))
                        std::fprintf(stderr, "[match] geometry %08x: %s candidate centre (%.1f %.1f %.1f) radius %.2f (sphere %.2f) distance %.3f\n",
                                     g.address, d->asset.c_str(), c[0], c[1], c[2], std::sqrt(r2), a->sphere[3], std::sqrt(dist));
                    if (!best || (radius && !bestRadius) || dist < bestD)
                    {
                        best = d;
                        bestD = dist;
                        bestRadius = radius;
                    }
                }
                if (best)
                    return best;
            }
            else if (waiting)
            {
                *waiting = true;
                return nullptr;
            }
        if (!same.empty())
            return same.front();
        for (const auto &l : levels)
            if (const cw::asset::Geometry *d = cw::asset::match(l, g))
                return d;
        for (const auto &l : levels)
            if (const cw::asset::Geometry *d = cw::asset::matchByCounts(l, g))
                return d;
        return nullptr;
    };
    // --follow: the game is still writing the capture; wait for it and keep reading (R5).
    cw::asset::CaptureReader reader;
    // --live: the game's shared memory ring (src/cwasset/scene_ring.h). Assets are read as they
    // come; of the frames only the newest two are kept, the pair the view interpolates between.
    cw::ring::Mapping ringMapping;
    std::unique_ptr<cw::ring::Reader> ring;
    struct LiveFrame
    {
        uint64_t sequence, micros;
        Uint64 arrivedNs;
    };
    std::vector<LiveFrame> liveFrames; // parallel to capture.frames in live mode
    uint64_t liveReceived = 0;
    auto pollLive = [&]() -> bool
    {
        const std::vector<uint8_t> assets = ring->newAssets();
        if (!assets.empty())
            reader.feed(assets.data(), assets.size(), capture);
        std::vector<uint8_t> bytes;
        uint64_t frame = 0, sequence = 0, micros = 0;
        if (!ring->newestFrame(bytes, frame, sequence, micros))
            return false;
        const size_t before = capture.frames.size();
        reader.feed(bytes.data(), bytes.size(), capture);
        if (capture.frames.size() == before)
            return false; // a frame without a camera update (loading)
        ++liveReceived;
        liveFrames.push_back({sequence, micros, SDL_GetTicksNS()});
        while (capture.frames.size() > 2)
            capture.frames.erase(capture.frames.begin());
        while (liveFrames.size() > capture.frames.size())
            liveFrames.erase(liveFrames.begin());
        return true;
    };
    if (!o.live.empty())
    {
        for (int tries = 0; !ringMapping.open(o.live); ++tries)
        {
            if (tries == 0)
                std::printf("waiting for the game's ring %s (coldwinter --scene-ring)\n", o.live.c_str());
            if (tries > 1200 || stopping())
                fail("no ring " + o.live);
            SDL_Delay(500);
        }
        ring = std::make_unique<cw::ring::Reader>(ringMapping.header());
        for (int tries = 0; capture.frames.empty(); ++tries)
        {
            if (tries > 120000 || stopping())
                fail("the ring has no frames");
            if (!pollLive())
                SDL_Delay(5);
        }
    }
    else
    {
        for (int tries = 0;; ++tries)
        {
            if (reader.open(o.capture, &error))
                break;
            if (!o.follow || tries > 600)
                fail(error);
            SDL_Delay(500);
        }
        reader.poll(capture);
        for (int tries = 0; o.follow && capture.frames.size() < 2 && tries < 1200; ++tries)
        {
            SDL_Delay(250);
            reader.poll(capture);
        }
    }
    if (capture.frames.empty())
        fail("the capture has no frames");
    for (const std::string &path : capture.files)
        loadFile(path);
    size_t filesSeen = capture.files.size();
    std::printf("levels: %zu files, %zu geometries, %zu textures; capture: %zu frames, %zu geometries\n",
                levels.size(), levelGeometries, textures.size(), capture.frames.size(), capture.geometries.size());

    size_t current = 0;
    if (o.frame >= 0)
    {
        for (size_t i = 0; i < capture.frames.size(); ++i)
            if (capture.frames[i].frame <= static_cast<uint64_t>(o.frame))
                current = i;
    }

    // ---- GPU
    // SDL's GPU API needs the video subsystem even without a window (offscreen).
    if (!SDL_Init(SDL_INIT_VIDEO))
        fail(std::string("SDL_Init: ") + SDL_GetError());
    const int width = 640 * o.scale, height = 448 * o.scale;
    SDL_Window *window = nullptr;
    if (embed)
    {
        // The child window cw-native.dll made over the game's window.
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER, embed->window);
        window = SDL_CreateWindowWithProperties(props);
        SDL_DestroyProperties(props);
    }
    else if (o.offscreen.empty())
        window = SDL_CreateWindow("cwreplay", width, height, 0);
    if ((embed || o.offscreen.empty()) && !window)
        fail(std::string("window: ") + SDL_GetError());
    // Vulkan by name, as tested; Direct3D 12 when no Vulkan device starts or it can't claim the
    // window (no Vulkan driver, a broken one). --gpu or CWREPLAY_GPU puts one first; the other is
    // still tried after it. Direct3D 12 needs the build's SPIRV-Cross and d3dcompiler_47.dll.
    std::vector<std::string> drivers = {"vulkan", "direct3d12"};
    if (o.gpu == "direct3d12")
        std::swap(drivers[0], drivers[1]);
    SDL_GPUDevice *device = nullptr;
    std::string failures;
    for (const std::string &driver : drivers)
    {
        const bool d3d = driver == "direct3d12";
#ifdef CW_D3D12
        if (d3d && !cw::replay::d3dShaderCompilerAvailable())
        {
            failures += "; direct3d12: d3dcompiler_47.dll not found";
            continue;
        }
#else
        if (d3d)
            continue;
#endif
        const SDL_GPUShaderFormat format = d3d ? SDL_GPU_SHADERFORMAT_DXBC : SDL_GPU_SHADERFORMAT_SPIRV;
        device = SDL_CreateGPUDevice(format, false, driver.c_str());
        if (device && window && !SDL_ClaimWindowForGPUDevice(device, window))
        {
            failures += "; " + driver + " window: " + SDL_GetError();
            SDL_DestroyGPUDevice(device);
            device = nullptr;
            continue;
        }
        if (device)
        {
            g_shaderFormat = format;
            break;
        }
        failures += "; " + driver + ": " + SDL_GetError();
    }
    if (!device)
        fail("no GPU device" + failures);
    {
        const std::string line = std::string("gpu: ") + SDL_GetGPUDeviceDriver(device) +
                                 (failures.empty() ? "" : " (" + failures.substr(2) + ")");
        std::printf("%s\n", line.c_str());
        if (embed && embed->log)
            embed->log(embed->context, line.c_str());
    }
    const SDL_GPUTextureFormat colourFormat =
        window ? SDL_GetGPUSwapchainTextureFormat(device, window) : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;

    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    const auto vs = shaderBytes(compiler, kVertexShader, shaderc_glsl_vertex_shader, "cwreplay.vert");
    const auto fs = shaderBytes(compiler, kFragmentShader, shaderc_glsl_fragment_shader, "cwreplay.frag");
    shaderc_compiler_release(compiler);
    SDL_GPUShaderCreateInfo vsi{};
    vsi.code_size = vs.size();
    vsi.code = vs.data();
    vsi.entrypoint = "main";
    vsi.format = g_shaderFormat;
    vsi.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    vsi.num_uniform_buffers = 2;
    SDL_GPUShaderCreateInfo fsi = vsi;
    fsi.code_size = fs.size();
    fsi.code = fs.data();
    fsi.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    fsi.num_uniform_buffers = 1;
    fsi.num_samplers = 2;
    SDL_GPUShader *vshader = SDL_CreateGPUShader(device, &vsi);
    SDL_GPUShader *fshader = SDL_CreateGPUShader(device, &fsi);
    if (!vshader || !fshader)
        fail(std::string("shaders: ") + SDL_GetError());

    SDL_GPUVertexBufferDescription vbd{};
    vbd.slot = 0;
    vbd.pitch = sizeof(Vertex);
    vbd.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    SDL_GPUVertexAttribute attrs[5]{};
    attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 0};
    attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 12};
    attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 20};
    attrs[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 28};
    attrs[4] = {4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 40};
    SDL_GPUColorTargetDescription ctd{};
    ctd.format = colourFormat;
    SDL_GPUGraphicsPipelineCreateInfo pci{};
    pci.vertex_shader = vshader;
    pci.fragment_shader = fshader;
    pci.vertex_input_state.vertex_buffer_descriptions = &vbd;
    pci.vertex_input_state.num_vertex_buffers = 1;
    pci.vertex_input_state.vertex_attributes = attrs;
    pci.vertex_input_state.num_vertex_attributes = 5;
    pci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    pci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    pci.depth_stencil_state.enable_depth_test = true;
    pci.depth_stencil_state.enable_depth_write = true;
    pci.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS;
    pci.target_info.color_target_descriptions = &ctd;
    pci.target_info.num_color_targets = 1;
    pci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    pci.target_info.has_depth_stencil_target = true;
    SDL_GPUGraphicsPipeline *pipeline = SDL_CreateGPUGraphicsPipeline(device, &pci);
    // Opaque draws the game makes without writing depth (render state 8 off: the sky dome, which
    // otherwise hides CAR2's buildings behind it) or without testing it (state 6 off).
    SDL_GPUGraphicsPipelineCreateInfo pciNoWrite = pci;
    pciNoWrite.depth_stencil_state.enable_depth_write = false;
    SDL_GPUGraphicsPipeline *pipelineNoWrite = SDL_CreateGPUGraphicsPipeline(device, &pciNoWrite);
    SDL_GPUGraphicsPipelineCreateInfo pciNoTest = pciNoWrite;
    pciNoTest.depth_stencil_state.enable_depth_test = false;
    SDL_GPUGraphicsPipeline *pipelineNoTest = SDL_CreateGPUGraphicsPipeline(device, &pciNoTest);
    // Blended materials: source alpha over, depth tested but not written, after the opaque ones.
    SDL_GPUColorTargetDescription ctdBlend = ctd;
    ctdBlend.blend_state.enable_blend = true;
    ctdBlend.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    ctdBlend.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    ctdBlend.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
    ctdBlend.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ctdBlend.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    ctdBlend.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    SDL_GPUGraphicsPipelineCreateInfo pciBlend = pci;
    pciBlend.target_info.color_target_descriptions = &ctdBlend;
    pciBlend.depth_stencil_state.enable_depth_write = false;
    SDL_GPUGraphicsPipeline *pipelineBlend = SDL_CreateGPUGraphicsPipeline(device, &pciBlend);
    // Additive (the game's rwBLENDONE / rwBLENDONE: moon beams, glows, particles, WIN2's dirty
    // glass). Sky2 sets the GS's Cs + Cd with FIX 0x80, so the source alpha plays no part: scaled
    // by it, WIN2's windows and BIO1's glows came out at half strength (WIN2 8.2 to 3.3).
    // CWREPLAY_ADD_ALPHA=1 keeps the old alpha-scaled add for comparison.
    static const bool addAlpha = std::getenv("CWREPLAY_ADD_ALPHA") != nullptr;
    SDL_GPUColorTargetDescription ctdAdd = ctdBlend;
    ctdAdd.blend_state.src_color_blendfactor = addAlpha ? SDL_GPU_BLENDFACTOR_SRC_ALPHA : SDL_GPU_BLENDFACTOR_ONE;
    ctdAdd.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    SDL_GPUGraphicsPipelineCreateInfo pciAdd = pciBlend;
    pciAdd.target_info.color_target_descriptions = &ctdAdd;
    SDL_GPUGraphicsPipeline *pipelineAdd = SDL_CreateGPUGraphicsPipeline(device, &pciAdd);
    // Subtractive (the GS's Cd - Cs, FIX 0x80): BIO1's blood decals are cyan textures taken off
    // the frame.
    SDL_GPUColorTargetDescription ctdSub = ctdBlend;
    ctdSub.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ctdSub.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ctdSub.blend_state.color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
    SDL_GPUGraphicsPipelineCreateInfo pciSub = pciBlend;
    pciSub.target_info.color_target_descriptions = &ctdSub;
    SDL_GPUGraphicsPipeline *pipelineSub = SDL_CreateGPUGraphicsPipeline(device, &pciSub);
    if (!pipeline || !pipelineBlend || !pipelineAdd || !pipelineSub)
        fail(std::string("pipeline: ") + SDL_GetError());

    // 2D pipelines: no depth test, alpha blend / additive / opaque as the game set them.
    shaderc_compiler_t compiler2D = shaderc_compiler_initialize();
    const auto vs2 = shaderBytes(compiler2D, kVertexShader2D, shaderc_glsl_vertex_shader, "cwreplay2d.vert");
    const auto fs2 = shaderBytes(compiler2D, kFragmentShader2D, shaderc_glsl_fragment_shader, "cwreplay2d.frag");
    const auto vs2z = shaderBytes(compiler2D, kVertexShader2DZ, shaderc_glsl_vertex_shader, "cwreplay2dz.vert");
    shaderc_compiler_release(compiler2D);
    SDL_GPUShaderCreateInfo vsi2 = vsi;
    vsi2.code_size = vs2.size();
    vsi2.code = vs2.data();
    vsi2.num_uniform_buffers = 0;
    SDL_GPUShaderCreateInfo fsi2 = fsi;
    fsi2.code_size = fs2.size();
    fsi2.code = fs2.data();
    fsi2.num_samplers = 1;
    fsi2.num_uniform_buffers = 0;
    SDL_GPUShader *vshader2 = SDL_CreateGPUShader(device, &vsi2);
    SDL_GPUShader *fshader2 = SDL_CreateGPUShader(device, &fsi2);
    SDL_GPUShaderCreateInfo vsi2z = vsi2;
    vsi2z.code_size = vs2z.size();
    vsi2z.code = vs2z.data();
    SDL_GPUShader *vshader2z = SDL_CreateGPUShader(device, &vsi2z);
    SDL_GPUVertexBufferDescription vbd2{};
    vbd2.pitch = 8 * sizeof(float);
    vbd2.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    SDL_GPUVertexAttribute attrs2[3]{};
    attrs2[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 0};
    attrs2[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 8};
    attrs2[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 16};
    // prepare2D's vertices carry the game's z as a ninth float (kFloats2D); the game window's
    // overlay quad has eight.
    SDL_GPUVertexBufferDescription vbd2z = vbd2;
    vbd2z.pitch = kFloats2D * sizeof(float);
    SDL_GPUVertexAttribute attrs2z[4]{attrs2[0], attrs2[1], attrs2[2], {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, 32}};
    auto make2D = [&](const SDL_GPUColorTargetDescription &target, bool withZ = true, bool zTest = false,
                      bool zWrite = false)
    {
        SDL_GPUGraphicsPipelineCreateInfo p = pci;
        p.vertex_shader = withZ ? vshader2z : vshader2;
        p.fragment_shader = fshader2;
        p.vertex_input_state.vertex_buffer_descriptions = withZ ? &vbd2z : &vbd2;
        p.vertex_input_state.vertex_attributes = withZ ? attrs2z : attrs2;
        p.vertex_input_state.num_vertex_attributes = withZ ? 4 : 3;
        p.depth_stencil_state.enable_depth_test = zTest || zWrite;
        p.depth_stencil_state.enable_depth_write = zWrite;
        p.depth_stencil_state.compare_op = zTest ? SDL_GPU_COMPAREOP_LESS_OR_EQUAL : SDL_GPU_COMPAREOP_ALWAYS;
        p.target_info.color_target_descriptions = &target;
        return SDL_CreateGPUGraphicsPipeline(device, &p);
    };
    SDL_GPUGraphicsPipeline *pipeline2DBlend = make2D(ctdBlend);
    // The same add without alpha: WIN2's last full-screen quad (colour 0, 10, 10 at alpha 128)
    // lifts the frame by 10, not 5.
    SDL_GPUGraphicsPipeline *pipeline2DAdd = make2D(ctdAdd);
    SDL_GPUGraphicsPipeline *pipeline2DOpaque = make2D(ctd);
    // The game window's overlays (Embed::overlay) come with their colour premultiplied by alpha.
    SDL_GPUColorTargetDescription ctdPremul = ctdBlend;
    ctdPremul.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    SDL_GPUGraphicsPipeline *pipeline2DPremul = make2D(ctdPremul, false);
    // The GS subtracts with FIX 0x80 whatever the source alpha, so the 2D colour goes in whole.
    SDL_GPUColorTargetDescription ctdSub2D = ctd;
    ctdSub2D.blend_state.enable_blend = true;
    ctdSub2D.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ctdSub2D.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ctdSub2D.blend_state.color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
    ctdSub2D.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
    ctdSub2D.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ctdSub2D.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    SDL_GPUGraphicsPipeline *pipeline2DSub = make2D(ctdSub2D);
    // The 2D layer with its own depth buffer (docs/NATIVE_PORT.md, "WIN3 and the HUD bars"): by
    // mode (0 opaque, 1 alpha, 2 additive, 3 subtractive, 4 depth only), z test, z write.
    SDL_GPUColorTargetDescription ctdDepthOnly = ctd;
    ctdDepthOnly.blend_state.enable_color_write_mask = true;
    ctdDepthOnly.blend_state.color_write_mask = 0;
    const SDL_GPUColorTargetDescription *modeTargets[5] = {&ctd, &ctdBlend, &ctdAdd, &ctdSub2D, &ctdDepthOnly};
    SDL_GPUGraphicsPipeline *pipeline2DZ[5][2][2] = {};
    for (int m = 0; m < 5; ++m)
        for (int t = 0; t < 2; ++t)
            for (int zw = 0; zw < 2; ++zw)
                if (!(pipeline2DZ[m][t][zw] = make2D(*modeTargets[m], true, t != 0, zw != 0)))
                    fail(std::string("2D depth pipeline: ") + SDL_GetError());
    if (!vshader2 || !fshader2 || !pipeline2DBlend || !pipeline2DAdd || !pipeline2DOpaque || !pipeline2DPremul)
        fail(std::string("2D pipeline: ") + SDL_GetError());

    SDL_GPUSamplerCreateInfo sci{};
    sci.min_filter = SDL_GPU_FILTER_LINEAR;
    sci.mag_filter = SDL_GPU_FILTER_LINEAR;
    sci.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sci.address_mode_u = sci.address_mode_v = sci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    SDL_GPUSampler *sampler = SDL_CreateGPUSampler(device, &sci);
    // Loading and briefing pictures are tiles side by side: repeat sampling bled each tile's far
    // edge into its near one, a faint seam every 256 pixels.
    sci.address_mode_u = sci.address_mode_v = sci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    SDL_GPUSampler *samplerClamp = SDL_CreateGPUSampler(device, &sci);

    // ---- shadows: casters into 128x128 targets, the game's blur, receivers over the frame
    const SDL_GPUTextureFormat shadowFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUGraphicsPipeline *pipelineCaster = nullptr, *pipelineShadowCopy = nullptr, *pipelineReceiver = nullptr;
    {
        shaderc_compiler_t c = shaderc_compiler_initialize();
        const auto fsCaster = shaderBytes(c, kFragmentShaderCaster, shaderc_glsl_fragment_shader, "caster.frag");
        const auto fsReceiver = shaderBytes(c, kFragmentShaderReceiver, shaderc_glsl_fragment_shader, "receiver.frag");
        shaderc_compiler_release(c);
        SDL_GPUShaderCreateInfo ci = fsi;
        ci.code_size = fsCaster.size();
        ci.code = fsCaster.data();
        ci.num_samplers = 0;
        SDL_GPUShader *casterShader = SDL_CreateGPUShader(device, &ci);
        ci.code_size = fsReceiver.size();
        ci.code = fsReceiver.data();
        ci.num_samplers = 1;
        SDL_GPUShader *receiverShader = SDL_CreateGPUShader(device, &ci);
        if (!casterShader || !receiverShader)
            fail(std::string("shadow shaders: ") + SDL_GetError());
        // Casters: the GS blends the colour (SRCALPHA, INVSRCALPHA) and writes the source alpha.
        SDL_GPUColorTargetDescription casterTarget{};
        casterTarget.format = shadowFormat;
        casterTarget.blend_state.enable_blend = true;
        casterTarget.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        casterTarget.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        casterTarget.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        casterTarget.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        casterTarget.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        casterTarget.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo p = pci;
        p.fragment_shader = casterShader;
        p.target_info.color_target_descriptions = &casterTarget;
        p.target_info.has_depth_stencil_target = false;
        p.depth_stencil_state.enable_depth_test = false;
        p.depth_stencil_state.enable_depth_write = false;
        pipelineCaster = SDL_CreateGPUGraphicsPipeline(device, &p);
        // The blur: the target copied onto itself (the 2D shaders, opaque).
        SDL_GPUColorTargetDescription copyTarget{};
        copyTarget.format = shadowFormat;
        SDL_GPUGraphicsPipelineCreateInfo pc = p;
        pc.vertex_shader = vshader2;
        pc.fragment_shader = fshader2;
        pc.vertex_input_state.vertex_buffer_descriptions = &vbd2;
        pc.vertex_input_state.vertex_attributes = attrs2;
        pc.vertex_input_state.num_vertex_attributes = 3;
        pc.target_info.color_target_descriptions = &copyTarget;
        pipelineShadowCopy = SDL_CreateGPUGraphicsPipeline(device, &pc);
        // Receivers: the frame times the source alpha, depth tested against the room they redraw.
        SDL_GPUColorTargetDescription receiverTarget = ctd;
        receiverTarget.blend_state.enable_blend = true;
        receiverTarget.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        receiverTarget.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        receiverTarget.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        receiverTarget.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        receiverTarget.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        receiverTarget.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo pr = pci;
        pr.fragment_shader = receiverShader;
        pr.target_info.color_target_descriptions = &receiverTarget;
        pr.depth_stencil_state.enable_depth_write = false;
        pr.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        pipelineReceiver = SDL_CreateGPUGraphicsPipeline(device, &pr);
        if (!pipelineCaster || !pipelineShadowCopy || !pipelineReceiver)
            fail(std::string("shadow pipelines: ") + SDL_GetError());
    }
    std::vector<SDL_GPUTexture *> shadowPool; // one per shadow pass of a frame, reused
    SDL_GPUTexture *shadowScratch = nullptr;   // the blur's source
    SDL_GPUBuffer *shadowQuad = nullptr;       // the blur's quad
    auto shadowTexture = [&](size_t index) -> SDL_GPUTexture *
    {
        SDL_GPUTextureCreateInfo tci{};
        tci.type = SDL_GPU_TEXTURETYPE_2D;
        tci.format = shadowFormat;
        tci.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        tci.width = tci.height = 128;
        tci.layer_count_or_depth = 1;
        tci.num_levels = 1;
        if (!shadowScratch)
            shadowScratch = SDL_CreateGPUTexture(device, &tci);
        while (shadowPool.size() <= index)
            shadowPool.push_back(SDL_CreateGPUTexture(device, &tci));
        return shadowPool[index];
    };
    struct ShadowUniforms
    {
        float right[4], up[4], at[4], pos[4];
        float params[4];
        float eye[4];
        float centre[4];
    };

    // ---- upload: every geometry the capture links to, and every texture they use
    std::vector<Vertex> vertices;
    std::map<const cw::asset::Geometry *, GpuGeometry> gpuGeometry;
    std::map<std::string, SDL_GPUTexture *> gpuTextures;
    // A cut-out texture: at least 5% of its texels fully transparent (grilles, bars, leaves).
    std::map<std::string, bool> cutouts;
    auto isCutout = [&](const std::string &key)
    {
        if (auto it = cutouts.find(key); it != cutouts.end())
            return it->second;
        bool result = false;
        if (const auto lt = textures.find(key); lt != textures.end())
        {
            size_t zero = 0;
            const size_t n = lt->second->rgba.size() / 4;
            for (size_t i = 0; i < n; ++i)
                zero += lt->second->rgba[4 * i + 3] == 0;
            result = n && zero * 20 >= n;
        }
        cutouts[key] = result;
        return result;
    };
    std::vector<std::pair<const cw::asset::Texture *, SDL_GPUTexture *>> textureUploads;
    // Pictures drawn straight to the screen (loading and briefing screens, records 17 and 18), by
    // raster << 32 | serial.
    std::map<uint64_t, std::unique_ptr<cw::asset::Texture>> pictureTextures;
    std::map<uint64_t, SDL_GPUTexture *> pictureGpu;
    std::map<SDL_GPUTexture *, bool> textureHasAlpha; // at least 1% of the texels not opaque
    std::map<SDL_GPUTexture *, bool> textureOpaque;   // every texel opaque (alpha 250 or more)
    // By name; with a size, the texture of that name and size (the HUD's 'K53' icon is not the
    // K53 rifle's 'K53' skin: two dictionaries use the name).
    auto textureFor = [&](const std::string &name, int width = 0, int height = 0) -> SDL_GPUTexture *
    {
        std::string lower = name;
        for (char &c : lower)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::string key = lower;
        auto lt = textures.find(lower);
        if (width > 0 && height > 0 && lt != textures.end() &&
            (lt->second->width != width || lt->second->height != height))
        {
            const auto range = texturesAll.equal_range(lower);
            for (auto it = range.first; it != range.second; ++it)
                if (it->second->width == width && it->second->height == height)
                {
                    lt = textures.end(); // use this one instead
                    key = lower + "@" + std::to_string(width) + "x" + std::to_string(height);
                    if (auto g = gpuTextures.find(key); g != gpuTextures.end())
                        return g->second;
                    const cw::asset::Texture *chosen = it->second;
                    SDL_GPUTextureCreateInfo tci{};
                    tci.type = SDL_GPU_TEXTURETYPE_2D;
                    tci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
                    tci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
                    tci.width = static_cast<Uint32>(chosen->width);
                    tci.height = static_cast<Uint32>(chosen->height);
                    tci.layer_count_or_depth = 1;
                    tci.num_levels = 1;
                    SDL_GPUTexture *t = SDL_CreateGPUTexture(device, &tci);
                    textureUploads.push_back({chosen, t});
                    textureHasAlpha[t] = true;
                    gpuTextures[key] = t;
                    return t;
                }
        }
        if (auto it = gpuTextures.find(key); it != gpuTextures.end())
            return it->second;
        SDL_GPUTexture *t = nullptr;
        if (lt != textures.end())
        {
            SDL_GPUTextureCreateInfo tci{};
            tci.type = SDL_GPU_TEXTURETYPE_2D;
            tci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
            tci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
            tci.width = static_cast<Uint32>(lt->second->width);
            tci.height = static_cast<Uint32>(lt->second->height);
            tci.layer_count_or_depth = 1;
            tci.num_levels = 1;
            t = SDL_CreateGPUTexture(device, &tci);
            textureUploads.push_back({lt->second, t});
            size_t translucent = 0;
            const size_t n = lt->second->rgba.size() / 4;
            for (size_t i = 0; i < n; ++i)
                translucent += lt->second->rgba[4 * i + 3] < 250;
            textureHasAlpha[t] = n && translucent * 100 >= n;
            textureOpaque[t] = n && translucent == 0;
        }
        gpuTextures[key] = t;
        return t;
    };
    // A 1x1 grey texture for materials without one.
    SDL_GPUTexture *grey = nullptr;
    {
        static cw::asset::Texture g;
        g.name = "(grey)";
        g.width = g.height = 1;
        g.rgba = {150, 150, 150, 255};
        SDL_GPUTextureCreateInfo tci{};
        tci.type = SDL_GPU_TEXTURETYPE_2D;
        tci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        tci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        tci.width = tci.height = 1;
        tci.layer_count_or_depth = 1;
        tci.num_levels = 1;
        grey = SDL_CreateGPUTexture(device, &tci);
        textureUploads.push_back({&g, grey});
    }
    // A 1x1 white texture for untextured 2D (raster 0: the vertex colour alone).
    SDL_GPUTexture *white = nullptr;
    {
        static cw::asset::Texture t;
        t.name = "(white)";
        t.width = t.height = 1;
        t.rgba = {255, 255, 255, 255};
        SDL_GPUTextureCreateInfo tci{};
        tci.type = SDL_GPU_TEXTURETYPE_2D;
        tci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        tci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        tci.width = tci.height = 1;
        tci.layer_count_or_depth = 1;
        tci.num_levels = 1;
        white = SDL_CreateGPUTexture(device, &tci);
        textureUploads.push_back({&t, white});
    }
    std::map<uint32_t, const cw::asset::Geometry *> linked;
    size_t unmatched = 0;
    // CWREPLAY_SKIP=a,b: leave out geometries whose asset name contains one of these (debugging).
    std::vector<std::string> skipNames;
    if (const char *skip = std::getenv("CWREPLAY_SKIP"))
    {
        std::string s = skip, part;
        for (char c : s + ",")
            if (c == ',')
            {
                if (!part.empty())
                    skipNames.push_back(part);
                part.clear();
            }
            else
                part.push_back(c);
    }
    // Links captured geometries and 2D rasters not seen before; the follow mode calls it again
    // as the game writes new records.
    std::set<uint32_t> examined, unmatchedAddresses;
    // Geometries with several disc copies that no atomic drew yet (matchAny's waiting). Live, only
    // the newest two frames are held, and a geometry often arrives before anything draws it (a
    // level's identical cells, PRBR): linked to the first copy, it drew in another cell and left a
    // hole here, for good. They are matched when an atomic draws them.
    std::set<uint32_t> waitingForAtomic;
    // A level file the game opened since: load it, and look again at the geometries and textures
    // that had nothing to match.
    auto loadNewFiles = [&]()
    {
        bool any = false;
        for (; filesSeen < capture.files.size(); ++filesSeen)
            any = loadFile(capture.files[filesSeen]) || any;
        if (!any)
            return;
        for (uint32_t address : unmatchedAddresses)
            examined.erase(address);
        unmatchedAddresses.clear();
        unmatched = 0;
        for (auto it = gpuTextures.begin(); it != gpuTextures.end();)
            it = it->second ? std::next(it) : gpuTextures.erase(it);
    };
    std::map<uint32_t, SDL_GPUTexture *> rasterTextures;
    size_t unnamed2D = 0;
    auto linkNew = [&]()
    {
        loadNewFiles();
        std::vector<uint32_t> todo;
        for (const auto &[address, cg] : capture.geometries)
            if (examined.insert(address).second)
                todo.push_back(address);
        for (auto it = waitingForAtomic.begin(); it != waitingForAtomic.end();)
            if (atomicUsing(*it))
            {
                todo.push_back(*it);
                it = waitingForAtomic.erase(it);
            }
            else
                ++it;
        for (const uint32_t address : todo)
        {
            const cw::asset::CaptureGeometry &cg = capture.geometries.at(address);
            bool waiting = false;
            const cw::asset::Geometry *d = matchAny(cg, &waiting);
            if (waiting)
            {
                waitingForAtomic.insert(address);
                continue;
            }
            if (!d)
            {
                ++unmatched;
                unmatchedAddresses.insert(address);
                continue;
            }
            if (std::any_of(skipNames.begin(), skipNames.end(),
                            [&](const std::string &n) { return d->asset.find(n) != std::string::npos; }))
                continue;
            linked[address] = d;
            if (gpuGeometry.count(d))
                continue;
            GpuGeometry gg;
            gg.first = static_cast<uint32_t>(vertices.size());
            std::map<uint16_t, std::vector<const cw::asset::Geometry::Triangle *>> byMaterial;
            for (const auto &t : d->triangles)
                byMaterial[t.material].push_back(&t);
            for (const auto &[m, list] : byMaterial)
            {
                GpuGeometry::Range r{static_cast<uint32_t>(vertices.size()), 0, nullptr, nullptr, {1, 1, 1, 1}, false, false,
                                     {1, 1, 1}, m};
                if (3u * m + 2 < d->surface.size())
                    for (int k = 0; k < 3; ++k)
                        r.surface[k] = d->surface[3u * m + k];
                const std::string name = m < d->materials.size() ? d->materials[m] : "";
                r.texture = name.empty() ? grey : textureFor(name);
                if (!r.texture)
                    r.texture = grey;
                if (m < d->lightmaps.size() && !d->lightmaps[m].empty() && !d->uvs2.empty())
                    r.lightmap = textureFor(d->lightmaps[m]);
                if (m < d->additiveDuals.size() && !d->additiveDuals[m].empty())
                    r.additiveDual = textureFor(d->additiveDuals[m]);
                if (m < d->envMaps.size() && !d->envMaps[m].empty())
                {
                    r.envMap = textureFor(d->envMaps[m]);
                    r.envCoefficient = r.envMap ? d->envCoefficients[m] : 0.f;
                }
                if (m < d->colours.size())
                    for (int c = 0; c < 4; ++c)
                        r.colour[c] = static_cast<float>((d->colours[m] >> (8 * c)) & 0xFF) / 255.f;
                std::string key = name;
                for (char &c : key)
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                // Texture alpha is not a blend flag on the PS2 (opaque wall textures carry masks in
                // it), so only a material colour with alpha below 1 makes a material blended.
                r.blend = r.colour[3] < 0.99f;
                r.cutout = isCutout(key);
                for (const auto *t : list)
                    for (int k = 0; k < 3; ++k)
                    {
                        const uint16_t v = t->v[k];
                        Vertex vx{d->positions[3 * v], d->positions[3 * v + 1], d->positions[3 * v + 2], 0, 0, 0, 0, 0, 0, 0};
                        if (!d->normals.empty())
                        {
                            vx.nx = d->normals[3 * v];
                            vx.ny = d->normals[3 * v + 1];
                            vx.nz = d->normals[3 * v + 2];
                        }
                        if (!d->uvs.empty())
                        {
                            vx.u = d->uvs[2 * v];
                            vx.v = d->uvs[2 * v + 1];
                        }
                        if (!d->uvs2.empty())
                        {
                            vx.u2 = d->uvs2[2 * v];
                            vx.v2 = d->uvs2[2 * v + 1];
                        }
                        if (v < d->prelit.size())
                        {
                            const uint32_t c = d->prelit[v];
                            vx.r = static_cast<float>(c & 0xFF) / 255.f;
                            vx.g = static_cast<float>((c >> 8) & 0xFF) / 255.f;
                            vx.b = static_cast<float>((c >> 16) & 0xFF) / 255.f;
                            vx.a = static_cast<float>(c >> 24) / 255.f;
                        }
                        vertices.push_back(vx);
                        gg.source.push_back(v);
                        ++r.count;
                    }
                gg.ranges.push_back(r);
            }
            gg.total = static_cast<uint32_t>(vertices.size()) - gg.first;
            gg.lit = (d->flags & 0x20u) != 0;
            gg.prelit = !d->prelit.empty();
            gg.skinned = d->numBones > 0 && !d->boneIndices.empty();
            if (!gg.skinned)
                gg.source.clear();
            gpuGeometry[d] = std::move(gg);
        }
        // Particle (PTank) textures: their geometries have no triangles and match nothing on the
        // disc, so their textures are created here, before the upload, by material name.
        for (const auto &[address, cg] : capture.geometries)
            if (cg.numTriangles == 0)
                for (const auto &name : cg.materials)
                    if (!name.empty())
                        textureFor(name);
        // Textures by the captured geometries' own material names, which the game may have
        // changed from the disc's (menu panels' _ingameSOLID versions).
        for (const auto &[address, cg] : capture.geometries)
            for (const auto &name : cg.materials)
                if (!name.empty())
                    textureFor(name);
        // Atomics' textures as the game has them this frame (version 4), by raster.
        for (const auto &fr : capture.frames)
            for (const auto &a : fr.atomics)
                for (uint32_t raster : a.materialRasters)
                {
                    if (raster == 0 || rasterTextures.count(raster))
                        continue;
                    const auto it = capture.rasterNames.find(raster);
                    if (it == capture.rasterNames.end())
                        continue; // not a disc texture: keep the material's own
                    if (SDL_GPUTexture *t = textureFor(it->second))
                        rasterTextures[raster] = t;
                }
        // Im3D textures, the same way as the 2D ones below.
        for (const auto &fr : capture.frames)
            for (const auto &d3 : fr.im3d)
            {
                if (d3.raster == 0 || rasterTextures.count(d3.raster))
                    continue;
                SDL_GPUTexture *t = nullptr;
                if (const auto it = capture.rasterNames.find(d3.raster); it != capture.rasterNames.end())
                    t = textureFor(it->second);
                rasterTextures[d3.raster] = t ? t : grey;
            }
        // 2D textures: the rasters the Im2D draws use, named by the capture's texture records.
        for (const auto &fr : capture.frames)
            for (const auto &d2 : fr.im2d)
            {
                if (rasterTextures.count(d2.raster))
                    continue;
                SDL_GPUTexture *t = nullptr;
                if (const auto it = capture.rasterNames.find(d2.raster); it != capture.rasterNames.end())
                {
                    int32_t rw = 0, rh = 0;
                    if (const auto raw = capture.rasters.find(d2.raster);
                        raw != capture.rasters.end() && raw->second.size() >= 0x14)
                    {
                        std::memcpy(&rw, raw->second.data() + 0x0C, 4);
                        std::memcpy(&rh, raw->second.data() + 0x10, 4);
                    }
                    t = textureFor(it->second, rw, rh);
                }
                if (!t)
                    ++unnamed2D;
                rasterTextures[d2.raster] = t ? t : grey;
            }
        // Pictures drawn with RwRasterRenderScaled: their pixels came in the capture.
        for (const auto &fr : capture.frames)
            for (const auto &rd : fr.rasterDraws)
            {
                const uint64_t key = static_cast<uint64_t>(rd.raster) << 32 | rd.serial;
                if (pictureGpu.count(key))
                    continue;
                const auto px = capture.rasterPixels.find(key);
                if (px == capture.rasterPixels.end())
                    continue;
                auto tex = std::make_unique<cw::asset::Texture>();
                tex->width = static_cast<int>(px->second.width);
                tex->height = static_cast<int>(px->second.height);
                tex->rgba = px->second.rgba;
                SDL_GPUTextureCreateInfo tci{};
                tci.type = SDL_GPU_TEXTURETYPE_2D;
                tci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
                tci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
                tci.width = px->second.width;
                tci.height = px->second.height;
                tci.layer_count_or_depth = 1;
                tci.num_levels = 1;
                SDL_GPUTexture *t = SDL_CreateGPUTexture(device, &tci);
                textureUploads.push_back({tex.get(), t});
                pictureGpu[key] = t;
                pictureTextures[key] = std::move(tex);
            }
    };

    // Sends the vertices and textures not on the GPU yet; a full buffer is replaced by one twice
    // the size and filled again.
    SDL_GPUBuffer *vertexBuffer = nullptr;
    Uint32 vertexCapacity = 0;
    size_t uploadedVertices = 0, uploadedTextures = 0;
    auto uploadPending = [&]()
    {
        const size_t vertexBytes = vertices.size() * sizeof(Vertex);
        size_t fromVertex = uploadedVertices;
        if (vertexBytes > vertexCapacity || !vertexBuffer)
        {
            if (vertexBuffer)
                SDL_ReleaseGPUBuffer(device, vertexBuffer);
            vertexCapacity = static_cast<Uint32>(std::max<size_t>(vertexBytes * 2, 1u << 20));
            SDL_GPUBufferCreateInfo bci{};
            bci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            bci.size = vertexCapacity;
            vertexBuffer = SDL_CreateGPUBuffer(device, &bci);
            fromVertex = 0;
        }
        const size_t newVertexBytes = (vertices.size() - fromVertex) * sizeof(Vertex);
        size_t textureBytes = 0;
        for (size_t i = uploadedTextures; i < textureUploads.size(); ++i)
            textureBytes += textureUploads[i].first->rgba.size();
        if (newVertexBytes == 0 && textureBytes == 0)
            return;
        SDL_GPUTransferBufferCreateInfo tbi{};
        tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        tbi.size = static_cast<Uint32>(newVertexBytes + textureBytes);
        SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(device, &tbi);
        auto *map = static_cast<uint8_t *>(SDL_MapGPUTransferBuffer(device, tb, false));
        if (newVertexBytes)
            std::memcpy(map, vertices.data() + fromVertex, newVertexBytes);
        size_t at = newVertexBytes;
        std::vector<size_t> offsets;
        for (size_t i = uploadedTextures; i < textureUploads.size(); ++i)
        {
            offsets.push_back(at);
            std::memcpy(map + at, textureUploads[i].first->rgba.data(), textureUploads[i].first->rgba.size());
            at += textureUploads[i].first->rgba.size();
        }
        SDL_UnmapGPUTransferBuffer(device, tb);
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        if (newVertexBytes)
        {
            SDL_GPUTransferBufferLocation src{tb, 0};
            SDL_GPUBufferRegion dst{vertexBuffer, static_cast<Uint32>(fromVertex * sizeof(Vertex)),
                                    static_cast<Uint32>(newVertexBytes)};
            SDL_UploadToGPUBuffer(copy, &src, &dst, false);
        }
        for (size_t i = uploadedTextures, k = 0; i < textureUploads.size(); ++i, ++k)
        {
            const auto *t = textureUploads[i].first;
            SDL_GPUTextureTransferInfo info{tb, static_cast<Uint32>(offsets[k]), 0, 0};
            SDL_GPUTextureRegion region{};
            region.texture = textureUploads[i].second;
            region.w = static_cast<Uint32>(t->width);
            region.h = static_cast<Uint32>(t->height);
            region.d = 1;
            SDL_UploadToGPUTexture(copy, &info, &region, false);
        }
        SDL_EndGPUCopyPass(copy);
        SDL_SubmitGPUCommandBuffer(cmd);
        SDL_ReleaseGPUTransferBuffer(device, tb);
        uploadedVertices = vertices.size();
        uploadedTextures = textureUploads.size();
    };
    linkNew();
    uploadPending();
    std::printf("2D: %zu rasters, %zu without a disc texture\n", rasterTextures.size(), unnamed2D);
    std::printf("linked %zu captured geometries to the disc, %zu not (characters, particles, other files); "
                "%zu vertices, %zu textures\n",
                linked.size(), unmatched, vertices.size(), textureUploads.size());

    // ---- targets
    auto makeTarget = [&](SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage)
    {
        SDL_GPUTextureCreateInfo tci{};
        tci.type = SDL_GPU_TEXTURETYPE_2D;
        tci.format = format;
        tci.usage = usage;
        tci.width = static_cast<Uint32>(width);
        tci.height = static_cast<Uint32>(height);
        tci.layer_count_or_depth = 1;
        tci.num_levels = 1;
        return SDL_CreateGPUTexture(device, &tci);
    };
    SDL_GPUTexture *depth = makeTarget(SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
    // The 2D layer's own depth: the HUD cuts its bars with it (an invisible mask written nearer,
    // then the full bar tested against it). Kept apart from the 3D depth, whose values do not
    // follow the GS's z.
    SDL_GPUTexture *depth2D = makeTarget(SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
    SDL_GPUTexture *offscreen =
        o.offscreen.empty() ? nullptr : makeTarget(colourFormat, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
    // The viewer draws into its own scene texture and keeps the last result as history: the
    // game's post pass blends the previous displayed frame over the new one (an Im2D draw from a
    // camera raster, see prepare2D).
    SDL_GPUTexture *scene =
        makeTarget(colourFormat, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    SDL_GPUTexture *history =
        makeTarget(colourFormat, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    bool historyValid = false;

    // The frame's main camera: the first full-size one, as r1_check.py picks it.
    auto mainCamera = [&](const cw::asset::CaptureFrame &f) -> const cw::asset::CaptureCamera *
    {
        for (const auto &c : f.cameras)
            if (c.width == 640 && c.height == 448)
                return &c;
        return f.cameras.empty() ? nullptr : &f.cameras.front();
    };

    // Skinning on the CPU, per frame: RenderWare's rule (rpskin), with RwMatrix as row vectors:
    // skinned = sum of weight * (vertex * inverseBind[bone] * hierarchy matrix[bone]). Hierarchy
    // matrices in local space (flag 0x4000) are then placed by the atomic's LTM; world-space ones
    // are already in the world. The atomic's hierarchy is the plugin word that names one of the
    // frame's updated hierarchies.
    SDL_GPUBuffer *skinBuffer = nullptr;
    SDL_GPUTransferBuffer *skinTransfer = nullptr;
    Uint32 skinCapacity = 0;
    struct SkinDraw
    {
        uint32_t base;
        bool local;
    };
    auto rwApply = [](const float *m, const float *p, float *out)
    {
        out[0] = p[0] * m[0] + p[1] * m[4] + p[2] * m[8] + m[12];
        out[1] = p[0] * m[1] + p[1] * m[5] + p[2] * m[9] + m[13];
        out[2] = p[0] * m[2] + p[1] * m[6] + p[2] * m[10] + m[14];
    };
    auto prepareSkins = [&](SDL_GPUCommandBuffer *cmd, const cw::asset::CaptureFrame &f)
    {
        std::map<uint32_t, SkinDraw> draws;
        std::vector<Vertex> dyn;
        for (const auto &a : f.atomics)
        {
            if (draws.count(a.atomic))
                continue;
            const auto l = linked.find(a.geometry);
            if (l == linked.end())
                continue;
            const GpuGeometry &gg = gpuGeometry[l->second];
            if (!gg.skinned || !a.hasStates)
                continue;
            const cw::asset::CaptureHierarchy *h = nullptr;
            for (uint32_t word : a.plugin)
                if (auto it = f.hierarchies.find(word); it != f.hierarchies.end())
                    h = &it->second;
            if (!h)
                continue;
            const cw::asset::Geometry &g = *l->second;
            const size_t nodes = h->matrices.size() / 16;
            std::vector<float> skinned(3u * g.numVertices, 0.f), skinnedN(3u * g.numVertices, 0.f);
            // RpDMorph (capture records 22 and 23): faces move their lips by delta targets, added
            // to the disc vertices before skinning, as the game's render callback 0x003f7228 adds
            // them to the geometry's own. CWREPLAY_NO_MORPH draws the faces at rest.
            const float *basePositions = g.positions.data();
            const float *baseNormals = g.normals.empty() ? nullptr : g.normals.data();
            std::vector<float> morphed, morphedN;
            static const bool noMorph = std::getenv("CWREPLAY_NO_MORPH") != nullptr;
            if (const auto m = capture.morphs.find(a.geometry & 0x01FFFFFFu);
                !noMorph && m != capture.morphs.end() && !a.morphWeights.empty() &&
                m->second.numVertices == g.numVertices && m->second.targets.size() == a.morphWeights.size())
            {
                morphed = g.positions;
                morphedN = g.normals;
                for (size_t t = 0; t < m->second.targets.size(); ++t)
                {
                    const float w = a.morphWeights[t];
                    const auto &target = m->second.targets[t];
                    if (w == 0.f)
                        continue;
                    for (size_t i = 0; i < target.vertices.size(); ++i)
                    {
                        const uint32_t v = target.vertices[i];
                        if (v >= g.numVertices)
                            continue;
                        if (!target.positions.empty())
                            for (int c = 0; c < 3; ++c)
                                morphed[3u * v + c] += w * target.positions[3 * i + c];
                        if (!target.normals.empty() && !morphedN.empty())
                            for (int c = 0; c < 3; ++c)
                                morphedN[3u * v + c] += w * target.normals[3 * i + c];
                    }
                }
                basePositions = morphed.data();
                if (!morphedN.empty())
                    baseNormals = morphedN.data();
            }
            auto rwRotate = [](const float *m, const float *p, float *out)
            {
                out[0] = p[0] * m[0] + p[1] * m[4] + p[2] * m[8];
                out[1] = p[0] * m[1] + p[1] * m[5] + p[2] * m[9];
                out[2] = p[0] * m[2] + p[1] * m[6] + p[2] * m[10];
            };
            for (uint32_t v = 0; v < g.numVertices; ++v)
                for (int k = 0; k < 4; ++k)
                {
                    const float w = g.boneWeights[4u * v + k];
                    const uint32_t bone = g.boneIndices[4u * v + k];
                    if (w <= 0.f || bone >= g.numBones || bone >= nodes)
                        continue;
                    float inBone[3], out[3];
                    rwApply(&g.inverseBind[16u * bone], basePositions + 3u * v, inBone);
                    rwApply(&h->matrices[16u * bone], inBone, out);
                    for (int c = 0; c < 3; ++c)
                        skinned[3u * v + c] += w * out[c];
                    if (baseNormals)
                    {
                        float nb[3], no[3];
                        rwRotate(&g.inverseBind[16u * bone], baseNormals + 3u * v, nb);
                        rwRotate(&h->matrices[16u * bone], nb, no);
                        for (int c = 0; c < 3; ++c)
                            skinnedN[3u * v + c] += w * no[c];
                    }
                }
            // World or root-relative matrices? Cold Winter has both kinds (flags 0x1002 in both),
            // so pick the placement that puts the skinned centre nearest the atomic's captured
            // world bounding sphere.
            double c[3] = {0, 0, 0};
            for (uint32_t v = 0; v < g.numVertices; ++v)
                for (int k = 0; k < 3; ++k)
                    c[k] += skinned[3u * v + k];
            for (double &k : c)
                k /= std::max<uint32_t>(g.numVertices, 1);
            const float centre[3] = {static_cast<float>(c[0]), static_cast<float>(c[1]), static_cast<float>(c[2])};
            float placed[3];
            rwApply(a.ltm, centre, placed);
            auto dist2 = [&](const float *p)
            {
                double s = 0;
                for (int k = 0; k < 3; ++k)
                    s += (p[k] - a.sphere[k]) * (p[k] - a.sphere[k]);
                return s;
            };
            SkinDraw sd{static_cast<uint32_t>(dyn.size()), dist2(placed) < dist2(centre)};
            if (std::getenv("CWREPLAY_DEBUG"))
                std::fprintf(stderr,
                             "[skin] %s atomic %08x: sphere (%.0f %.0f %.0f r %.0f), world centre (%.0f %.0f %.0f), "
                             "ltm centre (%.0f %.0f %.0f), hierarchy flags %x nodes %zu bones %u bone0 (%.1f %.1f %.1f) -> %s\n",
                             g.asset.c_str(), a.atomic, a.sphere[0], a.sphere[1], a.sphere[2], a.sphere[3], centre[0],
                             centre[1], centre[2], placed[0], placed[1], placed[2], h->flags, nodes, g.numBones,
                             h->matrices[12], h->matrices[13], h->matrices[14], sd.local ? "ltm" : "world");
            for (uint32_t i = 0; i < gg.total; ++i)
            {
                Vertex vx = vertices[gg.first + i];
                const uint16_t src = gg.source[i];
                vx.x = skinned[3u * src];
                vx.y = skinned[3u * src + 1];
                vx.z = skinned[3u * src + 2];
                vx.nx = skinnedN[3u * src];
                vx.ny = skinnedN[3u * src + 1];
                vx.nz = skinnedN[3u * src + 2];
                dyn.push_back(vx);
            }
            draws[a.atomic] = sd;
        }
        if (dyn.empty())
            return draws;
        const Uint32 bytes = static_cast<Uint32>(dyn.size() * sizeof(Vertex));
        if (bytes > skinCapacity)
        {
            if (skinBuffer)
                SDL_ReleaseGPUBuffer(device, skinBuffer);
            if (skinTransfer)
                SDL_ReleaseGPUTransferBuffer(device, skinTransfer);
            skinCapacity = bytes * 2;
            SDL_GPUBufferCreateInfo sb{};
            sb.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            sb.size = skinCapacity;
            skinBuffer = SDL_CreateGPUBuffer(device, &sb);
            SDL_GPUTransferBufferCreateInfo st{};
            st.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            st.size = skinCapacity;
            skinTransfer = SDL_CreateGPUTransferBuffer(device, &st);
        }
        auto *map = static_cast<uint8_t *>(SDL_MapGPUTransferBuffer(device, skinTransfer, true));
        std::memcpy(map, dyn.data(), bytes);
        SDL_UnmapGPUTransferBuffer(device, skinTransfer);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTransferBufferLocation src{skinTransfer, 0};
        SDL_GPUBufferRegion dst{skinBuffer, 0, bytes};
        SDL_UploadToGPUBuffer(copy, &src, &dst, true);
        SDL_EndGPUCopyPass(copy);
        return draws;
    };

    // The game's lights for an atomic (capture version 4): RenderWare lights an atomic with the
    // world's lights that have rpLIGHTLIGHTATOMICS (flag 1). Directional lights shine along their
    // frame's at vector; spot lights keep a cone of -minusCosAngle around it.
    auto fillLights = [](FragmentUniforms &fu, const cw::asset::CaptureFrame &f, int set)
    {
        if (set < 0 || static_cast<size_t>(set) >= f.lightSets.size())
        {
            fu.lighting[0] = 2.f;
            return;
        }
        int dirs = 0, points = 0;
        for (const auto &l : f.lightSets[static_cast<size_t>(set)])
        {
            if (!(l.flags & 1u))
                continue;
            if (l.type == 2)
                for (int c = 0; c < 3; ++c)
                    fu.ambient[c] += l.colour[c];
            else if (l.type == 1 && dirs < 4)
            {
                std::memcpy(fu.dirDir[dirs], l.ltm + 8, 12);
                std::memcpy(fu.dirCol[dirs], l.colour, 12);
                ++dirs;
            }
            else if (l.type >= 0x80 && l.type <= 0x82 && points < 8)
            {
                std::memcpy(fu.ptPos[points], l.ltm + 12, 12);
                fu.ptPos[points][3] = l.radius;
                std::memcpy(fu.ptCol[points], l.colour, 12);
                if (l.type != 0x80)
                {
                    std::memcpy(fu.ptDir[points], l.ltm + 8, 12);
                    fu.ptDir[points][3] = -l.minusCosAngle;
                }
                ++points;
            }
        }
        fu.counts[0] = static_cast<float>(dirs);
        fu.counts[1] = static_cast<float>(points);
        fu.lighting[0] = 1.f;
    };

    // The rooms' lights from VU1 as custom A found it (record 19): counts at 0x3d6 (y directional,
    // z point lights), ambient at 0x3d7, then three qwords a light from 0x3d8, point lights first
    // (colour; world position, w radius; the room's own space), then directional (colour; the
    // direction it shines; again). Counts a RenderWare light block overwrote are not counts.
    auto fillVuLights = [](FragmentUniforms &fu, const cw::asset::CaptureFrame::VuLights &v)
    {
        std::memset(fu.ambient, 0, sizeof fu.ambient);
        std::memset(fu.dirDir, 0, sizeof fu.dirDir);
        std::memset(fu.dirCol, 0, sizeof fu.dirCol);
        std::memset(fu.ptPos, 0, sizeof fu.ptPos);
        std::memset(fu.ptCol, 0, sizeof fu.ptCol);
        std::memset(fu.ptDir, 0, sizeof fu.ptDir);
        uint32_t dirs = v.counts[1], points = v.counts[2];
        if (dirs > 8u || points > 8u || 2u + 3u * (dirs + points) > 26u)
            dirs = points = 0u;
        std::memcpy(fu.ambient, v.q[1], 12);
        int q = 2, nd = 0, np = 0;
        for (uint32_t i = 0; i < points; ++i, q += 3)
            if (np < 8)
            {
                std::memcpy(fu.ptCol[np], v.q[q], 12);
                std::memcpy(fu.ptPos[np], v.q[q + 1], 16);
                ++np;
            }
        for (uint32_t i = 0; i < dirs; ++i, q += 3)
            if (nd < 4)
            {
                std::memcpy(fu.dirCol[nd], v.q[q], 12);
                std::memcpy(fu.dirDir[nd], v.q[q + 1], 12);
                ++nd;
            }
        fu.counts[0] = static_cast<float>(nd);
        fu.counts[1] = static_cast<float>(np);
        fu.lighting[0] = 1.f;
    };

    // PTank particles (capture version 4), built per frame as camera-facing quads in world space:
    // positions through the atomic's LTM, the camera's right and up, per-particle or constant
    // size, colour, rotation and UVs; matrix particles use their matrix's right and up.
    SDL_GPUBuffer *particleBuffer = nullptr;
    SDL_GPUTransferBuffer *particleTransfer = nullptr;
    Uint32 particleCapacity = 0;
    struct ParticleDraw
    {
        uint32_t first, count;
        SDL_GPUTexture *texture;
        bool additive;
        uint32_t cameraIndex;
        bool subtract = false; // the frame minus the particle (see prepareParticles)
    };
    auto prepareParticles = [&](SDL_GPUCommandBuffer *cmd, const cw::asset::CaptureFrame &f, const cw::asset::CaptureCamera *cam)
    {
        std::vector<ParticleDraw> draws;
        static const bool noParticles = std::getenv("CWREPLAY_NO_PARTICLES") != nullptr; // debugging
        if (noParticles)
            return draws;
        std::vector<Vertex> out;
        for (const auto &a : f.atomics)
        {
            if (a.ptank < 0 || static_cast<size_t>(a.ptank) >= f.ptanks.size() || !cam)
                continue;
            const cw::asset::CaptureCamera *ac = a.cameraIndex < f.cameras.size() ? &f.cameras[a.cameraIndex] : cam;
            if (ac->width != cam->width || ac->height != cam->height)
                continue;
            const auto &t = f.ptanks[static_cast<size_t>(a.ptank)];
            ParticleDraw pd{static_cast<uint32_t>(out.size()), 0, white, false, a.cameraIndex};
            if (const auto g = capture.geometries.find(a.geometry); g != capture.geometries.end())
                for (const auto &name : g->second.materials)
                    if (!name.empty())
                        if (SDL_GPUTexture *tx = textureFor(name))
                        {
                            pd.texture = tx;
                            break;
                        }
            // rwBLENDONE (2) or rwBLENDSRCALPHA (5) to rwBLENDONE: additive; else alpha over.
            pd.additive = t.dstBlend == 2;
            // SmokeCloudA (WIN3's fire) is the one alpha-blended PTank whose texture has no alpha
            // (a grey cloud on black, at colour 0 to 37 and alpha 255): drawn so it was a black
            // square over the fire, which the game does not show. Drawn as the frame minus it, the
            // way the game's decals subtract, it matched the game's pictures best (frame 5880:
            // 15.2 against 17.4 left out, 19.1 alpha-blended, 21.5 additive). What makes the game
            // draw it so was not found (docs/NATIVE_PORT.md, "WIN3's fire and blood").
            static const bool noSmokeSubtract = std::getenv("CWREPLAY_NO_SMOKE_SUBTRACT") != nullptr;
            if (!pd.additive && t.srcBlend == 5 && t.dstBlend == 6 && !noSmokeSubtract && pd.texture != white &&
                textureOpaque.count(pd.texture) && textureOpaque[pd.texture])
                pd.subtract = true;
            const float *R = ac->ltm + 0, *U = ac->ltm + 4;
            for (uint32_t i = 0; i < t.active; ++i)
            {
                float pos[3] = {0, 0, 0}, right[3], up[3];
                float w = t.size[0], h = t.size[1];
                if (!t.matrices.empty() && t.matrices.size() >= 16u * (i + 1))
                {
                    const float *m = &t.matrices[16u * i];
                    std::memcpy(pos, m + 12, 12);
                    std::memcpy(right, m + 0, 12);
                    std::memcpy(up, m + 4, 12);
                    // The matrix carries the size (BIO1's concrete decals: a right vector 10 long
                    // with a constant size of 10); RenderWare ignores the size for matrix particles.
                    w = h = 1.f;
                }
                else
                {
                    if (t.positions.size() >= 3u * (i + 1))
                        std::memcpy(pos, &t.positions[3u * i], 12);
                    if (t.sizes.size() >= 2u * (i + 1))
                    {
                        w = t.sizes[2u * i];
                        h = t.sizes[2u * i + 1];
                    }
                    float angle = (t.flags & 0x20000u) ? t.rotate : 0.f;
                    if (t.rotations.size() > i)
                        angle = t.rotations[i];
                    const float c = std::cos(angle), sn = std::sin(angle);
                    for (int k = 0; k < 3; ++k)
                    {
                        right[k] = c * R[k] + sn * U[k];
                        up[k] = -sn * R[k] + c * U[k];
                    }
                }
                float world[3];
                rwApply(a.ltm, pos, world);
                uint8_t col[4] = {t.colour[0], t.colour[1], t.colour[2], t.colour[3]};
                // Without per-particle colours (data flag 2) every particle takes the tank's
                // constant colour; RenderWare has no flag for that.
                if (t.colours.size() >= 4u * (i + 1))
                    std::memcpy(col, &t.colours[4u * i], 4);
                // UVs: top left and bottom right (2), or four corners (4).
                float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
                const float *uv2 = t.uv2.size() >= 4u * (i + 1) ? &t.uv2[4u * i]
                                   : (t.flags & 0x80000u)       ? t.uv
                                                                : nullptr;
                const float *uv4 = t.uv4.size() >= 8u * (i + 1) ? &t.uv4[8u * i]
                                   : (t.flags & 0x100000u)      ? t.uv
                                                                : nullptr;
                if (uv4)
                    for (int k = 0; k < 4; ++k)
                        uv[k][0] = uv4[2 * k], uv[k][1] = uv4[2 * k + 1];
                else if (uv2)
                {
                    uv[0][0] = uv2[0], uv[0][1] = uv2[1];
                    uv[1][0] = uv2[2], uv[1][1] = uv2[1];
                    uv[2][0] = uv2[2], uv[2][1] = uv2[3];
                    uv[3][0] = uv2[0], uv[3][1] = uv2[3];
                }
                // Corners: top left, top right, bottom right, bottom left. RenderWare's camera
                // right vector points to screen left, so screen right is -right.
                const float sx[4] = {-0.5f, 0.5f, 0.5f, -0.5f}, sy[4] = {0.5f, 0.5f, -0.5f, -0.5f};
                Vertex q[4];
                for (int k = 0; k < 4; ++k)
                {
                    Vertex v{};
                    v.x = world[0] - sx[k] * w * right[0] + sy[k] * h * up[0];
                    v.y = world[1] - sx[k] * w * right[1] + sy[k] * h * up[1];
                    v.z = world[2] - sx[k] * w * right[2] + sy[k] * h * up[2];
                    v.u = uv[k][0];
                    v.v = uv[k][1];
                    const uint8_t *vc = t.vertexColour.size() >= 16u * (i + 1) ? &t.vertexColour[16u * i + 4u * k]
                                        : (t.flags & 0x40000u)                  ? &t.vertexColours[4 * k]
                                                                                : col;
                    v.r = vc[0] / 255.f;
                    v.g = vc[1] / 255.f;
                    v.b = vc[2] / 255.f;
                    v.a = vc[3] / 255.f;
                    q[k] = v;
                }
                // The GS addresses 0 to 4095 pixels and sky2 puts the screen's centre at 2048, so
                // a particle with a corner more than 2048 pixels from the centre (or in front of
                // the near plane) cannot be drawn there: the game leaves it out. WIN1's smoke
                // (4,000-unit sprites a few hundred units away) covered the frame without this
                // (6.6); BIO2's and CARE's close smoke stays inside the range and is drawn.
                // CWREPLAY_PT_RANGE sets the range (0: no limit).
                static const float range = std::getenv("CWREPLAY_PT_RANGE") ? std::strtof(std::getenv("CWREPLAY_PT_RANGE"), nullptr) : 2048.f;
                if (range > 0.f)
                {
                    bool outside = false;
                    for (const Vertex &v : q)
                    {
                        const float d[3] = {v.x - ac->ltm[12], v.y - ac->ltm[13], v.z - ac->ltm[14]};
                        const float z = d[0] * ac->ltm[8] + d[1] * ac->ltm[9] + d[2] * ac->ltm[10];
                        if (z <= ac->nearPlane)
                        {
                            outside = true;
                            break;
                        }
                        const float x = (d[0] * ac->ltm[0] + d[1] * ac->ltm[1] + d[2] * ac->ltm[2]) * 320.f / (z * ac->window[0]);
                        const float y = (d[0] * ac->ltm[4] + d[1] * ac->ltm[5] + d[2] * ac->ltm[6]) * 224.f / (z * ac->window[1]);
                        if (std::fabs(x) > range || std::fabs(y) > range)
                        {
                            outside = true;
                            break;
                        }
                    }
                    if (outside)
                        continue;
                }
                for (int k : {0, 1, 2, 0, 2, 3})
                    out.push_back(q[k]);
                pd.count += 6;
            }
            if (pd.count)
                draws.push_back(pd);
            if (std::getenv("CWREPLAY_DEBUG"))
            {
                std::string name = "none";
                if (const auto g = capture.geometries.find(a.geometry); g != capture.geometries.end())
                    for (const auto &n : g->second.materials)
                        if (!n.empty())
                        {
                            name = n;
                            break;
                        }
                float p0[3] = {0, 0, 0}, w0[3];
                if (!t.positions.empty())
                    std::memcpy(p0, t.positions.data(), 12);
                rwApply(a.ltm, p0, w0);
                const float dx = w0[0] - ac->ltm[12], dy = w0[1] - ac->ltm[13], dz = w0[2] - ac->ltm[14];
                std::fprintf(stderr,
                             "[ptank] atomic %08x: %u particles, blend %u/%u, flags %x, texture %s, colour %u %u %u %u, "
                             "size %.1f x %.1f (first %.1f), first at %.0f from the camera, camera %u\n",
                             a.atomic, t.active, t.srcBlend, t.dstBlend, t.flags, name.c_str(), t.colour[0], t.colour[1],
                             t.colour[2], t.colour[3], t.size[0], t.size[1], t.sizes.empty() ? 0.f : t.sizes[0],
                             std::sqrt(dx * dx + dy * dy + dz * dz), a.cameraIndex);
            }
        }
        if (out.empty())
            return draws;
        const Uint32 bytes = static_cast<Uint32>(out.size() * sizeof(Vertex));
        if (bytes > particleCapacity)
        {
            if (particleBuffer)
                SDL_ReleaseGPUBuffer(device, particleBuffer);
            if (particleTransfer)
                SDL_ReleaseGPUTransferBuffer(device, particleTransfer);
            particleCapacity = bytes * 2;
            SDL_GPUBufferCreateInfo bi{};
            bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            bi.size = particleCapacity;
            particleBuffer = SDL_CreateGPUBuffer(device, &bi);
            SDL_GPUTransferBufferCreateInfo ti{};
            ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            ti.size = particleCapacity;
            particleTransfer = SDL_CreateGPUTransferBuffer(device, &ti);
        }
        auto *map = static_cast<uint8_t *>(SDL_MapGPUTransferBuffer(device, particleTransfer, true));
        std::memcpy(map, out.data(), bytes);
        SDL_UnmapGPUTransferBuffer(device, particleTransfer);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTransferBufferLocation src{particleTransfer, 0};
        SDL_GPUBufferRegion dst{particleBuffer, 0, bytes};
        SDL_UploadToGPUBuffer(copy, &src, &dst, true);
        SDL_EndGPUCopyPass(copy);
        return draws;
    };

    // Room shading as the GS draws it (custom A's second pass, ALPHA_2 0x52: Cd - Cs * Ad): the
    // LtMap texture subtracted in proportion to the base texture's alpha. Next to the game's
    // GS frame of the same wall (2026-11-20) the mean colour is within 1.1 of 255 per channel.
    // CWREPLAY_LIGHTMAP_MODE=mul draws the MatFX multiply the disc data names instead.
    const bool lightmapSubtract = [] {
        const char *s = std::getenv("CWREPLAY_LIGHTMAP_MODE");
        return !(s && std::string(s) == "mul");
    }();
    // Im3D (capture version 4): the game's immediate-mode 3D (decals, effects), each batch through
    // its RwIm3DTransform matrix into world space, as triangles; lines are left out.
    SDL_GPUBuffer *im3dBuffer = nullptr;
    SDL_GPUTransferBuffer *im3dTransfer = nullptr;
    Uint32 im3dCapacity = 0;
    struct Im3DDraw
    {
        uint32_t first, count;
        SDL_GPUTexture *texture;
        int mode; // 0 opaque, 1 alpha, 2 additive, 3 subtractive
        uint32_t cameraIndex;
        bool clamp = false; // Im3DHandler's draws: it sets rwTEXTUREADDRESSCLAMP (render state 2)
    };
    auto prepareIm3D = [&](SDL_GPUCommandBuffer *cmd, const cw::asset::CaptureFrame &f, const cw::asset::CaptureCamera *cam)
    {
        std::vector<Im3DDraw> draws;
        std::vector<Vertex> out;
        for (const auto &d3 : f.im3d)
        {
            if (!cam)
                break;
            const cw::asset::CaptureCamera *ac = d3.cameraIndex < f.cameras.size() ? &f.cameras[d3.cameraIndex] : cam;
            if (ac->width != cam->width || ac->height != cam->height)
                continue;
            const size_t n = d3.vertices.size() / 9;
            std::vector<uint32_t> order;
            if (!d3.indices.empty())
                order.assign(d3.indices.begin(), d3.indices.end());
            else
                for (uint32_t i = 0; i < n; ++i)
                    order.push_back(i);
            std::vector<uint32_t> tri;
            if (d3.primitive == 3)
                tri = order;
            else if (d3.primitive == 4)
                for (size_t i = 2; i < order.size(); ++i)
                    for (uint32_t k : {order[i - 2], order[i - 1], order[i]})
                        tri.push_back(k);
            else if (d3.primitive == 5)
                for (size_t i = 2; i < order.size(); ++i)
                    for (uint32_t k : {order[0], order[i - 1], order[i]})
                        tri.push_back(k);
            if (tri.empty())
                continue;
            Im3DDraw dr{static_cast<uint32_t>(out.size()), 0,
                        d3.raster == 0 ? white : (rasterTextures.count(d3.raster) ? rasterTextures[d3.raster] : grey), 1,
                        d3.cameraIndex};
            const uint32_t src = d3.states[2], dst = d3.states[3];
            dr.mode = dst == 2 ? 2 : (src == 2 && dst == 1) ? 0 : 1;
            // Im3DHandler's own blend where recorded: 3 is the frame minus the decal (the GS ALPHA
            // the game sets directly), the rest as the render states say.
            if (d3.handlerBlend == 3)
                dr.mode = 3;
            else if (d3.handlerBlend >= 0 && d3.handlerBlend <= 2)
                dr.mode = d3.handlerBlend == 0 ? 0 : d3.handlerBlend == 1 ? 1 : 2;
            // Im3DHandler sets render state 2 (texture address) to 3 (clamp) before its draws, so
            // a decal's UVs past its texture take the edge, not another copy: WIN3's blood pools
            // cover the floor triangles under them, and wrapped they tiled the whole floor red.
            // The capture does not record state 2; the handler's draws are those with its blend.
            static const bool noDecalClamp = std::getenv("CWREPLAY_NO_DECAL_CLAMP") != nullptr;
            dr.clamp = d3.handlerBlend >= 0 && !noDecalClamp;
            for (uint32_t k : tri)
            {
                if (k >= n)
                    continue;
                const float *v = &d3.vertices[9u * k];
                float world[3];
                rwApply(d3.ltm, v, world);
                Vertex vx{};
                vx.x = world[0];
                vx.y = world[1];
                vx.z = world[2];
                vx.u = v[7];
                vx.v = v[8];
                vx.r = v[3] / 255.f;
                vx.g = v[4] / 255.f;
                vx.b = v[5] / 255.f;
                vx.a = v[6] / 255.f;
                out.push_back(vx);
                ++dr.count;
            }
            if (dr.count)
                draws.push_back(dr);
        }
        if (out.empty())
            return draws;
        const Uint32 bytes = static_cast<Uint32>(out.size() * sizeof(Vertex));
        if (bytes > im3dCapacity)
        {
            if (im3dBuffer)
                SDL_ReleaseGPUBuffer(device, im3dBuffer);
            if (im3dTransfer)
                SDL_ReleaseGPUTransferBuffer(device, im3dTransfer);
            im3dCapacity = bytes * 2;
            SDL_GPUBufferCreateInfo bi{};
            bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            bi.size = im3dCapacity;
            im3dBuffer = SDL_CreateGPUBuffer(device, &bi);
            SDL_GPUTransferBufferCreateInfo ti{};
            ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            ti.size = im3dCapacity;
            im3dTransfer = SDL_CreateGPUTransferBuffer(device, &ti);
        }
        auto *map = static_cast<uint8_t *>(SDL_MapGPUTransferBuffer(device, im3dTransfer, true));
        std::memcpy(map, out.data(), bytes);
        SDL_UnmapGPUTransferBuffer(device, im3dTransfer);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTransferBufferLocation src{im3dTransfer, 0};
        SDL_GPUBufferRegion dst{im3dBuffer, 0, bytes};
        SDL_UploadToGPUBuffer(copy, &src, &dst, true);
        SDL_EndGPUCopyPass(copy);
        return draws;
    };

    const float lightmapScale = [] {
        const char *s = std::getenv("CWREPLAY_LIGHTMAP_SCALE");
        // 1: the cell next to the game's GS frame (2026-11-20) is closer at 1 than at 2.
        return s && *s ? static_cast<float>(std::atof(s)) : 1.f;
    }();
    // The frame's Im2D draws as triangle lists in clip space (RenderWare primitive types:
    // 1 line list, 2 polyline, 3 triangle list, 4 strip, 5 fan; lines are left out). The game
    // draws 2D in its 640x448 frame buffer's pixels.
    SDL_GPUBuffer *buffer2D = nullptr;
    SDL_GPUTransferBuffer *transfer2D = nullptr;
    Uint32 capacity2D = 0;
    struct Draw2D
    {
        uint32_t first, count;
        SDL_GPUTexture *texture;
        int mode; // 0 opaque, 1 alpha, 2 additive, 3 subtractive
        bool feedback; // samples the previous displayed frame
        uint32_t cameraIndex;
        bool clamp = false; // a picture tile (RwRasterRenderScaled): no wrap at its edges
        bool background = false; // a movie frame (record 21): drawn before everything else
        bool zTest = false, zWrite = false; // render states 6 and 8 (the 2D depth buffer)
    };
    // A raster of type camera (rwRASTERTYPECAMERA, 2) in a 2D draw is a frame buffer: in PRBR a
    // 1024x512 view of the other half of the double buffer, drawn over the whole screen at
    // alpha 155 to 199 (of 255) after the 3D: the previous frame blended over the new one.
    auto isCameraRaster = [&](uint32_t raster)
    {
        const auto it = capture.rasters.find(raster);
        return it != capture.rasters.end() && it->second.size() > 0x20 && (it->second[0x20] & 7) == 2;
    };
    // The movie frame's texture (record 21), uploaded when a frame brings new pixels.
    SDL_GPUTexture *movieTexture = nullptr;
    SDL_GPUTransferBuffer *movieTransfer = nullptr;
    uint32_t movieWidth = 0, movieHeight = 0;
    const void *movieUploaded = nullptr;
    auto uploadMovie = [&](SDL_GPUCommandBuffer *cmd, const cw::asset::CaptureFrame &f)
    {
        if (!f.movie.rgba || f.movie.rgba.get() == movieUploaded)
            return;
        const uint32_t w = f.movie.width, h = f.movie.height;
        if (f.movie.rgba->size() < 4ull * w * h)
            return;
        if (!movieTexture || w != movieWidth || h != movieHeight)
        {
            if (movieTexture)
                SDL_ReleaseGPUTexture(device, movieTexture);
            if (movieTransfer)
                SDL_ReleaseGPUTransferBuffer(device, movieTransfer);
            SDL_GPUTextureCreateInfo tci{};
            tci.type = SDL_GPU_TEXTURETYPE_2D;
            tci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
            tci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
            tci.width = w;
            tci.height = h;
            tci.layer_count_or_depth = 1;
            tci.num_levels = 1;
            movieTexture = SDL_CreateGPUTexture(device, &tci);
            SDL_GPUTransferBufferCreateInfo tbi{};
            tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            tbi.size = 4u * w * h;
            movieTransfer = SDL_CreateGPUTransferBuffer(device, &tbi);
            movieWidth = w;
            movieHeight = h;
        }
        if (!movieTexture || !movieTransfer)
            return;
        void *map = SDL_MapGPUTransferBuffer(device, movieTransfer, true);
        if (!map)
            return;
        std::memcpy(map, f.movie.rgba->data(), 4ull * w * h);
        SDL_UnmapGPUTransferBuffer(device, movieTransfer);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo src{movieTransfer, 0, w, h};
        SDL_GPUTextureRegion dst{};
        dst.texture = movieTexture;
        dst.w = w;
        dst.h = h;
        dst.d = 1;
        SDL_UploadToGPUTexture(copy, &src, &dst, false);
        SDL_EndGPUCopyPass(copy);
        movieUploaded = f.movie.rgba.get();
    };
    // In the game window: the game's overlays (the F1 menu, the F10 overlay, the FPS counter) as
    // one picture of the window's size, drawn over everything once the frame is in the target.
    SDL_GPUTexture *overlayTexture = nullptr;
    SDL_GPUTransferBuffer *overlayTransfer = nullptr;
    SDL_GPUBuffer *overlayQuad = nullptr;
    uint32_t overlayTextureWidth = 0, overlayTextureHeight = 0;
    int overlayWidth = 0, overlayHeight = 0;
    std::vector<uint8_t> overlayRgba;
    bool overlayDirty = false;
    auto drawOverlay = [&](SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *target)
    {
        if (overlayRgba.empty() || overlayWidth <= 0 || overlayHeight <= 0 ||
            overlayRgba.size() < 4ull * overlayWidth * overlayHeight)
            return;
        if (!overlayQuad)
        {
            const float quad[6][8] = {{-1, 1, 0, 0, 1, 1, 1, 1}, {1, 1, 1, 0, 1, 1, 1, 1}, {-1, -1, 0, 1, 1, 1, 1, 1},
                                      {1, 1, 1, 0, 1, 1, 1, 1}, {1, -1, 1, 1, 1, 1, 1, 1}, {-1, -1, 0, 1, 1, 1, 1, 1}};
            SDL_GPUBufferCreateInfo bci{};
            bci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            bci.size = sizeof quad;
            overlayQuad = SDL_CreateGPUBuffer(device, &bci);
            SDL_GPUTransferBufferCreateInfo tbi{};
            tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            tbi.size = sizeof quad;
            SDL_GPUTransferBuffer *t = SDL_CreateGPUTransferBuffer(device, &tbi);
            if (!overlayQuad || !t)
                return;
            std::memcpy(SDL_MapGPUTransferBuffer(device, t, false), quad, sizeof quad);
            SDL_UnmapGPUTransferBuffer(device, t);
            SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
            SDL_GPUTransferBufferLocation from{t, 0};
            SDL_GPUBufferRegion to{overlayQuad, 0, sizeof quad};
            SDL_UploadToGPUBuffer(copy, &from, &to, false);
            SDL_EndGPUCopyPass(copy);
            SDL_ReleaseGPUTransferBuffer(device, t);
        }
        const uint32_t w = static_cast<uint32_t>(overlayWidth), h = static_cast<uint32_t>(overlayHeight);
        if (overlayDirty)
        {
            if (!overlayTexture || w != overlayTextureWidth || h != overlayTextureHeight)
            {
                if (overlayTexture)
                    SDL_ReleaseGPUTexture(device, overlayTexture);
                if (overlayTransfer)
                    SDL_ReleaseGPUTransferBuffer(device, overlayTransfer);
                SDL_GPUTextureCreateInfo tci{};
                tci.type = SDL_GPU_TEXTURETYPE_2D;
                tci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
                tci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
                tci.width = w;
                tci.height = h;
                tci.layer_count_or_depth = 1;
                tci.num_levels = 1;
                overlayTexture = SDL_CreateGPUTexture(device, &tci);
                SDL_GPUTransferBufferCreateInfo tbi{};
                tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
                tbi.size = 4u * w * h;
                overlayTransfer = SDL_CreateGPUTransferBuffer(device, &tbi);
                overlayTextureWidth = w;
                overlayTextureHeight = h;
            }
            if (!overlayTexture || !overlayTransfer)
                return;
            void *map = SDL_MapGPUTransferBuffer(device, overlayTransfer, true);
            if (!map)
                return;
            std::memcpy(map, overlayRgba.data(), 4ull * w * h);
            SDL_UnmapGPUTransferBuffer(device, overlayTransfer);
            SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
            SDL_GPUTextureTransferInfo src{overlayTransfer, 0, w, h};
            SDL_GPUTextureRegion dst{};
            dst.texture = overlayTexture;
            dst.w = w;
            dst.h = h;
            dst.d = 1;
            SDL_UploadToGPUTexture(copy, &src, &dst, false);
            SDL_EndGPUCopyPass(copy);
            overlayDirty = false;
        }
        if (!overlayTexture)
            return;
        SDL_GPUColorTargetInfo ct{};
        ct.texture = target;
        ct.load_op = SDL_GPU_LOADOP_LOAD;
        ct.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
        SDL_BindGPUGraphicsPipeline(pass, pipeline2DPremul);
        SDL_GPUBufferBinding vb{overlayQuad, 0};
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        SDL_GPUTextureSamplerBinding tsb{overlayTexture, samplerClamp};
        SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
        SDL_DrawGPUPrimitives(pass, 6, 1, 0, 0);
        SDL_EndGPURenderPass(pass);
    };
    auto prepare2D = [&](SDL_GPUCommandBuffer *cmd, const cw::asset::CaptureFrame &f, float w, float h)
    {
        std::vector<Draw2D> draws;
        std::vector<float> out;
        static const bool no2D = std::getenv("CWREPLAY_NO_2D") != nullptr; // debugging
        if (no2D)
            return draws;
        const cw::asset::CaptureCamera *main = mainCamera(f);
        // A Bink movie frame (record 21): the movie player writes it into the frame buffer, under
        // anything the frame draws (the front end's menus over the world map).
        if (f.movie.rgba && movieTexture && f.movie.width > 0 && f.movie.height > 0)
        {
            Draw2D dr{static_cast<uint32_t>(out.size() / kFloats2D), 6, movieTexture, 0, false, 0, true, true};
            const float x0 = static_cast<float>(f.movie.x) / w * 2.f - 1.f;
            const float x1 = static_cast<float>(f.movie.x + static_cast<int32_t>(f.movie.width)) / w * 2.f - 1.f;
            const float y0 = 1.f - static_cast<float>(f.movie.y) / h * 2.f;
            const float y1 = 1.f - static_cast<float>(f.movie.y + static_cast<int32_t>(f.movie.height)) / h * 2.f;
            const float quad[6][4] = {{x0, y0, 0, 0}, {x1, y0, 1, 0}, {x0, y1, 0, 1},
                                      {x1, y0, 1, 0}, {x1, y1, 1, 1}, {x0, y1, 0, 1}};
            for (const auto &q : quad)
                out.insert(out.end(), {q[0], q[1], q[2], q[3], 1.f, 1.f, 1.f, 1.f, 1.f});
            draws.push_back(dr);
        }
        // Loading and briefing pictures first (the text is drawn over them): each tile's whole
        // raster stretched over its rectangle, as RwRasterRenderScaled does, opaque.
        for (const auto &rd : f.rasterDraws)
        {
            const auto t = pictureGpu.find(static_cast<uint64_t>(rd.raster) << 32 | rd.serial);
            if (t == pictureGpu.end() || !t->second || rd.w <= 0 || rd.h <= 0)
                continue;
            Draw2D dr{static_cast<uint32_t>(out.size() / kFloats2D), 0, t->second, 0, false, rd.cameraIndex, true};
            // Moved by a quarter of a game pixel, not the 3D's half: on CARE's briefing frames
            // against the game's (2x) frames, 2.83 with half a pixel, 2.57 with none, 2.21 to
            // 2.24 with an eighth to a quarter, 3.4 moved the other way.
            const float pc = 0.5f * pixelCentre;
            const float x0 = (static_cast<float>(rd.x) + pc) / w * 2.f - 1.f;
            const float x1 = (static_cast<float>(rd.x + rd.w) + pc) / w * 2.f - 1.f;
            const float y0 = 1.f - (static_cast<float>(rd.y) + pc) / h * 2.f;
            const float y1 = 1.f - (static_cast<float>(rd.y + rd.h) + pc) / h * 2.f;
            const float quad[6][4] = {{x0, y0, 0, 0}, {x1, y0, 1, 0}, {x0, y1, 0, 1},
                                      {x1, y0, 1, 0}, {x1, y1, 1, 1}, {x0, y1, 0, 1}};
            for (const auto &q : quad)
                out.insert(out.end(), {q[0], q[1], q[2], q[3], 1.f, 1.f, 1.f, 1.f, 1.f});
            dr.count = 6;
            draws.push_back(dr);
        }
        for (const auto &d2 : f.im2d)
        {
            // 2D drawn into other targets (shadow textures, 128x128) is not on the screen.
            if (main && d2.cameraIndex < f.cameras.size() &&
                (f.cameras[d2.cameraIndex].width != main->width || f.cameras[d2.cameraIndex].height != main->height))
                continue;
            const size_t n = d2.vertices.size() / 16;
            std::vector<uint32_t> order;
            if (!d2.indices.empty())
                for (uint16_t i : d2.indices)
                    order.push_back(i);
            else
                for (uint32_t i = 0; i < n; ++i)
                    order.push_back(i);
            std::vector<uint32_t> tri;
            if (d2.primitive == 3)
                tri = order;
            else if (d2.primitive == 4)
                for (size_t i = 2; i < order.size(); ++i)
                    for (uint32_t k : {order[i - 2], order[i - 1], order[i]})
                        tri.push_back(k);
            else if (d2.primitive == 5)
                for (size_t i = 2; i < order.size(); ++i)
                    for (uint32_t k : {order[0], order[i - 1], order[i]})
                        tri.push_back(k);
            // rwBLENDZERO to rwBLENDONE leaves the frame's colour as it was (BIO2's sniper scope draws
            // a black disc so, for its depth only); drawing it alpha-blended made the scope black.
            // It is kept for the 2D depth buffer (mode 4) and drawn only when that is in use.
            const bool depthOnly = d2.states[2] == 1 && d2.states[3] == 2;
            if (tri.empty())
                continue;
            // A camera texture (raster type 5) the game rendered into and the viewer did not: the
            // in-game menus' background is the 128x128 shadow target, drawn stretched and tinted.
            // Drawn white it was a purple sheet; left out, the dark backdrop shows as in the game.
            if (const auto it = capture.rasters.find(d2.raster);
                d2.raster && it != capture.rasters.end() && it->second.size() > 0x20 &&
                (it->second[0x20] & 7) == 5)
                continue;
            Draw2D dr{static_cast<uint32_t>(out.size() / kFloats2D), 0, rasterTextures.count(d2.raster) ? rasterTextures[d2.raster] : grey, 0,
                      isCameraRaster(d2.raster), d2.cameraIndex};
            if (dr.feedback && !historyValid)
                continue;
            // The frame buffer raster is larger than the picture (1024x512 for 640x448): its UVs
            // address the picture in its corner; the history texture is the picture alone.
            float uScale = 1.f, vScale = 1.f;
            if (dr.feedback)
            {
                dr.texture = history;
                const auto &raw = capture.rasters[d2.raster];
                int32_t rw = 0, rh = 0;
                std::memcpy(&rw, raw.data() + 0x0C, 4);
                std::memcpy(&rh, raw.data() + 0x10, 4);
                if (rw > 0 && rh > 0)
                {
                    uScale = static_cast<float>(rw) / w;
                    vScale = static_cast<float>(rh) / h;
                }
            }
            if (d2.raster == 0)
                dr.texture = white;
            const uint32_t src = d2.states[2], dst = d2.states[3];
            dr.mode = (src == 2 && dst == 2) ? 2 : (src == 2 && dst == 1) ? 0 : 1;
            if (d2.filterBlend == 3)
                dr.mode = 3; // CameraFilter's subtraction (GS ALPHA 0xA1): the frame minus the filter
            if (depthOnly)
                dr.mode = 4;
            dr.zTest = d2.states[0] != 0;
            dr.zWrite = d2.states[1] != 0;
            for (uint32_t k : tri)
            {
                if (k >= n)
                    continue;
                const float *v = &d2.vertices[16u * k];
                out.insert(out.end(), {(v[0] + pixelCentre) / w * 2.f - 1.f, 1.f - (v[1] + pixelCentre) / h * 2.f, v[4] * uScale, v[5] * vScale,
                                       v[8] / 255.f, v[9] / 255.f, v[10] / 255.f, v[11] / 255.f,
                                       std::clamp(1.f - v[2] / 65535.f, 0.f, 1.f)});
                ++dr.count;
            }
            draws.push_back(dr);
        }
        if (out.empty())
            return draws;
        const Uint32 bytes = static_cast<Uint32>(out.size() * sizeof(float));
        if (bytes > capacity2D)
        {
            if (buffer2D)
                SDL_ReleaseGPUBuffer(device, buffer2D);
            if (transfer2D)
                SDL_ReleaseGPUTransferBuffer(device, transfer2D);
            capacity2D = bytes * 2;
            SDL_GPUBufferCreateInfo bi{};
            bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            bi.size = capacity2D;
            buffer2D = SDL_CreateGPUBuffer(device, &bi);
            SDL_GPUTransferBufferCreateInfo ti{};
            ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            ti.size = capacity2D;
            transfer2D = SDL_CreateGPUTransferBuffer(device, &ti);
        }
        auto *map = static_cast<uint8_t *>(SDL_MapGPUTransferBuffer(device, transfer2D, true));
        std::memcpy(map, out.data(), bytes);
        SDL_UnmapGPUTransferBuffer(device, transfer2D);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTransferBufferLocation s{transfer2D, 0};
        SDL_GPUBufferRegion r{buffer2D, 0, bytes};
        SDL_UploadToGPUBuffer(copy, &s, &r, true);
        SDL_EndGPUCopyPass(copy);
        return draws;
    };

    // A frame's shadow passes, drawn before its main pass: the casters of each shadow camera
    // update (128x128, not the main camera) into a texture of their own, cleared white at full
    // alpha as the game clears its target, then the game's blur where it makes one. The game
    // reuses one target, each pass followed by its receivers; a texture per pass gives the same.
    // Returns (camera update, texture) in camera order. CWREPLAY_NO_SHADOWS leaves them out.
    struct ShadowPass
    {
        uint32_t first;        // the camera update
        SDL_GPUTexture *second; // its texture
        float centre[3];       // the first caster's bounding sphere centre
    };
    auto renderShadows = [&](SDL_GPUCommandBuffer *cmd, const cw::asset::CaptureFrame &f,
                             const std::map<uint32_t, SkinDraw> &skins) -> std::vector<ShadowPass>
    {
        std::vector<ShadowPass> out;
        static const bool noShadows = std::getenv("CWREPLAY_NO_SHADOWS") != nullptr;
        static const bool noBlur = std::getenv("CWREPLAY_NO_SHADOW_BLUR") != nullptr;
        const cw::asset::CaptureCamera *main = mainCamera(f);
        if (noShadows || !main || !vertexBuffer)
            return out;
        auto small = [&](size_t i) { return f.cameras[i].width == 128 && f.cameras[i].height == 128; };
        auto isShadow = [&](size_t i) { return small(i) && f.cameras[i].camera != main->camera; };
        for (uint32_t i = 0; i < f.cameras.size(); ++i)
        {
            if (!isShadow(i))
                continue;
            uint32_t next = i + 1;
            while (next < f.cameras.size() && !isShadow(next))
                ++next;
            // The blur: four 32-pixel strips from the main camera into the target, the target as
            // their texture at 1:1 (CAR2, PRBR, BIO1, CARE; not CAR3 or FHQ).
            size_t strips = 0;
            for (const auto &d2 : f.im2d)
                if (d2.cameraIndex > i && d2.cameraIndex < next && small(d2.cameraIndex) && d2.raster != 0)
                    ++strips;
            SDL_GPUTexture *texture = shadowTexture(out.size());
            const cw::asset::CaptureCamera &sc = f.cameras[i];
            SDL_GPUColorTargetInfo ct{};
            ct.texture = texture;
            ct.clear_color = {1, 1, 1, 1};
            ct.load_op = SDL_GPU_LOADOP_CLEAR;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
            SDL_BindGPUGraphicsPipeline(pass, pipelineCaster);
            SDL_GPUBufferBinding vb{vertexBuffer, 0};
            SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
            DrawUniforms u{};
            std::memcpy(u.right, sc.ltm + 0, 12);
            std::memcpy(u.up, sc.ltm + 4, 12);
            std::memcpy(u.at, sc.ltm + 8, 12);
            std::memcpy(u.pos, sc.ltm + 12, 12);
            u.params[0] = sc.window[0];
            u.params[1] = sc.window[1];
            u.params[3] = 20000.f;
            u.extra[0] = static_cast<float>(sc.projection);
            u.extra[1] = u.extra[2] = halfPixel(128);
            for (const auto &a : f.atomics)
            {
                if (a.cameraIndex != i)
                    continue;
                const auto l = linked.find(a.geometry);
                if (l == linked.end())
                    continue;
                std::memcpy(u.model, a.ltm, sizeof u.model);
                u.model[3] = u.model[7] = u.model[11] = 0.f;
                u.model[15] = 1.f;
                const GpuGeometry &gg = gpuGeometry[l->second];
                const auto skin = skins.find(a.atomic);
                const bool skinnedDraw = skin != skins.end() && skinBuffer;
                if (skinnedDraw)
                {
                    if (!skin->second.local)
                    {
                        std::memset(u.model, 0, sizeof u.model);
                        u.model[0] = u.model[5] = u.model[10] = u.model[15] = 1.f;
                    }
                    SDL_GPUBufferBinding sbb{skinBuffer, 0};
                    SDL_BindGPUVertexBuffers(pass, 0, &sbb, 1);
                }
                SDL_PushGPUVertexUniformData(cmd, 0, &u, sizeof u);
                for (const auto &r : gg.ranges)
                {
                    FragmentUniforms mu{};
                    std::memcpy(mu.colour, r.colour, sizeof mu.colour);
                    if (r.material < a.materialColours.size())
                        for (int c = 0; c < 4; ++c)
                            mu.colour[c] = static_cast<float>((a.materialColours[r.material] >> (8 * c)) & 0xFF) / 255.f;
                    SDL_PushGPUFragmentUniformData(cmd, 0, &mu, sizeof mu);
                    SDL_PushGPUVertexUniformData(cmd, 1, &mu, sizeof mu);
                    const uint32_t first = skinnedDraw ? skin->second.base + (r.first - gg.first) : r.first;
                    SDL_DrawGPUPrimitives(pass, r.count, 1, first, 0);
                }
                if (skinnedDraw)
                    SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
            }
            SDL_EndGPURenderPass(pass);
            // The GS samples a pixel at its whole coordinate: the strips' 1:1 copy reads each
            // pixel between four texels with bilinear filtering, a 2x2 box blur. Each set of
            // four strips is one copy: through a scratch texture, sampled half a texel up and left.
            if (strips > 0 && !noBlur)
            {
                if (!shadowQuad)
                {
                    const float h = 0.5f / 128.f;
                    const float quad[6][8] = {{-1, 1, -h, -h, 1, 1, 1, 1},    {1, 1, 1 - h, -h, 1, 1, 1, 1},
                                              {-1, -1, -h, 1 - h, 1, 1, 1, 1}, {1, 1, 1 - h, -h, 1, 1, 1, 1},
                                              {1, -1, 1 - h, 1 - h, 1, 1, 1, 1}, {-1, -1, -h, 1 - h, 1, 1, 1, 1}};
                    SDL_GPUBufferCreateInfo bi{};
                    bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
                    bi.size = sizeof quad;
                    shadowQuad = SDL_CreateGPUBuffer(device, &bi);
                    SDL_GPUTransferBufferCreateInfo ti{};
                    ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
                    ti.size = sizeof quad;
                    SDL_GPUTransferBuffer *t = SDL_CreateGPUTransferBuffer(device, &ti);
                    std::memcpy(SDL_MapGPUTransferBuffer(device, t, false), quad, sizeof quad);
                    SDL_UnmapGPUTransferBuffer(device, t);
                    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
                    SDL_GPUTransferBufferLocation s{t, 0};
                    SDL_GPUBufferRegion r{shadowQuad, 0, sizeof quad};
                    SDL_UploadToGPUBuffer(copy, &s, &r, false);
                    SDL_EndGPUCopyPass(copy);
                    SDL_ReleaseGPUTransferBuffer(device, t);
                }
                for (size_t copyIndex = 0; copyIndex < (strips + 3) / 4; ++copyIndex)
                {
                    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
                    SDL_GPUTextureLocation from{texture, 0, 0, 0, 0, 0}, to{shadowScratch, 0, 0, 0, 0, 0};
                    SDL_CopyGPUTextureToTexture(copy, &from, &to, 128, 128, 1, false);
                    SDL_EndGPUCopyPass(copy);
                    SDL_GPUColorTargetInfo bt = ct;
                    bt.load_op = SDL_GPU_LOADOP_DONT_CARE;
                    SDL_GPURenderPass *blur = SDL_BeginGPURenderPass(cmd, &bt, 1, nullptr);
                    SDL_BindGPUGraphicsPipeline(blur, pipelineShadowCopy);
                    SDL_GPUBufferBinding qb{shadowQuad, 0};
                    SDL_BindGPUVertexBuffers(blur, 0, &qb, 1);
                    SDL_GPUTextureSamplerBinding tb{shadowScratch, samplerClamp};
                    SDL_BindGPUFragmentSamplers(blur, 0, &tb, 1);
                    SDL_DrawGPUPrimitives(blur, 6, 1, 0, 0);
                    SDL_EndGPURenderPass(blur);
                }
            }
            ShadowPass sp{i, texture, {}};
            for (const auto &a : f.atomics)
                if (a.cameraIndex == i)
                {
                    std::memcpy(sp.centre, a.sphere, sizeof sp.centre);
                    break;
                }
            out.push_back(sp);
        }
        return out;
    };
    constexpr uint32_t kReceiverPipeline = 0x00b1897c; // custom B: the room again, with a shadow

    auto drawFrame = [&](SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *target, const cw::asset::CaptureFrame &f,
                         bool keepHistory = true, Uint32 targetWidth = 0, Uint32 targetHeight = 0) -> size_t
    {
        uploadMovie(cmd, f);
        const std::map<uint32_t, SkinDraw> skins = prepareSkins(cmd, f);
        const std::vector<ParticleDraw> particles = prepareParticles(cmd, f, mainCamera(f));
        const std::vector<Im3DDraw> im3dDraws = prepareIm3D(cmd, f, mainCamera(f));
        const auto *cam2D = mainCamera(f);
        const std::vector<Draw2D> draws2D =
            prepare2D(cmd, f, cam2D && cam2D->width > 0 ? static_cast<float>(cam2D->width) : 640.f,
                      cam2D && cam2D->height > 0 ? static_cast<float>(cam2D->height) : 448.f);
        const std::vector<ShadowPass> shadows = renderShadows(cmd, f, skins);
        // The shadow pass a receiver drawn in camera update `index` uses: the last one before it.
        auto shadowBefore = [&](uint32_t index) -> const ShadowPass *
        {
            const ShadowPass *found = nullptr;
            for (const auto &s : shadows)
                if (s.first < index)
                    found = &s;
            return found;
        };
        SDL_GPUColorTargetInfo colour{};
        colour.texture = scene;
        colour.clear_color = {20 / 255.f, 20 / 255.f, 30 / 255.f, 1};
        colour.load_op = SDL_GPU_LOADOP_CLEAR;
        colour.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPUDepthStencilTargetInfo ds{};
        ds.texture = depth;
        ds.clear_depth = 1;
        ds.load_op = SDL_GPU_LOADOP_CLEAR;
        ds.store_op = SDL_GPU_STOREOP_DONT_CARE;
        ds.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        ds.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        // The 2D depth buffer is used when a 2D draw tests depth after another wrote it (the HUD
        // in every level); the 2D layer of each camera pass then gets a render pass of its own on
        // it, and the 3D depth is kept across. CWREPLAY_NO_2D_DEPTH=1 draws 2D without depth.
        static const bool no2DDepth = std::getenv("CWREPLAY_NO_2D_DEPTH") != nullptr;
        bool use2DDepth = false;
        {
            bool written = false;
            for (const Draw2D &dr : draws2D)
            {
                if (dr.background)
                    continue;
                if (written && dr.zTest)
                    use2DDepth = true;
                written = written || dr.zWrite;
            }
            use2DDepth = use2DDepth && !no2DDepth;
        }
        if (use2DDepth)
            ds.store_op = SDL_GPU_STOREOP_STORE;
        bool depth2DCleared = false;
        SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &colour, 1, &ds);
        size_t drawn = 0;
        const auto *cam = mainCamera(f);
        // Everything in the game's order of camera updates: each pass's atomics (opaque, then
        // blended), particles, Im3D and 2D. The pause menu draws its background in 2D first, then
        // its panels as 3D atomics, then the text; drawing all 3D before all 2D hid the panels.
        std::set<uint32_t> passOrder;
        for (const auto &a : f.atomics)
            passOrder.insert(a.cameraIndex);
        for (const auto &pd : particles)
            passOrder.insert(pd.cameraIndex);
        for (const auto &dr : im3dDraws)
            passOrder.insert(dr.cameraIndex);
        for (const auto &dr : draws2D)
            if (!dr.background)
                passOrder.insert(dr.cameraIndex);
        std::vector<uint32_t> seenByPass[2]; // an atomic is drawn once in the view
        int lastPass = -1;
        // The movie frame under everything.
        if (buffer2D)
            for (const Draw2D &dr : draws2D)
                if (dr.background)
                {
                    SDL_GPUBufferBinding b2{buffer2D, 0};
                    SDL_BindGPUVertexBuffers(pass, 0, &b2, 1);
                    SDL_BindGPUGraphicsPipeline(pass, pipeline2DOpaque);
                    SDL_GPUTextureSamplerBinding tsb{dr.texture, samplerClamp};
                    SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
                    SDL_DrawGPUPrimitives(pass, dr.count, 1, dr.first, 0);
                }
        for (const uint32_t cameraPass : passOrder)
        {
            // The game clears the depth buffer (RwCameraClear, record 16) before its HUD weapon and
            // gas mask passes; without that the world hides BIO2's visor and scope. Restart the
            // render pass keeping the colour.
            bool clearDepth = false;
            for (uint32_t i = static_cast<uint32_t>(lastPass + 1); i <= cameraPass && i < f.cameras.size(); ++i)
                clearDepth = clearDepth || (f.cameras[i].clear & 2u) != 0;
            if (clearDepth && lastPass >= 0)
            {
                SDL_EndGPURenderPass(pass);
                SDL_GPUColorTargetInfo keep = colour;
                keep.load_op = SDL_GPU_LOADOP_LOAD;
                pass = SDL_BeginGPURenderPass(cmd, &keep, 1, &ds);
            }
            // The GS has one depth buffer: a clear empties the 2D one too.
            if (clearDepth)
                depth2DCleared = false;
            lastPass = static_cast<int>(cameraPass);
            if (cam)
            {
                SDL_BindGPUGraphicsPipeline(pass, pipeline);
                SDL_GPUBufferBinding vb{vertexBuffer, 0};
                SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
                DrawUniforms u{};
                std::memcpy(u.right, cam->ltm + 0, 12);
                std::memcpy(u.up, cam->ltm + 4, 12);
                std::memcpy(u.at, cam->ltm + 8, 12);
                std::memcpy(u.pos, cam->ltm + 12, 12);
                u.params[0] = cam->window[0];
                u.params[1] = cam->window[1];
                u.params[2] = 0.5f;
                u.params[3] = 20000.f;
                u.extra[1] = halfPixel(cam->width);
                u.extra[2] = halfPixel(cam->height);
                // Opaque pass, then the blended pass (depth tested, not written), in capture order.
                for (int blendPass = 0; blendPass < 2; ++blendPass)
                {
                    SDL_BindGPUGraphicsPipeline(pass, blendPass ? pipelineBlend : pipeline);
                    SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
                    std::vector<uint32_t> &seen = seenByPass[blendPass];
                    for (const auto &a : f.atomics)
                    {
                        if (a.cameraIndex != cameraPass)
                            continue;
                        const auto l = linked.find(a.geometry);
                        if (l == linked.end())
                            continue;
                        // The camera update this atomic was drawn in: its view and near plane. Atomics
                        // drawn into other targets (render-to-texture, shadows) are not in the view,
                        // and an atomic drawn there first (Kim's shadow pass) still counts in the view.
                        const cw::asset::CaptureCamera *ac =
                            a.cameraIndex < f.cameras.size() ? &f.cameras[a.cameraIndex] : cam;
                        // A shadow receiver: the room drawn again (an atomic drawn once otherwise),
                        // the frame times the shadow target's alpha, after the opaque draws.
                        if (a.pipeline == kReceiverPipeline && ac->width == cam->width && ac->height == cam->height)
                            if (const ShadowPass *sh = shadowBefore(a.cameraIndex))
                            {
                                if (blendPass == 1)
                                {
                                    const cw::asset::CaptureCamera &sc = f.cameras[sh->first];
                                    DrawUniforms ru{};
                                    std::memcpy(ru.right, ac->ltm + 0, 12);
                                    std::memcpy(ru.up, ac->ltm + 4, 12);
                                    std::memcpy(ru.at, ac->ltm + 8, 12);
                                    std::memcpy(ru.pos, ac->ltm + 12, 12);
                                    ru.params[0] = ac->window[0];
                                    ru.params[1] = ac->window[1];
                                    ru.params[2] = ac->nearPlane;
                                    ru.params[3] = u.params[3];
                                    ru.extra[0] = static_cast<float>(ac->projection);
                                    ru.extra[1] = halfPixel(ac->width);
                                    ru.extra[2] = halfPixel(ac->height);
                                    std::memcpy(ru.model, a.ltm, sizeof ru.model);
                                    ru.model[3] = ru.model[7] = ru.model[11] = 0.f;
                                    ru.model[15] = 1.f;
                                    ShadowUniforms su{};
                                    std::memcpy(su.right, sc.ltm + 0, 12);
                                    std::memcpy(su.up, sc.ltm + 4, 12);
                                    std::memcpy(su.at, sc.ltm + 8, 12);
                                    std::memcpy(su.pos, sc.ltm + 12, 12);
                                    su.params[0] = sc.window[0];
                                    su.params[1] = sc.window[1];
                                    su.params[2] = su.params[3] = halfPixel(128);
                                    std::memcpy(su.eye, ac->ltm + 12, 12);
                                    static const float faceRule = [] {
                                        const char *v = std::getenv("CWREPLAY_SHADOW_FACE");
                                        return v ? static_cast<float>(std::atoi(v)) : 1.f;
                                    }();
                                    su.eye[3] = faceRule;
                                    std::memcpy(su.centre, sh->centre, sizeof sh->centre);
                                    const FragmentUniforms none{};
                                    SDL_BindGPUGraphicsPipeline(pass, pipelineReceiver);
                                    SDL_PushGPUVertexUniformData(cmd, 0, &ru, sizeof ru);
                                    SDL_PushGPUVertexUniformData(cmd, 1, &none, sizeof none);
                                    SDL_PushGPUFragmentUniformData(cmd, 0, &su, sizeof su);
                                    SDL_GPUTextureSamplerBinding tb{sh->second, samplerClamp};
                                    SDL_BindGPUFragmentSamplers(pass, 0, &tb, 1);
                                    const GpuGeometry &gg = gpuGeometry[l->second];
                                    SDL_DrawGPUPrimitives(pass, gg.total, 1, gg.first, 0);
                                }
                                continue;
                            }
                        if (ac->width == cam->width && ac->height == cam->height)
                        {
                            if (std::find(seen.begin(), seen.end(), a.atomic) != seen.end())
                                continue;
                            seen.push_back(a.atomic);
                        }
                        if (blendPass == 0 && std::getenv("CWREPLAY_DEBUG"))
                            std::fprintf(stderr, "[draw] %s atomic %08x camera %u (%dx%d near %.2f far %.0f window %.3f)%s\n",
                                         l->second->asset.c_str(), a.atomic, a.cameraIndex, ac->width, ac->height,
                                         ac->nearPlane, ac->farPlane, ac->window[0],
                                         ac->width != cam->width || ac->height != cam->height ? " skipped" : "");
                        if (ac->width != cam->width || ac->height != cam->height)
                            continue;
                        std::memcpy(u.right, ac->ltm + 0, 12);
                        std::memcpy(u.up, ac->ltm + 4, 12);
                        std::memcpy(u.at, ac->ltm + 8, 12);
                        std::memcpy(u.pos, ac->ltm + 12, 12);
                        u.params[0] = ac->window[0];
                        u.params[1] = ac->window[1];
                        u.params[2] = ac->nearPlane;
                    u.extra[0] = static_cast<float>(ac->projection); u.extra[1] = halfPixel(ac->width); u.extra[2] = halfPixel(ac->height);
                        const float nearPlane = ac->nearPlane > 0.f ? ac->nearPlane : 0.05f;
                        // RwMatrix rows (right, up, at, pos) with flags/pad in each w: a mat4 whose
                        // columns are those rows, with the last row 0 0 0 1.
                        std::memcpy(u.model, a.ltm, sizeof u.model);
                        u.model[3] = u.model[7] = u.model[11] = 0.f;
                        u.model[15] = 1.f;
                        const GpuGeometry &gg = gpuGeometry[l->second];
                        const auto skin = skins.find(a.atomic);
                        const bool skinnedDraw = skin != skins.end() && skinBuffer;
                        if (skinnedDraw)
                        {
                            if (!skin->second.local)
                            {
                                std::memset(u.model, 0, sizeof u.model);
                                u.model[0] = u.model[5] = u.model[10] = u.model[15] = 1.f;
                            }
                            SDL_GPUBufferBinding sbb{skinBuffer, 0};
                            SDL_BindGPUVertexBuffers(pass, 0, &sbb, 1);
                        }
                        // The game's blend for this atomic (captured render states, version 2):
                        // rwBLENDONE / rwBLENDONE is additive. Otherwise a material with alpha below
                        // 1 is alpha blended and the rest opaque.
                        const bool additive = a.hasStates && a.states[2] == 2 && a.states[3] == 2;
                        bool pushed = false;
                        FragmentUniforms lights{};
                        fillLights(lights, f, a.lightSet);
                        // RenderWare fog: render state 14 on, colour from state 15, from the camera's
                        // fog plane to its far plane. Not on anywhere in PRBR (2026-11-20). The colour
                        // is RWRGBALONG: a << 24 | r << 16 | g << 8 | b (WIN2's 0x0f0f19 is dark blue).
                        static const bool noFog = std::getenv("CWREPLAY_NO_FOG") != nullptr; // debugging
                        if (a.hasStates && a.states[5] != 0 && !noFog)
                        {
                            for (int c = 0; c < 3; ++c)
                                lights.fog[c] = static_cast<float>((a.states[6] >> (16 - 8 * c)) & 0xFF) / 255.f;
                            lights.fog[3] = 1.f;
                            lights.fogRange[0] = ac->fogPlane;
                            lights.fogRange[1] = ac->farPlane;
                        }
                        // Rooms (the subtracted lightmap pass) light from VU1 (record 19) where the
                        // capture has it; CWREPLAY_ROOM_RW_LIGHTS keeps the world's lights.
                        static const bool roomRwLights = std::getenv("CWREPLAY_ROOM_RW_LIGHTS") != nullptr;
                        FragmentUniforms roomLights = lights;
                        const bool vuRoom = !roomRwLights && a.vuLights >= 0 && static_cast<size_t>(a.vuLights) < f.vuLights.size();
                        if (vuRoom)
                            fillVuLights(roomLights, f.vuLights[static_cast<size_t>(a.vuLights)]);
                        for (const auto &r : gg.ranges)
                        {
                            // The material's texture as the captured geometry names it, then as it
                            // is this frame where the game swapped it (version 4).
                            SDL_GPUTexture *texture = r.texture;
                            if (const auto cg = capture.geometries.find(a.geometry); cg != capture.geometries.end() &&
                                                                                      r.material < cg->second.materials.size())
                            {
                                std::string key = cg->second.materials[r.material];
                                for (char &ch : key)
                                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                                if (const auto it = gpuTextures.find(key); !key.empty() && it != gpuTextures.end() && it->second)
                                    texture = it->second;
                            }
                            if (r.material < a.materialRasters.size())
                                if (const auto it = rasterTextures.find(a.materialRasters[r.material]);
                                    it != rasterTextures.end() && it->second && it->second != grey)
                                    texture = it->second;
                            bool blendNow = r.blend;
                            if (r.material < a.materialColours.size())
                                blendNow = (a.materialColours[r.material] >> 24) < 253u;
                            // The game's alpha blend (SRCALPHA, INVSRCALPHA) on a texture with alpha
                            // blends, except on rooms with a shade map, whose texture alpha weights
                            // the shading (R6). The pause menu's panels are such a blend.
                            const bool alphaStates = a.hasStates && a.states[2] == 5 && a.states[3] == 6;
                            if (alphaStates && !r.lightmap && textureHasAlpha.count(texture) && textureHasAlpha[texture])
                                blendNow = true;
                            const int mode = additive ? 2 : blendNow ? 1 : 0;
                            // An additive MatFX dual pass is drawn with the blended atomics, after
                            // the material's own pass (CAR3's DustSphere: the base pass at alpha 0
                            // leaves the frame as it was, the dual pass adds its AmbientDust).
                            static const bool noAdditiveDual = std::getenv("CWREPLAY_NO_ADDITIVE_DUAL") != nullptr;
                            const bool dualNow = blendPass == 1 && r.additiveDual && !noAdditiveDual;
                            const bool baseNow = (mode != 0) == (blendPass == 1);
                            if (!baseNow && !dualNow)
                                continue;
                            if (baseNow && blendPass == 1)
                                SDL_BindGPUGraphicsPipeline(pass, mode == 2 ? pipelineAdd : pipelineBlend);
                            else if (baseNow)
                                SDL_BindGPUGraphicsPipeline(pass, !a.hasStates      ? pipeline
                                                                  : a.states[0] == 0 ? pipelineNoTest
                                                                  : a.states[1] == 0 ? pipelineNoWrite
                                                                                     : pipeline);
                            if (!pushed)
                            {
                                SDL_PushGPUVertexUniformData(cmd, 0, &u, sizeof u);
                                pushed = true;
                            }
                            FragmentUniforms mu = vuRoom && r.lightmap && lightmapSubtract ? roomLights : lights;
                            std::memcpy(mu.colour, r.colour, sizeof mu.colour);
                            // The material's colour as the game had it this frame (version 4).
                            if (r.material < a.materialColours.size())
                                for (int c = 0; c < 4; ++c)
                                    mu.colour[c] = static_cast<float>((a.materialColours[r.material] >> (8 * c)) & 0xFF) / 255.f;
                            mu.mode[0] = r.lightmap ? lightmapScale : 0.f;
                            if (r.lightmap && lightmapSubtract)
                                mu.mode[0] = -lightmapScale;
                            mu.mode[1] = mode != 0 ? 1.f : 0.f;
                            mu.mode[2] = r.cutout ? 1.f : 0.f;
                            // Rooms (custom A) draw their base pass with TEST 0x5000d: alpha
                            // GREATER than 0, failing pixels discarded. FHQ1's stair grating
                            // (SkankyGrate01, three quarters of its texels at alpha 0, the wires
                            // at 12 to 16 of 255) was dropped whole by the 0.25 cut above.
                            static const bool roomCut = std::getenv("CWREPLAY_NO_ROOM_CUTOUT") == nullptr;
                            if (r.lightmap && lightmapSubtract && roomCut)
                                mu.mode[2] = 2.f;
                            mu.mode[3] = nearPlane;
                            static const bool noEnv = std::getenv("CWREPLAY_NO_ENVMAP") != nullptr;
                            mu.env[0] = r.envMap && !r.lightmap && !noEnv ? r.envCoefficient : 0.f;
                            static const bool noRoomLight = std::getenv("CWREPLAY_NO_ROOM_LIGHT") != nullptr;
                            mu.env[1] = noRoomLight ? 0.f : 1.f;
                            static const bool noRoomColour = std::getenv("CWREPLAY_NO_ROOM_COLOUR") != nullptr;
                            mu.env[3] = noRoomColour ? 0.f : 1.f;
                            if (!gg.lit && mu.lighting[0] < 1.5f)
                                mu.lighting[0] = 0.f;
                            mu.lighting[1] = gg.prelit ? 1.f : 0.f;
                            // Additive atomics truncate to 8 bits as the GS does (the particles'
                            // rule; PRBR 4.5 to 4.3, WIN2 2.4 to 2.3). A material with an additive
                            // dual pass (the DustSphere) takes the GS's vertex colour as well
                            // (env.z 3: prelit x material colour in whole 1/128 steps, truncated
                            // again per pixel): its vertex colours are 0 to 2 of 128, about 1 a
                            // pass on the GS, 2 unrounded. On PRBR's prelit light beams env.z 3
                            // scored worse (4.6) than the plain truncation, so it is kept to these.
                            static const bool addTrunc = std::getenv("CWREPLAY_NO_ADD_TRUNC") == nullptr;
                            const bool gsVertexColour = r.additiveDual && mu.lighting[0] < 0.5f && gg.prelit;
                            if (mode == 2 && gsTruncate && addTrunc)
                                mu.env[2] = gsVertexColour ? 3.f : 1.f;
                            // RenderWare's cull mode (render state 20, 2: cull back faces) on an
                            // atomic of the plain pipelines: FHQ1's arched windows are two layers of
                            // DirtyGlass facing opposite ways, additive; the game draws the near
                            // one only. CWREPLAY_CULL=0 draws both, 1 or 2 picks the winding.
                            static const int cullWinding = [] {
                                const char *c = std::getenv("CWREPLAY_CULL");
                                return c ? std::atoi(c) : 1;
                            }();
                            if (cullWinding && a.hasStates && a.states[7] == 2u &&
                                (a.pipeline == 0x00b18774u || a.pipeline == 0x00b187a8u))
                                mu.counts[2] = static_cast<float>(cullWinding);
                            mu.lighting[2] = r.surface[0];
                            mu.lighting[3] = r.surface[2];
                            // The material's MatFX UV transform this frame (record 20): FHQ2's
                            // ElectricSpark scrolls its texture out along the rays.
                            static const bool noUvTransform = std::getenv("CWREPLAY_NO_UV_TRANSFORM") != nullptr;
                            if (!noUvTransform && r.material < a.uvTransformOn.size() && a.uvTransformOn[r.material])
                            {
                                const float *m = &a.uvTransforms[6 * r.material];
                                mu.uvx[0] = m[0], mu.uvx[1] = m[2], mu.uvx[2] = m[4];
                                mu.uvy[0] = m[1], mu.uvy[1] = m[3], mu.uvy[2] = m[5], mu.uvy[3] = 1.f;
                            }
                            static const bool debugRanges = [] {
                                const char *d = std::getenv("CWREPLAY_DEBUG");
                                return d && std::string(d) == "2";
                            }();
                            if (debugRanges)
                                std::fprintf(stderr,
                                             "[range] %s material %u (%s): mode %d lightmap %s colour %.2f %.2f %.2f %.2f lighting %.0f dirs %.0f points %.0f set %d vu %d\n",
                                             l->second->asset.c_str(), r.material,
                                             r.material < l->second->materials.size() ? l->second->materials[r.material].c_str() : "",
                                             mode,
                                             r.lightmap && r.material < l->second->lightmaps.size() ? l->second->lightmaps[r.material].c_str() : "no",
                                             mu.colour[0], mu.colour[1], mu.colour[2], mu.colour[3], mu.lighting[0], mu.counts[0], mu.counts[1], a.lightSet, vuRoom && r.lightmap && lightmapSubtract ? a.vuLights : -1);
                            SDL_PushGPUFragmentUniformData(cmd, 0, &mu, sizeof mu);
                            SDL_PushGPUVertexUniformData(cmd, 1, &mu, sizeof mu);
                            SDL_GPUTextureSamplerBinding tsb[2]{{texture, sampler},
                                                                {r.lightmap ? r.lightmap : r.envMap ? r.envMap : grey, sampler}};
                            SDL_BindGPUFragmentSamplers(pass, 0, tsb, 2);
                            const uint32_t first = skinnedDraw ? skin->second.base + (r.first - gg.first) : r.first;
                            if (baseNow)
                                SDL_DrawGPUPrimitives(pass, r.count, 1, first, 0);
                            if (dualNow)
                            {
                                // Sky2 draws it as the GS's Cs + Cd (FIX 0x80): the dual texture
                                // times the material colour, alpha ignored, without fog (FGE clear
                                // on the GS). The dual pass's own UV transform is not captured;
                                // the base pass's is used.
                                FragmentUniforms du = mu;
                                du.mode[0] = 0.f;
                                du.mode[1] = 1.f;
                                du.mode[2] = 0.f;
                                du.env[0] = 0.f;
                                du.env[2] = !gsTruncate ? 0.f : gsVertexColour ? 3.f : 1.f;
                                du.fog[3] = 0.f;
                                SDL_BindGPUGraphicsPipeline(pass, pipelineAdd);
                                SDL_PushGPUFragmentUniformData(cmd, 0, &du, sizeof du);
                                SDL_PushGPUVertexUniformData(cmd, 1, &du, sizeof du);
                                SDL_GPUTextureSamplerBinding dsb[2]{{r.additiveDual, sampler}, {grey, sampler}};
                                SDL_BindGPUFragmentSamplers(pass, 0, dsb, 2);
                                SDL_DrawGPUPrimitives(pass, r.count, 1, first, 0);
                            }
                        }
                        if (skinnedDraw)
                            SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
                        if (blendPass == 0)
                            ++drawn;
                    }
                }
            }
            // Particles after the blended atomics: depth tested, not written, unlit, coloured per
            // particle.
            if (cam && !particles.empty() && particleBuffer)
            {
                SDL_GPUBufferBinding pb{particleBuffer, 0};
                for (const ParticleDraw &pd : particles)
                {
                    if (pd.cameraIndex != cameraPass)
                        continue;
                    const cw::asset::CaptureCamera *ac = pd.cameraIndex < f.cameras.size() ? &f.cameras[pd.cameraIndex] : cam;
                    DrawUniforms u{};
                    u.model[0] = u.model[5] = u.model[10] = u.model[15] = 1.f;
                    std::memcpy(u.right, ac->ltm + 0, 12);
                    std::memcpy(u.up, ac->ltm + 4, 12);
                    std::memcpy(u.at, ac->ltm + 8, 12);
                    std::memcpy(u.pos, ac->ltm + 12, 12);
                    u.params[0] = ac->window[0];
                    u.params[1] = ac->window[1];
                    u.params[2] = ac->nearPlane;
                    u.extra[0] = static_cast<float>(ac->projection); u.extra[1] = halfPixel(ac->width); u.extra[2] = halfPixel(ac->height);
                    u.params[3] = 20000.f;
                    SDL_BindGPUGraphicsPipeline(pass, pd.subtract ? pipelineSub : pd.additive ? pipelineAdd : pipelineBlend);
                    SDL_BindGPUVertexBuffers(pass, 0, &pb, 1);
                    SDL_PushGPUVertexUniformData(cmd, 0, &u, sizeof u);
                    FragmentUniforms mu{};
                    mu.colour[0] = mu.colour[1] = mu.colour[2] = mu.colour[3] = 1.f;
                    mu.mode[1] = 1.f;
                    mu.mode[3] = ac->nearPlane > 0.f ? ac->nearPlane : 0.05f;
                    mu.lighting[1] = 1.f;
                    mu.env[2] = !gsTruncate ? 0.f : pd.additive ? 1.f : 2.f;
                    SDL_PushGPUFragmentUniformData(cmd, 0, &mu, sizeof mu);
                    SDL_PushGPUVertexUniformData(cmd, 1, &mu, sizeof mu);
                    SDL_GPUTextureSamplerBinding tsb[2]{{pd.texture, sampler}, {grey, sampler}};
                    SDL_BindGPUFragmentSamplers(pass, 0, tsb, 2);
                    SDL_DrawGPUPrimitives(pass, pd.count, 1, pd.first, 0);
                }
            }
            // Im3D after the particles, in the game's order, with the vertex colours.
            if (cam && !im3dDraws.empty() && im3dBuffer)
            {
                SDL_GPUBufferBinding ib{im3dBuffer, 0};
                for (const Im3DDraw &dr : im3dDraws)
                {
                    if (dr.cameraIndex != cameraPass)
                        continue;
                    const cw::asset::CaptureCamera *ac = dr.cameraIndex < f.cameras.size() ? &f.cameras[dr.cameraIndex] : cam;
                    DrawUniforms u{};
                    u.model[0] = u.model[5] = u.model[10] = u.model[15] = 1.f;
                    std::memcpy(u.right, ac->ltm + 0, 12);
                    std::memcpy(u.up, ac->ltm + 4, 12);
                    std::memcpy(u.at, ac->ltm + 8, 12);
                    std::memcpy(u.pos, ac->ltm + 12, 12);
                    u.params[0] = ac->window[0];
                    u.params[1] = ac->window[1];
                    u.params[2] = ac->nearPlane;
                    u.extra[0] = static_cast<float>(ac->projection); u.extra[1] = halfPixel(ac->width); u.extra[2] = halfPixel(ac->height);
                    u.params[3] = 20000.f;
                    SDL_BindGPUGraphicsPipeline(pass, dr.mode == 3   ? pipelineSub
                                                      : dr.mode == 2 ? pipelineAdd
                                                      : dr.mode == 1 ? pipelineBlend
                                                                     : pipeline);
                    SDL_BindGPUVertexBuffers(pass, 0, &ib, 1);
                    SDL_PushGPUVertexUniformData(cmd, 0, &u, sizeof u);
                    FragmentUniforms mu{};
                    mu.colour[0] = mu.colour[1] = mu.colour[2] = mu.colour[3] = 1.f;
                    mu.mode[1] = dr.mode != 0 ? 1.f : 0.f;
                    mu.mode[3] = ac->nearPlane > 0.f ? ac->nearPlane : 0.05f;
                    mu.lighting[1] = 1.f;
                    SDL_PushGPUFragmentUniformData(cmd, 0, &mu, sizeof mu);
                    SDL_PushGPUVertexUniformData(cmd, 1, &mu, sizeof mu);
                    SDL_GPUTextureSamplerBinding tsb[2]{{dr.texture, dr.clamp ? samplerClamp : sampler}, {grey, sampler}};
                    SDL_BindGPUFragmentSamplers(pass, 0, tsb, 2);
                    SDL_DrawGPUPrimitives(pass, dr.count, 1, dr.first, 0);
                }
            }
            // The 2D layer over the 3D, in the game's order.
            const bool any2D = std::any_of(draws2D.begin(), draws2D.end(), [&](const Draw2D &dr)
                                           { return dr.cameraIndex == cameraPass && !dr.background; });
            if (any2D && buffer2D)
            {
                if (use2DDepth)
                {
                    SDL_EndGPURenderPass(pass);
                    SDL_GPUColorTargetInfo keep = colour;
                    keep.load_op = SDL_GPU_LOADOP_LOAD;
                    SDL_GPUDepthStencilTargetInfo ds2 = ds;
                    ds2.texture = depth2D;
                    ds2.load_op = depth2DCleared ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
                    ds2.store_op = SDL_GPU_STOREOP_STORE;
                    depth2DCleared = true;
                    pass = SDL_BeginGPURenderPass(cmd, &keep, 1, &ds2);
                }
                SDL_GPUBufferBinding b2{buffer2D, 0};
                SDL_BindGPUVertexBuffers(pass, 0, &b2, 1);
                for (const Draw2D &dr : draws2D)
                {
                    if (dr.cameraIndex != cameraPass || dr.background)
                        continue;
                    if (use2DDepth)
                        SDL_BindGPUGraphicsPipeline(pass, pipeline2DZ[dr.mode][dr.zTest ? 1 : 0][dr.zWrite ? 1 : 0]);
                    else if (dr.mode == 4)
                        continue;
                    else
                        SDL_BindGPUGraphicsPipeline(pass, dr.mode == 3   ? pipeline2DSub
                                                          : dr.mode == 2 ? pipeline2DAdd
                                                          : dr.mode == 1 ? pipeline2DBlend
                                                                         : pipeline2DOpaque);
                    SDL_GPUTextureSamplerBinding tsb{dr.texture, dr.clamp ? samplerClamp : sampler};
                    SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
                    SDL_DrawGPUPrimitives(pass, dr.count, 1, dr.first, 0);
                }
                if (use2DDepth)
                {
                    // Back to the 3D depth for the next camera pass.
                    SDL_EndGPURenderPass(pass);
                    SDL_GPUColorTargetInfo keep = colour;
                    keep.load_op = SDL_GPU_LOADOP_LOAD;
                    SDL_GPUDepthStencilTargetInfo ds3 = ds;
                    ds3.load_op = SDL_GPU_LOADOP_LOAD;
                    pass = SDL_BeginGPURenderPass(cmd, &keep, 1, &ds3);
                }
            }
        }
        SDL_EndGPURenderPass(pass);
        // Show the scene and keep it as the next frame's history.
        SDL_GPUBlitInfo blit{};
        blit.source.texture = scene;
        blit.source.w = static_cast<Uint32>(width);
        blit.source.h = static_cast<Uint32>(height);
        blit.destination.texture = target;
        blit.destination.w = targetWidth ? targetWidth : static_cast<Uint32>(width);
        blit.destination.h = targetHeight ? targetHeight : static_cast<Uint32>(height);
        blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
        blit.filter = targetWidth ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
        SDL_BlitGPUTexture(cmd, &blit);
        if (!keepHistory)
            return drawn;
        SDL_GPUCopyPass *keep = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureLocation from{scene, 0, 0, 0, 0, 0};
        SDL_GPUTextureLocation to{history, 0, 0, 0, 0, 0};
        SDL_CopyGPUTextureToTexture(keep, &from, &to, static_cast<Uint32>(width), static_cast<Uint32>(height), 1, false);
        SDL_EndGPUCopyPass(keep);
        historyValid = true;
        return drawn;
    };

    // R5: the view between two game frames, Burnout 3 Native's way: one frame behind, the
    // previous frame moving toward the newest as time passes. Cameras (same camera, same target)
    // and atomics (same address) and skin hierarchies (same address and size) are interpolated;
    // a jump over 300 units is a cut and is not. Particles, lights and 2D are the newest frame's.
    auto interpolate = [](const cw::asset::CaptureFrame &a, const cw::asset::CaptureFrame &b, float t)
    {
        cw::asset::CaptureFrame f = b;
        auto lerp = [t](const float *x, const float *y, float *out, int n)
        {
            for (int i = 0; i < n; ++i)
                out[i] = x[i] + (y[i] - x[i]) * t;
        };
        auto jump = [](const float *x, const float *y)
        {
            const float dx = x[12] - y[12], dy = x[13] - y[13], dz = x[14] - y[14];
            return dx * dx + dy * dy + dz * dz > 300.f * 300.f;
        };
        for (size_t i = 0; i < f.cameras.size() && i < a.cameras.size(); ++i)
        {
            auto &c = f.cameras[i];
            const auto &p = a.cameras[i];
            if (p.camera != c.camera || p.width != c.width || p.height != c.height || jump(p.ltm, b.cameras[i].ltm))
                continue;
            lerp(p.ltm, b.cameras[i].ltm, c.ltm, 16);
            for (int row = 0; row < 3; ++row)
            {
                float *r = c.ltm + 4 * row;
                const float len = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
                if (len > 1e-6f)
                    r[0] /= len, r[1] /= len, r[2] /= len;
            }
        }
        std::unordered_map<uint32_t, const cw::asset::CaptureAtomic *> previous;
        for (const auto &x : a.atomics)
            previous.emplace(x.atomic, &x);
        for (size_t i = 0; i < f.atomics.size(); ++i)
        {
            const auto it = previous.find(f.atomics[i].atomic);
            if (it == previous.end() || jump(it->second->ltm, b.atomics[i].ltm))
                continue;
            lerp(it->second->ltm, b.atomics[i].ltm, f.atomics[i].ltm, 16);
            lerp(it->second->sphere, b.atomics[i].sphere, f.atomics[i].sphere, 4);
            if (it->second->morphWeights.size() == b.atomics[i].morphWeights.size() && !b.atomics[i].morphWeights.empty())
                lerp(it->second->morphWeights.data(), b.atomics[i].morphWeights.data(), f.atomics[i].morphWeights.data(),
                     static_cast<int>(b.atomics[i].morphWeights.size()));
        }
        for (auto &[address, h] : f.hierarchies)
        {
            const auto it = a.hierarchies.find(address);
            if (it == a.hierarchies.end() || it->second.matrices.size() != h.matrices.size())
                continue;
            const auto &bh = b.hierarchies.at(address);
            lerp(it->second.matrices.data(), bh.matrices.data(), h.matrices.data(), static_cast<int>(h.matrices.size()));
            lerp(it->second.parentLtm, bh.parentLtm, h.parentLtm, 16);
        }
        return f;
    };
    // The frame to show now in live mode, and whether it is the first draw of a new game frame.
    auto liveView = [&]() -> cw::asset::CaptureFrame
    {
        if (capture.frames.size() < 2 || liveFrames.size() < 2)
            return capture.frames.back();
        const double gap = std::clamp((liveFrames[1].micros - liveFrames[0].micros) / 1e6, 1.0 / 120, 0.25);
        const double since = (SDL_GetTicksNS() - liveFrames[1].arrivedNs) / 1e9;
        const float t = static_cast<float>(std::clamp(since / gap, 0.0, 1.0));
        return interpolate(capture.frames[0], capture.frames[1], t);
    };

    // --frames all (or a,b,c) with --offscreen OUT_%d.bmp: one BMP per captured frame.
    std::vector<size_t> offscreenFrames;
    if (!o.offscreen.empty() && o.live.empty())
        offscreenFrames.push_back(current);
    if (!o.offscreen.empty() && !o.frames.empty())
    {
        offscreenFrames.clear();
        for (size_t i = 0; i < capture.frames.size(); ++i)
        {
            // Frames during a Bink movie: the game's frame dumps are black there (the movie goes
            // straight into the frame buffer), so scoring leaves them out. CWREPLAY_MOVIES=1
            // renders them (record 21 carries the movie).
            static const bool movies = std::getenv("CWREPLAY_MOVIES") != nullptr;
            if (capture.frames[i].moviePlaying && !(movies && capture.frames[i].movie.rgba))
                continue;
            const std::string id = std::to_string(capture.frames[i].frame);
            if (o.runs && i + 1 < capture.frames.size() && capture.frames[i + 1].frame == capture.frames[i].frame + 1)
                continue; // a lead-in frame
            if (o.frames == "all" || ("," + o.frames + ",").find("," + id + ",") != std::string::npos)
                offscreenFrames.push_back(i);
        }
    }
    // Draws a frame into the offscreen target and saves it. `prime` first draws it once so the
    // post pass's history is the frame itself (a lone captured frame has no previous frame);
    // live mode has drawn every frame before and does not prime.
    auto saveFrame = [&](const cw::asset::CaptureFrame &f, const std::string &suffix, bool prime, bool keepHistory)
    {
        std::string path = o.offscreen;
        if (const size_t at = path.find("%d"); at != std::string::npos)
            path.replace(at, 2, std::to_string(f.frame) + suffix);
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
        if (prime)
        {
            // The priming draw leaves the post pass out: its history would be the frame saved
            // before (30 game frames earlier in a sweep), which ghosted into this one (PRBR 2460).
            historyValid = false;
            drawFrame(cmd, offscreen, f);
            // In the game the post pass blends the frame before, which blended the one before
            // it: the softness (and a drift of up to a pixel, from its UVs running 0.5 to 639.5
            // over 640 pixels) builds up over frames. A lone frame builds it by drawing itself
            // again a few times; at alpha 199 of 255, 12 passes leave 5% of the start.
            static const int passes = std::getenv("CWREPLAY_PRIME_PASSES") ? std::atoi(std::getenv("CWREPLAY_PRIME_PASSES")) : 12;
            const bool feedback = std::any_of(f.im2d.begin(), f.im2d.end(),
                                              [&](const auto &d2) { return isCameraRaster(d2.raster); });
            for (int k = 0; feedback && k < passes; ++k)
                drawFrame(cmd, offscreen, f);
        }
        const size_t drawn = drawFrame(cmd, offscreen, f, keepHistory);
        // Checks: CWREPLAY_OVERLAY=FILE.rgba with CWREPLAY_OVERLAY_SIZE=WxH draws a game window
        // overlay picture (as CW_OVERLAY_DUMP saves them) over the frame, as in the game window.
        static const bool overlayLoaded = [&] {
            const char *path = std::getenv("CWREPLAY_OVERLAY");
            const char *size = std::getenv("CWREPLAY_OVERLAY_SIZE");
            if (!path || !size || std::sscanf(size, "%dx%d", &overlayWidth, &overlayHeight) != 2)
                return false;
            std::ifstream in(path, std::ios::binary);
            overlayRgba.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            overlayDirty = true;
            return true;
        }();
        if (overlayLoaded)
            drawOverlay(cmd, offscreen);
        SDL_GPUTransferBufferCreateInfo tbi{};
        tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        tbi.size = static_cast<Uint32>(width * height * 4);
        SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(device, &tbi);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureRegion region{};
        region.texture = offscreen;
        region.w = static_cast<Uint32>(width);
        region.h = static_cast<Uint32>(height);
        region.d = 1;
        SDL_GPUTextureTransferInfo info{tb, 0, 0, 0};
        SDL_DownloadFromGPUTexture(copy, &region, &info);
        SDL_EndGPUCopyPass(copy);
        SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        SDL_WaitForGPUFences(device, true, &fence, 1);
        SDL_ReleaseGPUFence(device, fence);
        const auto *map = static_cast<const uint8_t *>(SDL_MapGPUTransferBuffer(device, tb, false));
        std::vector<uint8_t> rgba(map, map + tbi.size);
        SDL_UnmapGPUTransferBuffer(device, tb);
        SDL_ReleaseGPUTransferBuffer(device, tb);
        writeBmp(path, width, height, rgba);
        std::printf("frame %llu: %zu atomics drawn -> %s (%dx%d)\n", static_cast<unsigned long long>(f.frame), drawn,
                    path.c_str(), width, height);
    };
    auto renderToFile = [&](size_t index) { saveFrame(capture.frames[index], "", true, true); };
    if (!o.between.empty() && !o.offscreen.empty())
    {
        // A check of the live interpolation on a file capture: A, B and the view between.
        unsigned long long fa = 0, fb = 0;
        float t = 0.5f;
        if (std::sscanf(o.between.c_str(), "%llu,%llu,%f", &fa, &fb, &t) != 3)
            fail("--interpolate A,B,T");
        const cw::asset::CaptureFrame *a = nullptr, *b = nullptr;
        for (const auto &f : capture.frames)
        {
            if (f.frame == fa)
                a = &f;
            if (f.frame == fb)
                b = &f;
        }
        if (!a || !b)
            fail("--interpolate: no such frames in the capture");
        const cw::asset::CaptureFrame m = interpolate(*a, *b, t);
        const auto *ca = mainCamera(*a), *cb = mainCamera(*b), *cm = mainCamera(m);
        if (ca && cb && cm)
            std::printf("camera position: A (%.1f %.1f %.1f), B (%.1f %.1f %.1f), between (%.1f %.1f %.1f)\n", ca->ltm[12],
                        ca->ltm[13], ca->ltm[14], cb->ltm[12], cb->ltm[13], cb->ltm[14], cm->ltm[12], cm->ltm[13],
                        cm->ltm[14]);
        saveFrame(*a, "_a", true, true);
        saveFrame(m, "_between", true, true);
        saveFrame(*b, "_b", true, true);
        return 0;
    }
    // A lead-in frame: drawn into the history, not saved.
    auto drawOnly = [&](const cw::asset::CaptureFrame &f, bool prime)
    {
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
        if (prime)
        {
            historyValid = false;
            drawFrame(cmd, offscreen, f);
            static const int passes = std::getenv("CWREPLAY_PRIME_PASSES") ? std::atoi(std::getenv("CWREPLAY_PRIME_PASSES")) : 12;
            const bool feedback = std::any_of(f.im2d.begin(), f.im2d.end(),
                                              [&](const auto &d2) { return isCameraRaster(d2.raster); });
            for (int k = 0; feedback && k < passes; ++k)
                drawFrame(cmd, offscreen, f);
        }
        drawFrame(cmd, offscreen, f, true);
        SDL_SubmitGPUCommandBuffer(cmd);
    };
    for (size_t index : offscreenFrames)
    {
        size_t first = index;
        while (o.runs && first > 0 && capture.frames[first - 1].frame + 1 == capture.frames[first].frame &&
               !capture.frames[first - 1].moviePlaying)
            --first;
        if (first == index)
        {
            renderToFile(index);
            continue;
        }
        for (size_t k = first; k < index; ++k)
            drawOnly(capture.frames[k], k == first);
        saveFrame(capture.frames[index], "", false, true);
    }
    // --follow with --offscreen: keep reading while the game writes; every 10 s draw the newest
    // complete frame; stop when the file has not grown for 10 s (a check of the live path).
    if (o.follow && !o.offscreen.empty())
    {
        Uint64 lastGrowth = SDL_GetTicks(), lastShot = 0;
        size_t lastShotFrame = static_cast<size_t>(-1);
        while (SDL_GetTicks() - lastGrowth < 10000)
        {
            if (reader.poll(capture) > 0)
            {
                lastGrowth = SDL_GetTicks();
                linkNew();
                uploadPending();
            }
            if (SDL_GetTicks() - lastShot >= 10000 && capture.frames.size() >= 2 &&
                capture.frames.size() - 2 != lastShotFrame)
            {
                lastShot = SDL_GetTicks();
                lastShotFrame = capture.frames.size() - 2;
                renderToFile(lastShotFrame);
            }
            SDL_Delay(100);
        }
        std::printf("follow: %zu frames read, %zu geometries linked, %zu textures\n", capture.frames.size(),
                    linked.size(), textureUploads.size());
    }
    // --live with --offscreen: read the ring as fast as frames come; every 10 s save the newest
    // frame; stop when no frame has come for 60 s (loading screens draw nothing). Prints what the
    // link delivered.
    if (!o.live.empty() && !o.offscreen.empty())
    {
        Uint64 lastFrame = SDL_GetTicks(), lastShot = 0, start = SDL_GetTicks();
        uint64_t firstSequence = liveFrames.empty() ? 0 : liveFrames.back().sequence, lastSequence = firstSequence;
        while (SDL_GetTicks() - lastFrame < 60000)
        {
            if (pollLive())
            {
                lastFrame = SDL_GetTicks();
                lastSequence = liveFrames.back().sequence;
                linkNew();
                uploadPending();
                // Every frame is drawn (the post pass's history is the frame before, as in the
                // game); every 10 s the newest is saved, with the view halfway from the frame
                // before (the interpolation, drawn without touching the history).
                if (SDL_GetTicks() - lastShot >= 10000)
                {
                    lastShot = SDL_GetTicks();
                    if (capture.frames.size() == 2)
                        saveFrame(interpolate(capture.frames[0], capture.frames[1], 0.5f), "_mid", false, false);
                    saveFrame(capture.frames.back(), "", false, true);
                }
                else
                {
                    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
                    drawFrame(cmd, offscreen, capture.frames.back());
                    SDL_SubmitGPUCommandBuffer(cmd);
                }
            }
            else
                SDL_Delay(1);
        }
        const double seconds = (lastFrame - start) / 1000.0;
        std::printf("live: %llu frames received of %llu published in %.1f s (%.1f per s), %llu skipped; "
                    "%zu geometries linked, %zu textures\n",
                    static_cast<unsigned long long>(liveReceived),
                    static_cast<unsigned long long>(lastSequence - firstSequence + 1), seconds,
                    seconds > 0 ? liveReceived / seconds : 0.0, static_cast<unsigned long long>(ring->skipped()),
                    linked.size(), textureUploads.size());
    }
    if (!o.offscreen.empty())
        return 0;

    bool running = true, paused = !o.follow;
    bool liveFresh = true;
    Uint64 liveTitleAt = SDL_GetTicks();
    uint64_t liveTitleCount = liveReceived;
    size_t shown = static_cast<size_t>(-1);
    if (o.follow && capture.frames.size() >= 2)
        current = capture.frames.size() - 2;
    // Inside the game: shown while native frames come and the game shows no menu of its own;
    // hidden otherwise, so the GS picture below shows (movies, loading screens, F1, F10).
    bool shownInGame = false;
    Uint64 lastLiveFrameAt = SDL_GetTicks();
    while (running)
    {
        if (stopping())
            break;
        SDL_Event e;
        while (SDL_PollEvent(&e))
        {
            if (embed)
                continue; // the game owns input
            if (e.type == SDL_EVENT_QUIT)
                running = false;
            else if (e.type == SDL_EVENT_KEY_DOWN)
            {
                if (e.key.key == SDLK_ESCAPE)
                    running = false;
                else if (e.key.key == SDLK_SPACE && o.follow)
                    paused = !paused;
                else if (e.key.key == SDLK_RIGHT && current + 1 < capture.frames.size())
                    ++current, paused = true;
                else if (e.key.key == SDLK_LEFT && current > 0)
                    --current, paused = true;
            }
        }
        if (ring)
        {
            if (ring->restarted())
                fail("the game started again; start cwreplay --live again");
            if (capture.files.size() > filesSeen)
                liveFresh = true; // relink below
            while (pollLive())
                liveFresh = true;
            if (liveFresh)
            {
                linkNew();
                uploadPending();
                // Only frames with something to draw count: movies update a camera with nothing in
                // it while the GS shows their picture. Loading and briefing pictures (raster draws)
                // are drawn here.
                const auto &newest = capture.frames.back();
                if (!newest.atomics.empty() || !newest.im2d.empty() || !newest.rasterDraws.empty() || newest.movie.rgba)
                    lastLiveFrameAt = SDL_GetTicks();
            }
            if (embed)
            {
                if (embed->overlay && embed->overlay(embed->context, overlayRgba, &overlayWidth, &overlayHeight))
                    overlayDirty = true;
                // A menu over the game pauses it: the last frame stays up under the menu.
                const bool visible = (embed->holdLastFrame || !overlayRgba.empty() || SDL_GetTicks() - lastLiveFrameAt < 500) &&
                                     !(embed->hidden && embed->hidden(embed->context));
                int cw = 0, ch = 0;
                if (embed->place)
                    embed->place(embed->context, visible, &cw, &ch);
                if (visible != shownInGame && embed->log)
                    embed->log(embed->context, visible ? "native picture shown" : "native picture hidden");
                shownInGame = visible;
                if (!visible)
                {
                    SDL_Delay(8);
                    continue;
                }
            }
        }
        // Follow mode: read what the game wrote since, link and upload new assets, and show the
        // newest complete frame (the last one may still be growing).
        if (o.follow && reader.poll(capture) > 0)
        {
            linkNew();
            uploadPending();
            if (!paused && capture.frames.size() >= 2)
                current = capture.frames.size() - 2;
        }
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
        SDL_GPUTexture *swap = nullptr;
        Uint32 swapWidth = 0, swapHeight = 0;
        if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &swap, &swapWidth, &swapHeight) || !swap)
        {
            SDL_SubmitGPUCommandBuffer(cmd);
            if (embed)
                SDL_Delay(4);
            continue;
        }
        if (ring)
        {
            // Live: the view between the newest two game frames; the post pass's history is kept
            // once per game frame, as the game blends once per frame.
            const cw::asset::CaptureFrame view = liveView();
            const size_t drawn = drawFrame(cmd, swap, view, liveFresh, swapWidth, swapHeight);
            drawOverlay(cmd, swap);
            if (embed && embed->log && SDL_GetTicks() - liveTitleAt >= 5000)
            {
                liveTitleAt = SDL_GetTicks();
                char line[256];
                std::snprintf(line, sizeof line,
                              "game frame %llu: %zu cameras, %zu atomics (%zu drawn), %zu 2D; %zu linked, %zu textures, "
                              "swapchain %ux%u",
                              static_cast<unsigned long long>(view.frame), view.cameras.size(), view.atomics.size(), drawn,
                              view.im2d.size(), linked.size(), textureUploads.size(), swapWidth, swapHeight);
                embed->log(embed->context, line);
            }
            liveFresh = false;
            SDL_SubmitGPUCommandBuffer(cmd);
            if (!embed && SDL_GetTicks() - liveTitleAt >= 1000)
            {
                const double rate = (liveReceived - liveTitleCount) * 1000.0 / std::max<Uint64>(1, SDL_GetTicks() - liveTitleAt);
                liveTitleAt = SDL_GetTicks();
                liveTitleCount = liveReceived;
                const std::string title = "cwreplay live - game frame " + std::to_string(capture.frames.back().frame) +
                                          ", " + std::to_string(static_cast<int>(rate + 0.5)) + " frames/s, " +
                                          std::to_string(ring->skipped()) + " skipped, " + std::to_string(drawn) +
                                          " atomics";
                SDL_SetWindowTitle(window, title.c_str());
            }
            continue;
        }
        const size_t drawn = drawFrame(cmd, swap, capture.frames[current]);
        SDL_SubmitGPUCommandBuffer(cmd);
        if (shown != current)
        {
            shown = current;
            const std::string title = "cwreplay - frame " + std::to_string(capture.frames[current].frame) + " (" +
                                      std::to_string(current + 1) + "/" + std::to_string(capture.frames.size()) +
                                      "), " + std::to_string(drawn) + " atomics";
            SDL_SetWindowTitle(window, title.c_str());
        }
    }
    SDL_ReleaseWindowFromGPUDevice(device, window);
    SDL_DestroyWindow(window);
    SDL_DestroyGPUDevice(device);
    if (!embed)
        SDL_Quit();
    return 0;
}

#ifndef CW_NATIVE_DLL
int main(int argc, char **argv)
{
    try
    {
        return cwreplayRun(argc, argv, nullptr);
    }
    catch (const std::exception &e)
    {
        std::fprintf(stderr, "cwreplay: %s\n", e.what());
        return 1;
    }
}
#endif
