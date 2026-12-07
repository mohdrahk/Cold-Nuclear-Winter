// The game's frame rate (docs/NATIVE_PORT.md, lane T). Cold Winter's clock is the Ticker, a
// RenderWare Studio behaviour (Ticker__Ticker 0x001fc390, the object at *(0x00720334)). Its tick
// handler (FUN_001fc8f8) is the game's frame loop: it loops while Ticker+0x64 is set and +0x68
// is clear. Each pass reads EE timer 0 in milliseconds (FUN_001feb68), adds the time since the
// last pass to an accumulator in ticks of 1/60 s (the rate at gp+0x2448 is 1/60 on NTSC), and
// waits until at least `interval` whole ticks have built up (Ticker+0x8C, set from the level's
// Ticker attribute 3 by FUN_001fe5d8: 2 in the levels). It then sends the frame's tick count n
// (at most 10) to every listener, once each; FUN_001fe230(ticker, n) is the last of those sends.
// PCSX2's 60 fps patch for this disc forces the interval to 1.
//
// `frame_rate = 60` (the default) does the same from here: at the end of each frame the interval
// becomes half the level's, so the game runs 60 frames of one tick instead of 30 of two. Game
// time keeps its pace; each listener takes two steps of 1/60 s where it took one of 1/30 s, so
// play is the same in speed and rules but not tick for tick (docs/NATIVE_PORT.md, T0 and T1).
// Every 5 s of game time one line gives the frames, the ticks and how many frames ran 1, 2, 3 or
// more ticks. CW_FRAME_INTERVAL=N forces the interval (a check switch).

#include "frame_rate.h"

#include "game_clock.h"

#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <chrono>
#include <thread>

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kFrameSend = 0x001fe230u; // FUN_001fe230(ticker, n), once a frame
        constexpr uint32_t kIntervalOffset = 0x8cu;

        PS2Runtime::RecompiledFunction g_original = nullptr;
        int g_forced = 0; // CW_FRAME_INTERVAL
        std::atomic<int> g_frameRate{60};
        std::atomic<uint64_t> g_framesRun{0}; // gameFramesRun

        // The interval the frame loop's next pass waits for: half the level's at 60 (at least
        // one tick), the level's at 30, CW_FRAME_INTERVAL when set. The level's own value is
        // whatever is there that this did not write (a new Ticker, or the level setting it).
        void applyInterval(uint8_t *interval, uint32_t ticker)
        {
            static uint32_t lastTicker = 0, levelValue = 0, written = ~0u;
            uint32_t value = 0;
            std::memcpy(&value, interval, sizeof value);
            if (ticker != lastTicker || value != written)
            {
                lastTicker = ticker;
                levelValue = value;
            }
            uint32_t target = levelValue;
            if (g_forced > 0)
                target = static_cast<uint32_t>(g_forced);
            else if (g_frameRate.load(std::memory_order_relaxed) == 60 && levelValue >= 2)
                target = levelValue / 2;
            if (target != written || value != target)
            {
                std::fprintf(stderr, "[ticker] frame interval %u tick(s) of 1/60 s (the level's %u%s; Ticker 0x%08x)\n",
                             target, levelValue, g_forced > 0 ? ", forced by CW_FRAME_INTERVAL" : "", ticker);
                std::memcpy(interval, &target, sizeof target);
                written = target;
            }
        }

        void frameHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t ticker = getRegU32(ctx, 4);
            const uint32_t n = getRegU32(ctx, 5);
            g_framesRun.fetch_add(1u, std::memory_order_release);
            if (uint8_t *interval = getMemPtr(rdram, ticker + kIntervalOffset))
                applyInterval(interval, ticker);

            static std::array<uint64_t, 5> counts{}; // n = 0, 1, 2, 3, 4 or more
            static uint64_t frames = 0, ticks = 0;
            static double since = gameClockSeconds();
            ++counts[n < 4 ? n : 4];
            ++frames;
            ticks += n;
            const double now = gameClockSeconds();
            if (now - since >= 5.0)
            {
                const double span = now - since;
                std::fprintf(stderr,
                             "[ticker] %.1f s: %llu frames (%.1f a second), %llu ticks (%.1f a second); n=1 %llu, "
                             "n=2 %llu, n=3 %llu, n>=4 %llu\n",
                             span, static_cast<unsigned long long>(frames), frames / span,
                             static_cast<unsigned long long>(ticks), ticks / span,
                             static_cast<unsigned long long>(counts[1]), static_cast<unsigned long long>(counts[2]),
                             static_cast<unsigned long long>(counts[3]), static_cast<unsigned long long>(counts[4]));
                counts = {};
                frames = ticks = 0;
                since = now;
            }
            g_original(rdram, ctx, runtime);
        }
    }

    namespace
    {
        // CW_COUNT_CALLS=ADDR,ADDR,...: calls of each game function, one line every 5 s (a check
        // switch: which functions run once a frame).
        struct Counted
        {
            uint32_t address;
            PS2Runtime::RecompiledFunction original;
            uint64_t calls;
            uint32_t ra;
        };
        std::array<Counted, 16> g_counted{};
        size_t g_countedSize = 0;

        void countHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t pc = ctx->pc;
            PS2Runtime::RecompiledFunction original = nullptr;
            for (size_t i = 0; i < g_countedSize; ++i)
                if (g_counted[i].address == pc)
                {
                    ++g_counted[i].calls;
                    g_counted[i].ra = getRegU32(ctx, 31);
                    original = g_counted[i].original;
                }
            static double since = gameClockSeconds();
            const double now = gameClockSeconds();
            if (now - since >= 5.0)
            {
                std::string line = "[calls] " + std::to_string(now - since).substr(0, 4) + " s:";
                for (size_t i = 0; i < g_countedSize; ++i)
                {
                    char item[48];
                    std::snprintf(item, sizeof item, " %06x %llu (ra %06x)", g_counted[i].address,
                                  static_cast<unsigned long long>(g_counted[i].calls), g_counted[i].ra);
                    line += item;
                    g_counted[i].calls = 0;
                }
                std::fprintf(stderr, "%s\n", line.c_str());
                since = now;
            }
            if (original)
                original(rdram, ctx, runtime);
        }
    }

    unsigned long long gameFramesRun()
    {
        return g_framesRun.load(std::memory_order_acquire);
    }

    void setFrameRate(int framesPerSecond)
    {
        g_frameRate.store(framesPerSecond == 30 ? 30 : 60, std::memory_order_relaxed);
    }

    void installFrameRate(PS2Runtime &runtime, int framesPerSecond)
    {
        setFrameRate(framesPerSecond);
        if (const char *list = std::getenv("CW_COUNT_CALLS"))
        {
            for (const char *p = list; *p && g_countedSize < g_counted.size();)
            {
                char *end = nullptr;
                const uint32_t address = static_cast<uint32_t>(std::strtoul(p, &end, 16));
                if (end == p)
                    break;
                if (PS2Runtime::RecompiledFunction original = runtime.lookupFunction(address))
                {
                    g_counted[g_countedSize++] = {address, original, 0, 0};
                    runtime.replaceFunction(address, countHook);
                }
                p = *end == ',' ? end + 1 : end;
            }
        }
        if (const char *forced = std::getenv("CW_FRAME_INTERVAL"))
            g_forced = std::atoi(forced);
        // CW_TICKER_WATCH=1: the Ticker's counters once a second, read from a host thread.
        if (std::getenv("CW_TICKER_WATCH"))
        {
            uint8_t *rdram = runtime.memory().getRDRAM();
            std::thread([rdram] {
                auto word = [rdram](uint32_t a) {
                    uint32_t v = 0;
                    std::memcpy(&v, rdram + a, sizeof v);
                    return v;
                };
                uint32_t lastTicks = 0, lastFrames = 0;
                for (;;)
                {
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                    const uint32_t ticker = word(0x00720334u);
                    const uint32_t ticks = word(0x00715fc4u), frames = word(0x00715fc8u);
                    std::fprintf(stderr, "[ticker-watch] ticker 0x%08x interval %u +0x64 %u +0x68 %u +0x74 %u; "
                                         "ticks +%u frames +%u last n %u\n",
                                 ticker, ticker ? word(ticker + 0x8c) : 0, ticker ? word(ticker + 0x64) : 0,
                                 ticker ? word(ticker + 0x68) : 0, ticker ? word(ticker + 0x74) : 0,
                                 ticks - lastTicks, frames - lastFrames, word(0x00715fd0u));
                    lastTicks = ticks;
                    lastFrames = frames;
                }
            }).detach();
        }
        g_original = runtime.lookupFunction(kFrameSend);
        if (!g_original)
        {
            std::fprintf(stderr, "[ticker] no function at 0x%08x (the Ticker's frame send)\n", kFrameSend);
            return;
        }
        runtime.replaceFunction(kFrameSend, frameHook);
    }
}
