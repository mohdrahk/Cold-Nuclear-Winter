// Widescreen (16:9) by widening RenderWare's camera view window, the way Black-2006-Recomp does
// it for BLACK (refs/black-recomp/src/recomp_manual.c, BLACK_PC_ASPECT) and the same two calls
// PCSX2's 16:9 patch for this disc changes (pcsx2_patches SLUS-20845_D6D704BB.pnach,
// nemesis2000: "gameplay" at 0x001dcc34 and "weapon" at 0x00310f4c).
//
// Both callers build a RwV2d on their stack: x = tan of half the field of view, y = x times the
// screen's height over width and a pixel-aspect factor (FUN_003c4ce8). They then call
// RwCameraSetViewWindow(camera, &window). Multiplying x by 4/3 before the call widens the view
// horizontally and keeps the vertical view (Hor+), so the picture fits a 16:9 presentation
// (ps2x::hostSettings().aspect, which also sets the scan-out shape). The HUD is 2D and stays as
// drawn, so it is stretched; PCSX2's patch has the same limit.
//
// The call is recognised by its return address. Other cameras (the scope, the gas mask, the
// front end, render-to-texture) keep the game's view window.

#include "widescreen.h"

#include "ps2_runtime.h"
#include "runtime/host_settings.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kRwCameraSetViewWindow = 0x00413ae8u;
        // Return addresses (jal + 8) of the two calls.
        constexpr uint32_t kGameplayReturn = 0x001dcc64u; // jal at 0x001dcc5c in FUN_001dca38
        constexpr uint32_t kWeaponReturn = 0x00310f8cu;   // jal at 0x00310f84 in CHUDWeapon::HandleEvents

        PS2Runtime::RecompiledFunction g_original = nullptr;
        std::atomic<uint64_t> g_widened{0};

        void setViewWindowHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t ra = getRegU32(ctx, 31);
            if ((ra == kGameplayReturn || ra == kWeaponReturn) && ps2x::hostSettings().aspect == "16:9")
            {
                // a1 points at the caller's RwV2d { x, y } on its stack.
                if (uint8_t *window = getMemPtr(rdram, getRegU32(ctx, 5)))
                {
                    float x = 0.0f;
                    std::memcpy(&x, window, sizeof x);
                    x *= 4.0f / 3.0f;
                    std::memcpy(window, &x, sizeof x);
                    if (g_widened.fetch_add(1, std::memory_order_relaxed) == 0)
                        std::fprintf(stderr, "[widescreen] 16:9: widened the %s camera, view window x %.4f\n",
                                     ra == kGameplayReturn ? "gameplay" : "weapon", x);
                }
            }
            g_original(rdram, ctx, runtime);
        }
    }

    void installWidescreen(PS2Runtime &runtime)
    {
        g_original = runtime.lookupFunction(kRwCameraSetViewWindow);
        if (!g_original)
        {
            std::fprintf(stderr, "[widescreen] no function at 0x%08x (RwCameraSetViewWindow)\n", kRwCameraSetViewWindow);
            return;
        }
        runtime.replaceFunction(kRwCameraSetViewWindow, setViewWindowHook);
    }
}
