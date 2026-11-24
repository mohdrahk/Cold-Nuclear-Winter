// Bink streaming stall watcher (task 010).
//
// The Bink movie reader ("karma", FUN_004ecb58 / FUN_004eab90) talks to the
// IOP module RAD_IOP_SIDE over SIF command 6. The dispatcher FUN_004e9328
// sends each read request with sceSifSendCmd (0x00533000), except when it is
// called again from inside the command 6 reply handler FUN_004e99d8: the
// re-entrancy counter at 0x00689688 is then non-zero and the dispatcher
// chooses isceSifSendCmd (0x00533040) instead (0x004e9784 -> 0x004e97a8).
//
// sceSifSendCmd is delivered to the IOP handler directly by the runtime, but
// isceSifSendCmd is recompiled kernel code that sends the packet through
// sceSifSetDma (0x00530570), whose transfer the IOP side drops (its
// onSifTransfer is a no-op). So the first two reads (0x1cf1d, 0x1cf1e) are
// answered but the third (0x1cf1f, sent re-entrantly) is never answered and
// the game busy-waits at 0x004ecbc8. See docs/bink_stall.md.
//
// rwa.cpp already logs the sceSifSendCmd path, so this diagnostic only wraps
// isceSifSendCmd and logs every packet it sends, plus the re-entrancy counter
// and the current request's status/received/total. The decisive line is the
// first isceSifSendCmd packet after the second data-ready reply: it shows
// block 0x1cf1f being sent, after which the IOP sends no opt 0 reply. Every
// hook always calls the original.

#include "bink_watch.h"

#include "ps2_runtime.h"

#include <atomic>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace cw::host
{
    namespace
    {
        // ELF addresses in game/retail/SLUS_208.45.
        constexpr uint32_t kIsceSifSendCmd = 0x00533040u;  // re-entrant send path
        constexpr uint32_t kReentrancyCounter = 0x00689688u;  // dispatcher's send-path switch
        constexpr uint32_t kModeFlag = 0x007cf240u;           // RING index or -1 (direct)
        constexpr uint32_t kCurrentRequest = 0x007cf20cu;     // pointer to the request the movie reader waits on

        constexpr unsigned kLogged = 200;  // full packet logs; then a periodic count

        std::mutex g_mutex;  // serializes stderr output only
        std::atomic<uint64_t> g_sends{0};

        PS2Runtime::RecompiledFunction g_originalIsce = nullptr;

        uint32_t word(const uint8_t *rdram, uint32_t address)
        {
            uint32_t v = 0u;
            if (const uint8_t *p = getConstMemPtr(rdram, address))
                std::memcpy(&v, p, sizeof v);
            return v;
        }

        void isceSendHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t cid = getRegU32(ctx, 4);
            const uint32_t packet = getRegU32(ctx, 5);
            const uint64_t n = g_sends.fetch_add(1, std::memory_order_relaxed) + 1;

            if (n <= kLogged)
            {
                // 0x007cf20c holds a pointer to the request struct, not the
                // struct itself. Request layout: [0]=status, [4]=received, [12]=total.
                const uint32_t req = word(rdram, kCurrentRequest);
                const uint32_t status = word(rdram, req);
                const uint32_t received = word(rdram, req + 4u);
                const uint32_t total = word(rdram, req + 12u);
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr,
                             "[bink-watch %lld] isceSifSendCmd #%llu cmd %u: %08x %08x %08x %08x | %08x %08x %08x %08x "
                             "(reenter=%08x mode=%08x req=%u received=%u total=%u)\n",
                             static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() % 1000000), static_cast<unsigned long long>(n), cid, word(rdram, packet), word(rdram, packet + 4u),
                             word(rdram, packet + 8u), word(rdram, packet + 12u), word(rdram, packet + 16u),
                             word(rdram, packet + 20u), word(rdram, packet + 24u), word(rdram, packet + 28u),
                             word(rdram, kReentrancyCounter), word(rdram, kModeFlag), status, received, total);
                std::fflush(stderr);
            }
            else if (n % 1000u == 0u)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr, "[bink-watch] isceSifSendCmd calls so far: %llu\n",
                             static_cast<unsigned long long>(n));
            }

            g_originalIsce(rdram, ctx, runtime);
        }
    }

    void installBinkWatch(PS2Runtime &runtime)
    {
        g_originalIsce = runtime.lookupFunction(kIsceSifSendCmd);
        if (g_originalIsce)
        {
            runtime.replaceFunction(kIsceSifSendCmd, isceSendHook);
            std::fprintf(stderr, "[bink-watch] watching isceSifSendCmd (0x00533040), the re-entrant Bink send path\n");
        }
        else
        {
            std::fprintf(stderr, "[bink-watch] no function at 0x%08x (isceSifSendCmd)\n", kIsceSifSendCmd);
        }
    }

    void writeBinkWatchSummary(std::FILE *out)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        std::fprintf(out, "[bink-watch] isceSifSendCmd calls: %llu\n",
                     static_cast<unsigned long long>(g_sends.load(std::memory_order_relaxed)));
        std::fflush(out);
    }
}
