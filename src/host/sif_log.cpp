// SIF traffic log for the IOP modules the game talks to over RPC and
// commands: the EE side's sceSifCallRpc calls, and the commands RtFS
// (rtfsiop, commands 4 and 5) and Bink (RAD_IOP_SIDE, command 6) send back.
// The pad driver's constant polling is left out. Each kind logs its first
// calls only.

#include "sif_log.h"

#include "movies.h"
#include "ps2_runtime.h"
#include "runtime/host_audio.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kSceSifCallRpc = 0x00533aa0u;
        constexpr uint32_t kPadClient = 0x007d0c80u;  // libpad's client data, polled every frame
        constexpr unsigned kLogged = 200;

        // EE handlers for commands from the IOP (sceSifAddCmdHandler in the trace).
        struct CommandHandler
        {
            uint32_t address;
            const char *name;
            PS2Runtime::RecompiledFunction original;
            unsigned logged;
        };
        CommandHandler g_handlers[] = {
            {0x003e59f8u, "RtFS cmd 4", nullptr, 0},
            {0x003e5a30u, "RtFS cmd 5", nullptr, 0},
            {0x004e99d8u, "Bink cmd 6", nullptr, 0},
        };

        PS2Runtime::RecompiledFunction g_callRpc = nullptr;
        unsigned g_rpcLogged = 0;

        uint32_t word(const uint8_t *rdram, uint32_t address)
        {
            uint32_t v = 0;
            if (const uint8_t *p = getConstMemPtr(rdram, address))
                std::memcpy(&v, p, 4);
            return v;
        }

        // sceSifCallRpc(cd, fno, mode, send, ssize, recv, rsize, end, ...)
        void callRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t cd = getRegU32(ctx, 4), fno = getRegU32(ctx, 5), mode = getRegU32(ctx, 6);
            const uint32_t send = getRegU32(ctx, 7), ssize = getRegU32(ctx, 8);
            const uint32_t recv = getRegU32(ctx, 9), rsize = getRegU32(ctx, 10);
            const bool log = cd != kPadClient && g_rpcLogged < kLogged;
            if (log)
                std::fprintf(stderr, "[sif] RPC cd 0x%08x fn %u mode %u send 0x%08x/%u [%08x %08x %08x %08x] recv 0x%08x/%u\n", cd,
                             fno, mode, send, ssize, word(rdram, send), word(rdram, send + 4), word(rdram, send + 8),
                             word(rdram, send + 12), recv, rsize);
            g_callRpc(rdram, ctx, runtime);
            if (log)
            {
                g_rpcLogged++;
                std::fprintf(stderr, "[sif]   -> %d, recv [%08x %08x %08x %08x]\n", static_cast<int32_t>(getRegU32(ctx, 2)),
                             word(rdram, recv), word(rdram, recv + 4), word(rdram, recv + 8), word(rdram, recv + 12));
            }
        }

        template <size_t I>
        void commandHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            CommandHandler &h = g_handlers[I];
            const uint32_t packet = getRegU32(ctx, 4);
            // A Bink message from its IOP module means a movie is playing: no fast-forward
            // (the movie sound does not reach the SPU2 mix, so fast loading took it for a load).
            if (I == 2 && !moviesSkipped())
                ps2x::noteMovieActivity();
            if (h.logged++ < kLogged)
                std::fprintf(stderr, "[sif %lld] IOP -> EE %s: %08x %08x %08x %08x | %08x %08x %08x %08x\n", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() % 1000000), h.name, word(rdram, packet),
                             word(rdram, packet + 4), word(rdram, packet + 8), word(rdram, packet + 12), word(rdram, packet + 16),
                             word(rdram, packet + 20), word(rdram, packet + 24), word(rdram, packet + 28));
            h.original(rdram, ctx, runtime);
        }
    }

    void installSifLog(PS2Runtime &runtime)
    {
        g_callRpc = runtime.lookupFunction(kSceSifCallRpc);
        runtime.replaceFunction(kSceSifCallRpc, callRpc);
        constexpr PS2Runtime::RecompiledFunction wrappers[] = {commandHandler<0>, commandHandler<1>, commandHandler<2>};
        for (size_t i = 0; i < std::size(g_handlers); ++i)
        {
            g_handlers[i].original = runtime.lookupFunction(g_handlers[i].address);
            runtime.replaceFunction(g_handlers[i].address, wrappers[i]);
        }
    }
}
