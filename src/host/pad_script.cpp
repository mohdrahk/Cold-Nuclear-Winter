// Scripted pad input for unattended runs (the smoke run has no player).
//
// scePadRead fills the game's 32-byte pad buffer from the host's keyboard and
// gamepads (the runtime's handler). This wraps it and, while a scripted input
// is active, overwrites the buffer:
//   * bytes 2 and 3, libpad's button word (active low): a Press item
//     (SECONDS:BUTTON) is held for kHoldReads reads of port 0 and released for
//     as many, one press at a time in order; a Hold item (SECONDS:BUTTON:hold=S)
//     holds its buttons for S seconds of wall clock and overlaps everything.
//   * bytes 4..7, the sticks (right X, right Y, left X, left Y): a Stick item
//     (SECONDS:stick:lx=V[:ly=V][:rx=V][:ry=V][:hold=S]) sets each named axis
//     to V, for S seconds, or until a later item sets the same axis.
// The game polls the pad only a few times a second in slow runs, which is why
// Press items are counted in reads, not wall clock. See pad_spec.h for the
// grammar; the same items can come from --pad-file.

#include "pad_script.h"

#include "pad_spec.h"
#include "ps2_runtime.h"
#include "recorder.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kScePadRead = 0x00506838u;
        constexpr int kHoldReads = 3;

        // A Press item, plus how many port-0 reads it has been held, then
        // released, for. One press runs at a time, in the order given.
        struct Press
        {
            double at;
            uint16_t mask;
            std::string text;
            int reads = 0;
        };

        // A Hold item, active for wall-clock [at, at + hold).
        struct Hold
        {
            double at;
            double until;
            uint16_t mask;
            std::string text;
            bool started = false;
        };

        // A Stick item. Each set axis is active for [at, at + hold) when a
        // hold is given, else from at until a later item sets the same axis.
        struct Stick
        {
            double at;
            double until;
            bool hasHold;
            int lx, ly, rx, ry;
            std::string text;
            bool started = false;
        };

        std::vector<Press> g_presses;
        std::vector<Hold> g_holds;
        std::vector<Stick> g_sticks;
        bool g_installed = false;
        std::chrono::steady_clock::time_point g_start;
        bool g_frameClock = false;
        PS2Runtime::RecompiledFunction g_read = nullptr;

        int axis(const Stick &s, int which)
        {
            return which == 0 ? s.lx : which == 1 ? s.ly : which == 2 ? s.rx : s.ry;
        }

        // The value for one stick axis at `now`, or -1 to leave the runtime's
        // byte alone. The last item at or before `now` that sets the axis wins;
        // a hold that has expired leaves the axis unset.
        int stickValue(int which, double now)
        {
            const Stick *last = nullptr;
            for (const Stick &s : g_sticks)
            {
                if (now < s.at)
                    break;
                if (axis(s, which) >= 0)
                    last = &s;
            }
            if (!last)
                return -1;
            if (last->hasHold && now >= last->until)
                return -1;
            return axis(*last, which);
        }

        void padRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t port = getRegU32(ctx, 4), slot = getRegU32(ctx, 5), dataAddress = getRegU32(ctx, 6);
            g_read(rdram, ctx, runtime);
            static int logged = 0;
            if (logged++ < 12)
            {
                const uint8_t *d = getConstMemPtr(rdram, dataAddress);
                std::fprintf(stderr, "[pad] read port %u slot %u -> %d, bytes %02x %02x %02x %02x\n", port, slot,
                             static_cast<int32_t>(getRegU32(ctx, 2)), d ? d[0] : 0, d ? d[1] : 0, d ? d[2] : 0, d ? d[3] : 0);
            }
            if (getRegU32(ctx, 2) == 0u || port != 0u || slot != 0u)
                return;
            // The frame clock (--pad-clock frames) counts presented game frames in game time (two
            // ticks of 1/60 s each at 30 fps, one at 60: recorder.h), so a script presses on the
            // same game frame on every run, whatever the host's speed, and at the same game time
            // at either frame rate.
            const double now = g_frameClock ? gameFrameSeconds()
                                            : std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
            static unsigned reads = 0;
            if (++reads % 50 == 0)
                std::fprintf(stderr, "[pad] port-0 read %u at %.1f s\n", reads, now);

            uint16_t held = 0;

            // The first Press due and not yet done, in order: held, then
            // released, one press at a time.
            for (Press &p : g_presses)
            {
                if (p.reads >= 2 * kHoldReads)
                    continue;
                if (now < p.at)
                    break;
                if (p.reads == 0)
                    std::fprintf(stderr, "[pad] %.1f s: %s\n", now, p.text.c_str());
                if (p.reads < kHoldReads)
                    held = p.mask;
                p.reads++;
                break;
            }

            // Holds overlap the press and each other.
            for (Hold &h : g_holds)
            {
                if (now < h.at || now >= h.until)
                    continue;
                if (!h.started)
                {
                    h.started = true;
                    std::fprintf(stderr, "[pad] %.1f s: %s\n", now, h.text.c_str());
                }
                held |= h.mask;
            }

            // Sticks. Compute the overrides, then log any item that is due.
            int sticks[4];
            for (int i = 0; i < 4; ++i)
                sticks[i] = stickValue(i, now);
            for (Stick &s : g_sticks)
            {
                if (now < s.at)
                    break;
                if (!s.started)
                {
                    s.started = true;
                    std::fprintf(stderr, "[pad] %.1f s: %s\n", now, s.text.c_str());
                }
            }

            uint8_t *data = nullptr;
            if (held != 0 || sticks[0] >= 0 || sticks[1] >= 0 || sticks[2] >= 0 || sticks[3] >= 0)
                data = getMemPtr(rdram, dataAddress);
            if (!data)
                return;
            if (held != 0)
            {
                data[2] &= static_cast<uint8_t>(~(held >> 8));
                data[3] &= static_cast<uint8_t>(~held);
            }
            // sticks[] is lx, ly, rx, ry; the buffer holds rx, ry, lx, ly.
            if (sticks[2] >= 0)
                data[4] = static_cast<uint8_t>(sticks[2]);
            if (sticks[3] >= 0)
                data[5] = static_cast<uint8_t>(sticks[3]);
            if (sticks[0] >= 0)
                data[6] = static_cast<uint8_t>(sticks[0]);
            if (sticks[1] >= 0)
                data[7] = static_cast<uint8_t>(sticks[1]);
        }

        bool install(PS2Runtime &runtime, std::vector<PadItem> items)
        {
            for (const PadItem &item : items)
            {
                switch (item.kind)
                {
                case PadItemKind::Press:
                    g_presses.push_back({item.at, item.mask, item.text, 0});
                    break;
                case PadItemKind::Hold:
                    g_holds.push_back({item.at, item.at + item.hold, item.mask, item.text, false});
                    break;
                case PadItemKind::Stick:
                    g_sticks.push_back({item.at, item.at + item.hold, item.hasHold, item.lx, item.ly, item.rx, item.ry, item.text, false});
                    break;
                }
            }
            // padRead walks presses and sticks in time order.
            const auto byTime = [](const auto &a, const auto &b) { return a.at < b.at; };
            std::stable_sort(g_presses.begin(), g_presses.end(), byTime);
            std::stable_sort(g_sticks.begin(), g_sticks.end(), byTime);
            if (!g_installed)
            {
                g_installed = true;
                g_start = std::chrono::steady_clock::now();
                g_read = runtime.lookupFunction(kScePadRead);
                runtime.replaceFunction(kScePadRead, padRead);
            }
            std::fprintf(stderr, "[pad] %zu scripted items (%zu presses, %zu holds, %zu sticks)\n",
                         items.size(), g_presses.size(), g_holds.size(), g_sticks.size());
            return true;
        }
    }

    bool installPadScript(PS2Runtime &runtime, const std::string &spec)
    {
        std::vector<PadItem> items;
        std::string error;
        if (!parsePadSpec(spec, items, error))
        {
            std::fprintf(stderr, "[pad] %s\n", error.c_str());
            return false;
        }
        return install(runtime, std::move(items));
    }

    bool installPadScriptFile(PS2Runtime &runtime, const std::string &path)
    {
        std::ifstream in(path);
        if (!in)
        {
            std::fprintf(stderr, "[pad] cannot open %s\n", path.c_str());
            return false;
        }
        std::stringstream contents;
        contents << in.rdbuf();
        std::vector<PadItem> items;
        std::string error;
        if (!parsePadFile(contents.str(), items, error))
        {
            std::fprintf(stderr, "[pad] %s\n", error.c_str());
            return false;
        }
        return install(runtime, std::move(items));
    }

    void setPadClockFrames(PS2Runtime &runtime)
    {
        installFrameClock(runtime);
        g_frameClock = true;
    }
}
