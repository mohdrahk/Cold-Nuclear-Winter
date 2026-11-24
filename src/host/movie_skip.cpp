// See movie_skip.h.
//
// RWMPEGPlayer (the game's Bink movie entity; the name is RenderWare Studio's) updates in
// 0x002c73b8 each frame, with the byte at +0xB4 set while a movie plays and the Bink handle at
// +0x6C. Its own skip test opens the update: the countdown at +0x80 below zero, then a press edge
// of bit 0x20000 (BUTTON_QUITMOVIES, bound to Cross and Start in the level data) in the player
// controller's buttons against the last mask at +0xA0; on success it calls the player's stop
// routine 0x002c7000 (this, the update's second argument), the same one a movie's last frame
// ends in. The intro movies start that countdown at about 100 s, so they never pass it. Here a
// fresh Cross or Start press while a play-once movie plays (mode 2 at +0x74; looping movies such
// as the front end's background are left alone) calls the stop routine in place of the update.

#include "movie_skip.h"

#include "game_clock.h"

#include "ps2_runtime.h"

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
        constexpr uint32_t kScePadRead = 0x00506838u;
        constexpr uint32_t kMoviePlayerUpdate = 0x002c73b8u;
        constexpr uint32_t kMoviePlayerStop = 0x002c7000u;
        constexpr uint16_t kCross = 0x4000u, kStart = 0x0008u; // pad buttons, active low in the buffer

        PS2Runtime::RecompiledFunction g_padRead = nullptr, g_update = nullptr, g_stop = nullptr;
        uint16_t g_held = 0;
        // Times on gameClockSeconds(), so deterministic runs (V2) skip on the same frame.
        double g_pressedAt = 0.0;
        bool g_pending = false;
        std::atomic<double> g_lastPlayed{-1.0}; // the last update of a playing movie

        template <typename T>
        T peek(uint8_t *rdram, uint32_t address)
        {
            T v{};
            if (const uint8_t *p = getConstMemPtr(rdram, address))
                std::memcpy(&v, p, sizeof v);
            return v;
        }

        void padRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t port = getRegU32(ctx, 4), slot = getRegU32(ctx, 5), data = getRegU32(ctx, 6);
            g_padRead(rdram, ctx, runtime);
            if (getRegU32(ctx, 2) == 0u || port != 0u || slot != 0u)
                return;
            const uint16_t pressed = static_cast<uint16_t>(~peek<uint16_t>(rdram, data + 2u));
            const uint16_t fresh = pressed & static_cast<uint16_t>(~g_held);
            g_held = pressed;
            if (fresh & (kCross | kStart))
            {
                g_pending = true;
                g_pressedAt = gameClockSeconds();
                if (std::getenv("CW_MOVIE_DEBUG"))
                    std::fprintf(stderr, "[movies-debug] fresh press %04x\n", fresh);
            }
        }

        void update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t self = getRegU32(ctx, 4);
            if (std::getenv("CW_MOVIE_DEBUG"))
            {
                static auto last = std::chrono::steady_clock::now();
                if (g_pending || std::chrono::steady_clock::now() - last > std::chrono::seconds(2))
                {
                    last = std::chrono::steady_clock::now();
                    std::fprintf(stderr, "[movies-debug] update %08x playing %u bink %08x mode %u pending %d\n", self,
                                 self ? peek<uint8_t>(rdram, self + 0xB4u) : 0u, self ? peek<uint32_t>(rdram, self + 0x6Cu) : 0u,
                                 self ? peek<uint32_t>(rdram, self + 0x74u) : 0u, g_pending ? 1 : 0);
                }
            }
            if (self && peek<uint8_t>(rdram, self + 0xB4u) != 0u)
                g_lastPlayed.store(gameClockSeconds(), std::memory_order_relaxed);
            // +0x74 is the play mode: 2 plays once (at the last frame the update stops the movie),
            // anything else loops (the front end's background), which a menu's Cross must not end.
            const bool playing = self && peek<uint8_t>(rdram, self + 0xB4u) != 0u && peek<uint32_t>(rdram, self + 0x6Cu) != 0u &&
                                 peek<uint32_t>(rdram, self + 0x74u) == 2u;
            // A press older than half a second is a menu press, not one for this movie.
            if (g_pending && gameClockSeconds() - g_pressedAt > 0.5)
                g_pending = false;
            if (!playing || !g_pending || !g_stop)
            {
                g_update(rdram, ctx, runtime);
                return;
            }
            g_pending = false;
            const uint32_t bink = peek<uint32_t>(rdram, self + 0x6Cu);
            g_stop(rdram, ctx, runtime); // this and the update's second argument, as the game calls it
            std::fprintf(stderr, "[movies] Cross or Start: movie (Bink %08x) %s\n", bink,
                         peek<uint8_t>(rdram, self + 0xB4u) == 0u ? "skipped" : "still playing");
        }

        bool wrap(PS2Runtime &runtime, uint32_t address, PS2Runtime::RecompiledFunction &original,
                  PS2Runtime::RecompiledFunction hook)
        {
            original = runtime.lookupFunction(address);
            if (!original)
                return false;
            runtime.replaceFunction(address, hook);
            return true;
        }
    }

    bool moviePlaying()
    {
        const double last = g_lastPlayed.load(std::memory_order_relaxed);
        return last >= 0.0 && gameClockSeconds() - last < 0.25;
    }

    bool installMovieSkip(PS2Runtime &runtime)
    {
        g_stop = runtime.lookupFunction(kMoviePlayerStop);
        const bool ok = g_stop && wrap(runtime, kScePadRead, g_padRead, padRead) && wrap(runtime, kMoviePlayerUpdate, g_update, update);
        std::fprintf(stderr, "[movies] Cross or Start skips a movie%s\n", ok ? "" : " (hooks missing)");
        return ok;
    }
}
