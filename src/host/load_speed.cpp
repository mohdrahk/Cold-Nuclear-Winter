// Loads as fast as the PC allows (docs/NATIVE_PORT.md, "Loads at the PC's speed"). Cold Winter
// loads a level in one long call on the game thread: the load routines (collision generation,
// PortalRender's constructor and others) call the loading screen's update, FUN_00304798(_, force),
// from inside their loops. That update redraws the bar when the progress (the float at
// $gp - 0x17D4) has grown by 5% since its last draw; a forced call sets the progress to 1 and draws
// the full bar. Meanwhile the game's frame loop (the Ticker, frame_rate.cpp) does not run.
//
// A load is running while the loading screen's update has run since the last game frame and the
// progress is below 1. While it is, the runtime's fast-forward skips its real-time waits, so the
// emulated EE, IOP and disc run as fast as the host can: the load takes as long as the reads and
// the work. Movies and speech stop it (they keep their own real-time clocks). `fast_loading` in
// the settings (F10) switches it; CW_LOAD_LOG=1 logs each load's start, end and host time.
#include "load_speed.h"

#include "frame_rate.h"
#include "ps2_runtime.h"
#include "runtime/ee_idle_loops.h"
#include "runtime/host_audio.h"
#include "runtime/host_settings.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kLoadingScreenUpdate = 0x00304798u;
        constexpr uint32_t kProgress = 0x0071881Cu; // $gp - 0x17D4, gp 0x00719ff0

        PS2Runtime::RecompiledFunction g_original = nullptr;
        uint8_t *g_rdram = nullptr;
        // The game frame count when the loading screen last updated, + 1 (0: never).
        std::atomic<uint64_t> g_screenFrame{0};
        std::atomic<bool> g_logging{false};

        float progress()
        {
            float value = 0.f;
            if (g_rdram)
                std::memcpy(&value, g_rdram + kProgress, sizeof value);
            return value;
        }

        bool loadRunning()
        {
            const uint64_t screen = g_screenFrame.load(std::memory_order_acquire);
            return screen != 0u && screen == gameFramesRun() + 1u && progress() < 1.f;
        }

        // The scheduler asks once per VBlank on the EE thread.
        bool fastForwardWhileLoading()
        {
            const bool running = loadRunning();
            if (g_logging.load(std::memory_order_relaxed))
            {
                using Clock = std::chrono::steady_clock;
                static bool was = false;
                static Clock::time_point since{};
                static uint64_t vblanks = 0;
                if (running)
                    ++vblanks;
                if (running != was)
                {
                    const auto now = Clock::now();
                    if (running)
                    {
                        since = now;
                        vblanks = 1;
                        std::fprintf(stderr, "[load] start (progress %.2f, fast-forward %s)\n", progress(),
                                     ps2x::hostSettings().fastLoading ? "on" : "off");
                    }
                    else
                        std::fprintf(stderr, "[load] end after %.2f s host time, %llu VBlanks (progress %.2f)\n",
                                     std::chrono::duration<double>(now - since).count(),
                                     static_cast<unsigned long long>(vblanks), progress());
                    was = running;
                }
            }
            return running && ps2x::hostSettings().fastLoading && !ps2x::moviePlaying() && !ps2x::speechPlaying();
        }

        void loadingScreenHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            g_screenFrame.store(gameFramesRun() + 1u, std::memory_order_release);
            g_original(rdram, ctx, runtime);
        }
    }

    void installLoadSpeed(PS2Runtime &runtime)
    {
        g_rdram = runtime.memory().getRDRAM();
        g_logging.store(std::getenv("CW_LOAD_LOG") != nullptr, std::memory_order_relaxed);
        g_original = runtime.lookupFunction(kLoadingScreenUpdate);
        if (!g_original)
        {
            std::fprintf(stderr, "[load] no function at 0x%08x (the loading screen's update)\n", kLoadingScreenUpdate);
            return;
        }
        runtime.replaceFunction(kLoadingScreenUpdate, loadingScreenHook);
        ps2x::setHostFastForwardCheck(&fastForwardWhileLoading);
    }
}
