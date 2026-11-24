// RenderWare Audio (RWA.IRX) stood in for on the host.
//
// The game's RenderWare Audio library talks to RWA.IRX over SIF commands:
// the EE sends 0x30-byte packets as command 0 (RwaRPCTransfer, 0x003e6450)
// and RWA answers as command 1, which the EE handler at 0x003e6760 queues for
// the EE RWA thread (FUN_003e7b30 switches on the reply type). RWA streams
// through SPU2 voice playback and its interrupts. The real module is the default
// now (docs/RUNTIME.md). With --rwa-stand-in RWA.IRX is not loaded and the host
// answers the EE's commands the way RWA would (the replies were recorded from
// the real module), and the game is silent.
//
// Packet payload (after the 16-byte SIF header), EE to RWA: +0x10 type, then
// the RwaRPCTransfer arguments. RWA to EE, as RWA's reply builder (0x11c2c in
// RWA.IRX) writes it: +0x10 type, +0x14 arg6, +0x18 a1, +0x1c a0, +0x20 a2,
// +0x24 arg7, +0x28 arg8, +0x2c 1 for the last chunk.

#include "rwa.h"

#include "movies.h"

#include "ps2_runtime.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace ps2_stubs
{
    // ps2xRuntime's IOP-to-EE SIF command delivery (Kernel/Stubs/SIF.cpp).
    bool dispatchSifCommand(uint8_t *rdram, PS2Runtime *runtime, uint32_t commandId, const void *packet, size_t packetSize) noexcept;
}

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kSceSifSendCmd = 0x00533000u;
        constexpr uint32_t kEeReplyHandler = 0x003e6760u;
        constexpr uint32_t kRwaCommand = 0u;  // EE to RWA
        constexpr uint32_t kRwaReply = 1u;    // RWA to EE
        constexpr unsigned kLoggedPackets = 400;

        struct State
        {
            bool standIn = true;
            PS2Runtime::RecompiledFunction send = nullptr, replyHandler = nullptr;
            unsigned logged = 0;
            std::map<uint32_t, unsigned> commands;  // type to count
            uint32_t statusBlock = 0;   // IOP side of the status exchange (0x15, 0x14)
            uint32_t statusTarget = 0;  // EE buffer the status goes back to (0x15)
            uint32_t nextFallback = 0x001f0000u;
        };

        State g_state;

        void readPacket(const uint8_t *rdram, uint32_t address, uint32_t (&words)[12])
        {
            for (uint32_t i = 0; i < 12u; ++i)
            {
                const uint8_t *p = getConstMemPtr(rdram, address + i * 4u);
                words[i] = 0u;
                if (p)
                    std::memcpy(&words[i], p, 4);
            }
        }

        void logPacket(const char *direction, const uint32_t (&w)[12])
        {
            if (g_state.logged++ >= kLoggedPackets)
                return;
            std::fprintf(stderr,
                         "[rwa] %s type 0x%02x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
                         direction, w[4], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11]);
        }

        // IOP memory for an object RWA would create; the EE keeps the address as
        // a handle and uploads the object's data to it.
        uint32_t newHandle(PS2Runtime *runtime, uint32_t size)
        {
            if (const uint32_t address = runtime->allocateIopMemory(size, 64u))
                return address;
            const uint32_t address = g_state.nextFallback;
            g_state.nextFallback += (size + 0xfffu) & ~0xfffu;
            std::fprintf(stderr, "[rwa] no IOP memory for 0x%x bytes; handle 0x%08x has no backing\n", size, address);
            return address;
        }

        // RWA sends a2 bytes from IOP a1 to EE a0 along with some replies.
        void copyToEe(uint8_t *rdram, PS2Runtime *runtime, uint32_t eeAddress, uint32_t iopAddress, uint32_t size)
        {
            if (size == 0u || size > 0x100000u)
                return;
            std::vector<uint8_t> bytes(size, 0u);
            (void)runtime->readIopMemory(iopAddress, bytes.data(), size);
            for (uint32_t i = 0; i < size; ++i)
                if (uint8_t *p = getMemPtr(rdram, eeAddress + i))
                    *p = bytes[i];
        }

        // A reply as RWA's 0x11c2c sends it.
        void reply(uint8_t *rdram, PS2Runtime *runtime, uint32_t type, uint32_t a0 = 0u, uint32_t a1 = 0u,
                   uint32_t a2 = 0u, uint32_t arg6 = 0u, uint32_t arg7 = 0u, uint32_t arg8 = 0u)
        {
            uint32_t p[12] = {};
            p[0] = 0x30u;
            p[2] = kRwaReply;
            p[4] = type;
            p[5] = arg6;
            p[6] = a1;
            p[7] = a0;
            p[8] = a2;
            p[9] = arg7;
            p[10] = arg8;
            p[11] = 1u;
            logPacket("host -> EE", p);
            (void)ps2_stubs::dispatchSifCommand(rdram, runtime, kRwaReply, p, sizeof p);
        }

        // A reply that is the request packet sent back with some fields changed,
        // as RWA does for SPU2 transfers.
        void replyRaw(uint8_t *rdram, PS2Runtime *runtime, uint32_t (&p)[12])
        {
            p[0] = 0x30u;
            p[1] = 0u;
            p[2] = kRwaReply;
            logPacket("host -> EE", p);
            (void)ps2_stubs::dispatchSifCommand(rdram, runtime, kRwaReply, p, sizeof p);
        }

        // What RWA does with each command type, as recorded from the real module
        // (--rwa-iop) during start-up. Fields of the request: f14 .. f28 are the
        // payload words at +0x14 .. +0x28.
        void answer(uint8_t *rdram, PS2Runtime *runtime, const uint32_t (&w)[12])
        {
            const uint32_t type = w[4], f14 = w[5], f18 = w[6], f1c = w[7], f20 = w[8], f24 = w[9], f28 = w[10];
            switch (type)
            {
            case 0x01:  // open: RWA answers 0x09 with 0x114
                reply(rdram, runtime, 0x09u, 0u, 0u, 0u, 0u, 0x114u);
                break;
            case 0x02:  // RWA answers 0x0a with the IOP address of a buffer of its own
                reply(rdram, runtime, 0x0au, 0u, 0u, 0u, 0u, newHandle(runtime, 0x10000u));
                break;
            case 0x03:  // read f20 bytes of IOP memory f18 into EE f1c: answered with 0x0b (0x115ec)
                copyToEe(rdram, runtime, f1c, f18, f20);
                reply(rdram, runtime, 0x0bu, f1c, f18, f20, f14, f24, f28);
                break;
            case 0x04:  // answered with 0x0c on the last chunk only (0x115a0)
                if (w[11])
                    reply(rdram, runtime, 0x0cu, 0u, 0u, 0u, f14, f24, f28);
                break;
            case 0x05:  // answered with 0x0d (0x11630)
                reply(rdram, runtime, 0x0du, 0u, 0u, 0u, f14, f24, f28);
                break;
            case 0x06:  // answered with 0x0e (0x11688)
                reply(rdram, runtime, 0x0eu, 0u, 0u, 0u, f14, f24, f28);
                break;
            case 0x07:  // upload to SPU2 RAM f1c (from RWA's IOP buffer), at most 0x8000 bytes a time:
            {           // RWA sends the request back as 0x0f with the positions moved on (0x116e8)
                const uint32_t chunk = f20 < 0x8000u ? f20 : 0x8000u;
                uint32_t p[12];
                std::memcpy(p, w, sizeof p);
                p[4] = 0x0fu;
                p[6] = f18 + chunk;
                p[7] = f1c + chunk;
                p[8] = f20 - chunk;
                p[11] = p[8] == 0u ? 1u : 0u;
                replyRaw(rdram, runtime, p);
                break;
            }
            case 0x08:  // read f20 bytes of SPU2 RAM f18 into EE f1c: answered with 0x10 (0x117e4).
                        // There is no SPU2 RAM here, so the EE gets zeros.
                for (uint32_t i = 0; i < f20 && i < 0x100000u; ++i)
                    if (uint8_t *b = getMemPtr(rdram, f1c + i))
                        *b = 0u;
                reply(rdram, runtime, 0x10u, 0u, 0u, 0u, f14, f24, f28);
                break;
            case 0x11:  // answered with 0x1a, which marks RWA busy on the EE until a 0x12 comes
                reply(rdram, runtime, 0x1au);
                break;
            case 0x12:  // reset: RWA stops its streams and voices, then echoes 0x12 (0x18864)
                reply(rdram, runtime, 0x12u);
                break;
            case 0x13:  // answered with 0x1b: an IOP buffer and its size (1 MB)
                reply(rdram, runtime, 0x1bu, 0u, 0u, 0u, 0u, newHandle(runtime, 0x100000u), 0x100000u);
                break;
            case 0x15:  // the EE names its status buffer (f24); RWA answers 0x1c with its own
                g_state.statusTarget = f24;
                if (!g_state.statusBlock)
                    g_state.statusBlock = newHandle(runtime, 0x1000u);
                reply(rdram, runtime, 0x1cu, 0u, 0u, 0u, 0u, g_state.statusBlock);
                break;
            case 0x14:  // status exchange: the EE uploads f20 bytes to RWA's block, RWA sends the block back
                copyToEe(rdram, runtime, g_state.statusTarget, f1c, f20);
                reply(rdram, runtime, 0x14u, g_state.statusTarget, f1c, f20);
                break;
            case 0x2a:  // answered with the request echoed and 1
                reply(rdram, runtime, 0x2bu, 0u, 0u, 0u, f14, f24, 1u);
                break;
            case 0x2e:
            case 0x32:
            case 0x38:
            case 0x3a:
            case 0x3c:  // create an object: answered with the request echoed and its IOP handle
                reply(rdram, runtime, type + 1u, 0u, 0u, 0u, f14, f24, newHandle(runtime, 0x800u));
                break;
            case 0x30:  // upload f20 bytes from EE f18 to object f1c (copied by sceSifSendCmd)
                reply(rdram, runtime, 0x31u, 0u, 0u, 0u, f14);
                break;
            case 0x34:  // answered with the request echoed
                reply(rdram, runtime, 0x35u, 0u, 0u, 0u, f14, f24, f28);
                break;
            case 0x3e:  // upload to object f1c, which RWA sends straight back to EE f18
                copyToEe(rdram, runtime, f18, f1c, f20);
                reply(rdram, runtime, 0x3fu, f18, f1c, f20, f14);
                break;
            default:
                if (type >= 0x20u && type < 0x80u && (type & 1u) == 0u)
                {
                    std::fprintf(stderr, "[rwa] type 0x%02x not seen from RWA yet: guessing 0x%02x with the request echoed\n",
                                 type, type + 1u);
                    reply(rdram, runtime, type + 1u, 0u, 0u, 0u, f14, f24, f28);
                }
                else
                {
                    std::fprintf(stderr, "[rwa] type 0x%02x not seen from RWA yet: no reply\n", type);
                }
                break;
            }
        }

        void sendCmd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (getRegU32(ctx, 4) != kRwaCommand)
            {
                uint32_t w[12];
                readPacket(rdram, getRegU32(ctx, 5), w);
                static unsigned logged = 0;
                if (logged++ < 200)
                    std::fprintf(stderr, "[sif] EE -> IOP cmd %u: opt %08x | %08x %08x %08x %08x\n", getRegU32(ctx, 4), w[3], w[4],
                                 w[5], w[6], w[7]);
                if (movieCommand(rdram, runtime, getRegU32(ctx, 4), w))
                {
                    ctx->pc = getRegU32(ctx, 31);
                    setReturnU32(ctx, 1u);
                    return;
                }                g_state.send(rdram, ctx, runtime);
                return;
            }
            uint32_t w[12];
            readPacket(rdram, getRegU32(ctx, 5), w);
            g_state.commands[w[4]]++;
            logPacket("EE -> RWA", w);
            if (!g_state.standIn)
            {
                g_state.send(rdram, ctx, runtime);
                return;
            }
            // The stock sceSifSendCmd copies any extra data into IOP memory (an
            // object's handle); with RWA not loaded, nothing on the IOP takes
            // the command itself.
            g_state.send(rdram, ctx, runtime);
            ctx->pc = getRegU32(ctx, 31);
            answer(rdram, runtime, w);
            setReturnU32(ctx, 1u);
        }

        void replyHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!g_state.standIn)
            {
                uint32_t w[12];
                readPacket(rdram, getRegU32(ctx, 4), w);
                logPacket("RWA -> EE", w);
            }
            g_state.replyHandler(rdram, ctx, runtime);
        }
    }

    void installRwa(PS2Runtime &runtime, bool standIn)
    {
        g_state.standIn = standIn;
        g_state.send = runtime.lookupFunction(kSceSifSendCmd);
        runtime.replaceFunction(kSceSifSendCmd, sendCmd);
        g_state.replyHandler = runtime.lookupFunction(kEeReplyHandler);
        runtime.replaceFunction(kEeReplyHandler, replyHandler);
        std::fprintf(stderr, "[rwa] %s\n", standIn ? "RWA.IRX stood in for by the host" : "RWA.IRX runs on the IOP; traffic logged");
    }
}
