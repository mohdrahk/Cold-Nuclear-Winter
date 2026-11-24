// Cold Winter handlers bound by extern_stubs in config/coldwinter.toml.
//
// They are linked into the game library next to the generated code. The
// generated wrapper sets ctx->pc to $ra before calling them, so returning
// is just leaving the function.

#include "ps2_runtime.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

// Defined by the generated register_functions.cpp, which is linked into this
// same game library. The table maps a guest address to its recompiled
// function (address >> 2 is the slot, base 0), so a handler can call a
// recompiled module function directly.
extern PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[];

namespace
{
    // The statically linked netgame.rel module, base 0x00800000. Its init and
    // fini are the module's constructor and destructor runners (header +0x18
    // and +0x1c); the data region is the module image after its code, module
    // offsets [0xc5b80, 0x150e27). See docs/NETGAME_LINK.md.
    constexpr uint32_t kNetgameInit = 0x0084ea60u;
    constexpr uint32_t kNetgameFini = 0x0084ea08u;
    constexpr uint32_t kNetgameDataStart = 0x008c5b80u;
    constexpr uint32_t kNetgameDataEnd = 0x00950e27u;
    constexpr uint32_t kNetgameDataSize = kNetgameDataEnd - kNetgameDataStart;

    void callModuleFunction(uint32_t address, uint8_t *rdram, R5900Context *ctx,
                            PS2Runtime *runtime, const char *what)
    {
        const PS2Runtime::RecompiledFunction fn = g_ps2RecompiledFunctionTable[address >> 2];
        if (fn)
            fn(rdram, ctx, runtime);
        else
            std::fprintf(stderr, "[coldwinter] netgame.rel: no function at 0x%08x (%s)\n",
                         address, what);
    }

    // Log the first calls from each kind of site and then only count, so a
    // stray call in a loop shows up without flooding the log.
    constexpr unsigned kLoggedCalls = 16;

    bool shouldLog(std::atomic<unsigned> &counter)
    {
        return counter.fetch_add(1, std::memory_order_relaxed) < kLoggedCalls;
    }
}

// Address 0. netgame.rel is statically linked, but its four DNAS imports
// (DNAS__GetItGoing, GetStatus, Abort, Shutdown) resolve to 0 because
// DNAS.REL is absent offline, and any call through a null netgame pointer
// also arrives here. None is reachable offline; a call means a guard in
// docs/ANALYSIS.md was wrong.
void cw_null_call(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    (void)rdram;
    (void)runtime;
    static std::atomic<unsigned> calls{0};
    if (shouldLog(calls))
    {
        const uint32_t ra = getRegU32(ctx, 31);
        std::fprintf(stderr,
                     "[coldwinter] call to address 0 (netgame.rel import) from 0x%08x, ra=0x%08x a0=0x%08x a1=0x%08x\n",
                     ra - 8u, ra, getRegU32(ctx, 4), getRegU32(ctx, 5));
    }
    setReturnU32(ctx, 0u);
}

// snDllLoaded (0x003d42e0), the SN DLL loader's entry point, called by the
// recompiled FUN_003aec90 after it has read cdrom0:\MODULES\NETGAME.REL into
// a scratch buffer. The module is already linked at 0x00800000 and fully
// relocated (docs/NETGAME_LINK.md), so "loading" only has to restore the
// module's data to its pristine state (on hardware every load reads fresh
// data from the disc) and run its static constructors. The format check,
// linker, name-table registration and module-list insert of the real loader
// are not needed: the 129 main-ELF sites were resolved by the static link and
// no other SN module is loaded at run time.
//
// The pristine snapshot is taken here, on the first load, before init has
// run. Nothing touches the module's data before then (the main ELF's patched
// sites are calls that happen after the load, and its own image does not
// overlap the module), so this is the same data the disc would provide.
// a0 is the scratch buffer and a1 the out parameter (0 here); neither is
// needed. The return value is ignored by FUN_003aec90.
void cw_netgame_link(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    static std::vector<uint8_t> pristine;
    if (pristine.empty())
    {
        const uint8_t *src = getConstMemPtr(rdram, kNetgameDataStart);
        if (src)
            pristine.assign(src, src + kNetgameDataSize);
        else
            std::fprintf(stderr,
                         "[coldwinter] netgame.rel: cannot snapshot module data at 0x%08x\n",
                         kNetgameDataStart);
    }
    else
    {
        uint8_t *dst = getMemPtr(rdram, kNetgameDataStart);
        if (dst)
            std::memcpy(dst, pristine.data(), kNetgameDataSize);
        else
            std::fprintf(stderr,
                         "[coldwinter] netgame.rel: cannot restore module data at 0x%08x\n",
                         kNetgameDataStart);
    }
    callModuleFunction(kNetgameInit, rdram, ctx, runtime, "init");
    setReturnU32(ctx, 0u);
}

// snDllUnload (0x003d4428), called by the recompiled FUN_003af018. The real
// loader walks the module list, runs fini and frees the module. The linked
// module stays in place, so unloading only runs the static destructors; the
// next load restores the data and runs init again.
void cw_netgame_unlink(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    callModuleFunction(kNetgameFini, rdram, ctx, runtime, "fini");
    setReturnU32(ctx, 0u);
}

// lgAudInit (0x008566c0), the Logitech USB headset client GameSpy Voice starts
// from NetGame::skyinternalCreateNetworkGame. It retries sceSifBindRpc until
// LGAUD.IRX's RPC server appears, which needs a working USBD; ours unloads
// itself, so the game hung here. A negative result is what a PS2 with no
// headset gives: gviPS2HeadsetStartup (0x00826458) cleans up and voice stays
// off, which offline it always is.
void cw_lgaud_init(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    (void)rdram;
    (void)runtime;
    setReturnU32(ctx, 0xffffffffu);
}

// sceTtyWrite(buf, len), the libkernl TTY. The runtime's handler is a TODO
// stub, and on hardware this would go to a host debugger over DECI2. The
// text goes to stderr instead, so the game's console output is in the log.
void cw_tty_write(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    (void)runtime;
    const uint32_t buf = getRegU32(ctx, 4);
    const int32_t len = static_cast<int32_t>(getRegU32(ctx, 5));
    const int32_t shown = len < 0 ? 0 : (len > 4096 ? 4096 : len);
    std::fputs("[tty] ", stderr);
    uint8_t last = 0;
    for (int32_t i = 0; i < shown; i++)
    {
        const uint8_t *p = getMemPtr(rdram, buf + static_cast<uint32_t>(i));
        if (!p)
            break;
        last = *p;
        std::fputc(last, stderr);
    }
    if (last != '\n')
        std::fputc('\n', stderr);
    setReturnU32(ctx, static_cast<uint32_t>(len < 0 ? 0 : len));
}

// sceDeci2Open, ReqSend, Poll, ExRecv and ExSend. DECI2 is the link to a
// host debugger, which a retail PS2 does not have, so every call fails with
// -1 as on hardware. The game's sceTtyInit then returns 0 and gives up on
// DECI2.
void cw_deci2_none(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    (void)rdram;
    (void)runtime;
    setReturnU32(ctx, 0xffffffffu);
}
