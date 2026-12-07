// See recorder.h.
//
// Log format, one item per line:
//   cwrec 1                      header, version
//   h <frame> <hash16hex>        RAM hash after frame <frame> was presented
//   c <frame> <eeCycle> <vsync>  emulated time at that frame (EE cycles charged, VBlanks)
//   e <frame> <text>             an event (level open, ...) during frame <frame>
//   end <frame>                  the last frame, at close

#include "recorder.h"

#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kRwCameraShowRaster = 0x00413a08u;

        PS2Runtime::RecompiledFunction g_original = nullptr;
        std::atomic<uint64_t> g_frames{0};
        bool g_installed = false;

        std::mutex g_mutex;
        std::FILE *g_log = nullptr;
        unsigned g_hashEvery = 30;

        // 64-bit multiply-xor over the RAM as 64-bit words: about 10 ms for 32 MB, and any
        // changed byte changes it. Not cryptographic; it only has to tell runs apart.
        uint64_t hashRam(const uint8_t *rdram)
        {
            uint64_t h = 0x9E3779B97F4A7C15ull;
            const size_t words = PS2_RAM_SIZE / 8u;
            for (size_t i = 0; i < words; ++i)
            {
                uint64_t w;
                std::memcpy(&w, rdram + i * 8u, 8u);
                h = (h ^ w) * 0x100000001B3ull;
                h ^= h >> 29;
            }
            return h;
        }

        // CW_RECORD_BLOCKS=1 adds a "b <frame> <hash>..." line per checkpoint: one hash per
        // 64 KB block of RAM, so a comparison can say where two runs differ.
        constexpr size_t kBlock = 64u * 1024u;
        bool g_blocks = false;

        uint64_t hashBytes(const uint8_t *p, size_t n)
        {
            uint64_t h = 0x9E3779B97F4A7C15ull;
            for (size_t i = 0; i + 8u <= n; i += 8u)
            {
                uint64_t w;
                std::memcpy(&w, p + i, 8u);
                h = (h ^ w) * 0x100000001B3ull;
                h ^= h >> 29;
            }
            return h;
        }

        // CW_RECORD_DUMP=<frame>[+<count>],<path>: the EE's 32 MB after that frame (and the
        // count - 1 after it) as <path>.<frame>, to find which bytes two runs disagree on (cmp -l).
        struct RamDump
        {
            uint64_t frame = 0u;
            uint64_t count = 1u;
            const char *path = nullptr;
        };
        const RamDump g_dump = []
        {
            RamDump d;
            if (const char *text = std::getenv("CW_RECORD_DUMP"))
                if (const char *comma = std::strchr(text, ','))
                {
                    char *end = nullptr;
                    d.frame = std::strtoull(text, &end, 10);
                    if (end && *end == '+')
                        d.count = std::max<uint64_t>(1u, std::strtoull(end + 1, nullptr, 10));
                    d.path = comma + 1;
                }
            return d;
        }();

        uint64_t g_stopFrame = 0u;
        // Game time in ticks of 1/60 s, counted per frame: the Ticker's last n (gp-0x4020,
        // src/host/frame_rate.cpp) capped at 2, and 2 before any Ticker runs. At 30 fps n is never
        // below 2, so this is exactly two ticks a frame, as before frame_rate = 60.
        std::atomic<uint64_t> g_ticks{0};
        constexpr uint32_t kFrameTicks = 0x00715fd0u;

        void showRasterHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            g_original(rdram, ctx, runtime);
            uint32_t n = 0;
            std::memcpy(&n, rdram + kFrameTicks, sizeof n);
            g_ticks.fetch_add(n == 1 ? 1u : 2u, std::memory_order_relaxed);
            const uint64_t frame = g_frames.fetch_add(1, std::memory_order_relaxed) + 1u;
            if (g_stopFrame != 0u && frame == g_stopFrame)
            {
                std::fprintf(stderr, "coldwinter: frame %llu reached, stopping\n", static_cast<unsigned long long>(frame));
                runtime->requestStop();
            }
            if (g_dump.path && frame >= g_dump.frame && frame - g_dump.frame < g_dump.count)
            {
                const std::string path = std::string(g_dump.path) + "." + std::to_string(frame);
                if (std::FILE *f = std::fopen(path.c_str(), "wb"))
                {
                    std::fwrite(rdram, 1, PS2_RAM_SIZE, f);
                    std::fclose(f);
                }
            }
            if (g_hashEvery != 0u && frame % g_hashEvery == 0u)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                if (!g_log)
                    return;
                std::fprintf(g_log, "h %llu %016llx\n", static_cast<unsigned long long>(frame),
                             static_cast<unsigned long long>(hashRam(rdram)));
                // Where the frame fell in emulated time; in deterministic runs (V2) equal runs agree.
                std::fprintf(g_log, "c %llu %llu %llu\n", static_cast<unsigned long long>(frame),
                             static_cast<unsigned long long>(runtime->eeScheduler().eeCycle()),
                             static_cast<unsigned long long>(runtime->eeScheduler().currentVSyncTick()));
                if (g_blocks)
                {
                    std::fprintf(g_log, "b %llu", static_cast<unsigned long long>(frame));
                    for (size_t at = 0; at < PS2_RAM_SIZE; at += kBlock)
                        std::fprintf(g_log, " %08x", static_cast<unsigned>(hashBytes(rdram + at, kBlock)));
                    std::fputc('\n', g_log);
                }
            }
        }
    }

    void installFrameClock(PS2Runtime &runtime)
    {
        if (g_installed)
            return;
        g_original = runtime.lookupFunction(kRwCameraShowRaster);
        if (!g_original)
        {
            std::fprintf(stderr, "[record] no function at 0x%08x (RwCameraShowRaster)\n", kRwCameraShowRaster);
            return;
        }
        runtime.replaceFunction(kRwCameraShowRaster, showRasterHook);
        g_installed = true;
    }

    uint64_t gameFrames()
    {
        return g_frames.load(std::memory_order_relaxed);
    }

    double gameFrameSeconds()
    {
        return static_cast<double>(g_ticks.load(std::memory_order_relaxed)) / 60.0;
    }

    bool installRecorder(PS2Runtime &runtime, const std::string &path, unsigned hashEvery)
    {
        installFrameClock(runtime);
        if (!g_installed)
            return false;
        std::lock_guard<std::mutex> lock(g_mutex);
        g_log = std::fopen(path.c_str(), "w");
        if (!g_log)
            return false;
        g_hashEvery = hashEvery;
        const char *blocks = std::getenv("CW_RECORD_BLOCKS");
        g_blocks = blocks && *blocks == '1';
        std::fprintf(g_log, "cwrec 1\n");
        std::atexit([] { closeRecorder(); });
        std::fprintf(stderr, "[record] %s, RAM hash every %u frames\n", path.c_str(), hashEvery);
        return true;
    }

    void recordEvent(const std::string &text)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_log)
            std::fprintf(g_log, "e %llu %s\n", static_cast<unsigned long long>(gameFrames()), text.c_str());
    }

    void stopAfterFrames(PS2Runtime &runtime, uint64_t frames)
    {
        installFrameClock(runtime);
        g_stopFrame = frames;
    }

    void closeRecorder()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_log)
            return;
        std::fprintf(g_log, "end %llu\n", static_cast<unsigned long long>(gameFrames()));
        std::fclose(g_log);
        g_log = nullptr;
    }
}
