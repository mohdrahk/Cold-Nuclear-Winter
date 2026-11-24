// Link check for the game library. Not the game's runtime host.
//
// Links PS2Recomp's stock runtime into an executable that loads
// libcoldwinter_game.so at start-up. If the executable links (lld rejects
// any undefined symbol the library leaves unresolved) and starts with
// LD_BIND_NOW=1, every runtime symbol the generated code needs is present.
// It then checks the generated function table. It boots nothing and needs
// no game data.

#include "ps2_runtime.h"

#include <cstdio>
#include <cstdlib>

int main()
{
    const uint32_t base = g_ps2RecompiledFunctionTableBase;
    const uint32_t end = g_ps2RecompiledFunctionTableEnd;
    const uint32_t slots = g_ps2RecompiledFunctionTableSlotCount;
    uint32_t used = 0;
    for (uint32_t i = 0; i < slots; ++i)
    {
        used += g_ps2RecompiledFunctionTable[i] != nullptr;
    }
    std::printf("function table: 0x%08x..0x%08x, %u slots, %u registered\n", base, end, slots, used);

    struct Probe
    {
        uint32_t address;
        const char *what;
    } probes[] = {
        {0x00100008u, "_start (ELF entry)"},
        {0x00000000u, "address 0 (netgame.rel imports)"},
        {0x003aec90u, "netgame.rel loader"},
        {0x00525c20u, "strcmp"},
        {0x00533aa0u, "sceSifCallRpc (bound to the runtime)"},
    };
    int missing = 0;
    for (const Probe &p : probes)
    {
        const uint32_t slot = (p.address - base) >> 2;
        const bool ok = p.address >= base && p.address < end && g_ps2RecompiledFunctionTable[slot] != nullptr;
        std::printf("  0x%08x %-40s %s\n", p.address, p.what, ok ? "ok" : "MISSING");
        missing += !ok;
    }
    return missing == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
