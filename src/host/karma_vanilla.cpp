// MathEngine Karma 1.3.1 (the game's physics) carries its constraint solver in two builds in the
// retail ELF: a PS2 one that streams the work through the scratchpad with DMA and runs it on VU0,
// and the plain C ("vanilla") one Karma uses on every other platform. Both are sets of classes with
// the same virtual methods:
//
//   keaFunctions_PS2 (vtable 0x00708308) / keaFunctions_Vanilla (0x007083b8): the solver's helper
//     functions; the kea solve (FUN_004c5968) builds a keaFunctions_PS2 on its stack.
//   keaMatrix_ps244smalldense (0x00708568, n < 5), keaMatrix_ps2smalldense (0x00708600, n <= 36)
//     and keaMatrix_ps2sparse (0x00708698, larger) / keaMatrix_pcSparse_vanilla (0x007084d0): the
//     matrix factorisation. FUN_005094d0 builds all four on its stack (each object is little more
//     than its vtable pointer at +0x10) and picks a PS2 one by size; FUN_00513f30 and FUN_00514160
//     do the same with the three PS2 ones.
//
// On this port the PS2 matrices give wrong answers: their VU0 programs run away (the runtime's
// "[vu0] microprogram ... did not end", 49 to 10,784 times in a 470 s fight in CAR2) and shot
// soldiers' ragdolls fall through the floor, or fly apart with the VU0 interpreter. Each PS2
// method is sent to the vanilla method in the same vtable slot here. Measured with scripted fights
// in CAR2 (tools/karma, 2026-11-23): on the PS2 matrices 16 of 18 soldier ragdolls fell 1.4 to
// 125 m through the level; on the vanilla ones 6 of 6 came to rest on the floor, with no runaway
// VU0 program and the game a little faster. The vanilla matrix fields reach +0x28 of the object, inside each of the three
// stack frames. CW_KARMA_PS2_SOLVER=1 keeps the PS2 code, for comparison.

#include "karma_vanilla.h"

#include "ps2_runtime.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace cw::host
{
    namespace
    {
        struct Pair
        {
            uint32_t ps2;
            uint32_t vanilla;
            PS2Runtime::RecompiledFunction target = nullptr;
        };
        Pair g_pairs[] = {
            // keaFunctions_PS2 -> keaFunctions_Vanilla
            {0x004c6698u, 0x004c6f28u},
            {0x004c8a68u, 0x004c74e8u},
            {0x004c82b0u, 0x004c82a8u},
            {0x004c4ae8u, 0x004c56e0u},
            // keaMatrix_ps244smalldense -> keaMatrix_pcSparse_vanilla, slots 1-7
            {0x00516fd8u, 0x00515240u},
            {0x00517078u, 0x00515488u},
            {0x005173e0u, 0x0051cd00u},
            {0x00516e08u, 0x00515d00u},
            {0x00516e90u, 0x005164e8u},
            {0x00517260u, 0x00515ac8u},
            {0x005172d0u, 0x005168a8u},
            // keaMatrix_ps2smalldense, slots 1-9
            {0x00517690u, 0x00515240u},
            {0x00517850u, 0x00515488u},
            {0x00518450u, 0x0051cd00u},
            {0x00518868u, 0x00515d00u},
            {0x00518968u, 0x005164e8u},
            {0x00517f08u, 0x00515ac8u},
            {0x00518188u, 0x005168a8u},
            {0x00518bb0u, 0x0051bf48u},
            {0x00518c48u, 0x0051bf50u},
            // keaMatrix_ps2sparse, slots 1-7
            {0x00519640u, 0x00515240u},
            {0x0051aac0u, 0x00515488u},
            {0x0051b3e0u, 0x0051cd00u},
            {0x0051b650u, 0x00515d00u},
            {0x0051a220u, 0x005164e8u},
            {0x0051a6e8u, 0x00515ac8u},
            {0x0051be38u, 0x005168a8u},
        };
        constexpr int kPairs = sizeof(g_pairs) / sizeof(g_pairs[0]);

        template <int I>
        void toVanilla(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            g_pairs[I].target(rdram, ctx, runtime);
        }

        template <int... I>
        void fill(PS2Runtime::RecompiledFunction *hooks, std::integer_sequence<int, I...>)
        {
            ((hooks[I] = toVanilla<I>), ...);
        }
    }

    bool installKarmaVanilla(PS2Runtime &runtime)
    {
        if (std::getenv("CW_KARMA_PS2_SOLVER"))
        {
            std::fprintf(stderr, "[karma] PS2 solver functions kept (CW_KARMA_PS2_SOLVER)\n");
            return true;
        }
        PS2Runtime::RecompiledFunction hooks[kPairs];
        fill(hooks, std::make_integer_sequence<int, kPairs>{});
        bool ok = true;
        for (int i = 0; i < kPairs; ++i)
        {
            g_pairs[i].target = runtime.lookupFunction(g_pairs[i].vanilla);
            if (!g_pairs[i].target || !runtime.lookupFunction(g_pairs[i].ps2))
            {
                std::fprintf(stderr, "[karma] no function at 0x%08x or 0x%08x\n", g_pairs[i].ps2, g_pairs[i].vanilla);
                ok = false;
                continue;
            }
            runtime.replaceFunction(g_pairs[i].ps2, hooks[i]);
        }
        return ok;
    }
}
