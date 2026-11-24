// MathEngine Karma (the game's physics, 1.3.1 build 631) reports problems through three small
// message functions that pass their text to a handler the game never prints: the simulation's
// error callback ("MdtDefaultSimErrorCallBack: Error in simulation."), the collision code's
// "Very high angular velocity detected ... capping the number of substeps" and the solver's
// "Memory pool not large enough in MdtSolverPoolAlloc" all go through them. Shot soldiers that
// sink into floors, pass through walls or fly (owner, 2026-11-21) are the kind of thing these
// report, so each call is logged here with the game frame: "[karma] frame N kind: text".
//
// The functions were found from the strings' references in the retail ELF
// (build/r8/pw/xref.py): 0x004db860, 0x004db8b8 and 0x004db908, three 76-byte siblings in the
// Karma library, called with the message (or its format) in one of the argument registers.
// Each argument that points at printable text in guest RAM is printed; numbers are printed as
// they are. Repeats are counted and summarised so a message every frame does not flood the log.
//
// Also here: the physics tick lengths and world collision counts every 300 game frames
// ("[karma-step]"), each soldier's death ("HumanCharacter::Die"), and with CW_KARMA_TRACE=1 every
// body's query for level triangles ("[karma-q]", read by tools/karma/sink.py). The ragdolls turned
// out to be the PS2 solver's fault, not the messages': see karma_vanilla.cpp.

#include "karma_watch.h"

#include "ps2_runtime.h"
#include "recorder.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

namespace cw::host
{
    namespace
    {
        struct Site
        {
            uint32_t address;
            const char *kind;
            PS2Runtime::RecompiledFunction original = nullptr;
        };
        Site g_sites[3] = {{0x004db860u, "info"}, {0x004db8b8u, "warning"}, {0x004db908u, "error"}};
        std::mutex g_mutex;
        std::map<std::string, uint64_t> g_seen;

        // Printable text at a guest address, or "" when it is not.
        std::string guestText(uint8_t *rdram, uint32_t address)
        {
            if (address < 0x00100000u || address >= 0x02000000u)
                return {};
            const uint8_t *p = getConstMemPtr(rdram, address);
            if (!p)
                return {};
            std::string s;
            for (size_t i = 0; i < 200; ++i)
            {
                const uint8_t c = p[i];
                if (c == 0)
                    break;
                if (c < 0x20 && c != '\n' && c != '\t')
                    return {};
                if (c >= 0x7F)
                    return {};
                s.push_back(static_cast<char>(c == '\n' ? ' ' : c));
            }
            return s.size() >= 4 ? s : std::string{};
        }

        void log(int which, uint8_t *rdram, R5900Context *ctx)
        {
            std::string text;
            for (int r = 4; r <= 7; ++r)
            {
                const uint32_t v = getRegU32(ctx, r);
                const std::string s = guestText(rdram, v);
                if (!text.empty())
                    text += " | ";
                text += s.empty() ? std::to_string(static_cast<int32_t>(v)) : "\"" + s + "\"";
            }
            const uint32_t ra = getRegU32(ctx, 31);
            std::lock_guard<std::mutex> lock(g_mutex);
            uint64_t &count = g_seen[text];
            ++count;
            // The first time, then at 10, 100, 1000 ... repeats.
            if (count == 1 || count == 10 || count == 100 || count == 1000 || count % 10000 == 0)
                std::fprintf(stderr, "[karma] frame %llu %s (x%llu, from 0x%08x): %s\n",
                             static_cast<unsigned long long>(gameFrames()), g_sites[which].kind,
                             static_cast<unsigned long long>(count), ra, text.c_str());
        }

        template <int Which>
        void hook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            log(Which, rdram, ctx);
            g_sites[Which].original(rdram, ctx, runtime);
        }

        // The physics tick (FUN_00116fd8, this in a0, the step in f12): the game's Ticker turns the
        // real time since the last frame into base steps (capped at 10), and FUN_00116c70 runs
        // them as ticks of up to three base steps plus a remainder, each scaled and capped at
        // 0.3 s. Hitches therefore give Karma longer steps. Summarised every 300 game frames:
        // "[karma-step] frames A-B: N ticks, step min..max ms, over 34 ms: K".
        constexpr uint32_t kTick = 0x00116fd8u;
        PS2Runtime::RecompiledFunction g_tick = nullptr;
        struct StepStats
        {
            uint64_t firstFrame = ~0ull, ticks = 0, long34 = 0;
            float min = 1e9f, max = 0.f;
            uint64_t atoms = 0, atomTris = 0, worldTris = 0; // world collision, see below
        } g_steps;

        // The game's world collision for Karma bodies: FUN_00117848 is called per RpAtomic near a
        // body and passes FUN_001178b0 to RW's collision test, which adds each atomic triangle it
        // is given to Karma's triangle list; FUN_00117ab8 does the same for world-sector
        // triangles. Both warn "Run out of space to hold all the BSP triangles" when the list is
        // full. Counted into the [karma-step] summary.
        PS2Runtime::RecompiledFunction g_atomCb = nullptr, g_atomTri = nullptr, g_worldTri = nullptr;
        void atomCbHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                ++g_steps.atoms;
            }
            g_atomCb(rdram, ctx, runtime);
        }
        void atomTriHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                ++g_steps.atomTris;
            }
            g_atomTri(rdram, ctx, runtime);
        }
        void worldTriHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                ++g_steps.worldTris;
            }
            g_worldTri(rdram, ctx, runtime);
        }

        // The triangles the generator returned: 0x1c-byte entries, the first three words pointers to
        // the corners (world space), the fourth to the face normal. For each triangle whose face the
        // body's centre lies over, the centre's height above its plane; the lowest is returned, so a
        // body resting on a floor gives about its own half thickness and one through it a negative
        // number. 1e9 when the centre is over no triangle.
        float deepest(uint8_t *rdram, uint32_t list, int32_t count, const float p[3])
        {
            float best = 1e9f;
            for (int32_t i = 0; i < count && i < 512; ++i)
            {
                const uint8_t *e = getConstMemPtr(rdram, list + 0x1cu * static_cast<uint32_t>(i));
                if (!e)
                    break;
                uint32_t at[4];
                std::memcpy(at, e, sizeof(at));
                float v[3][3], n[3];
                bool ok = true;
                for (int k = 0; k < 3 && ok; ++k)
                    if (const uint8_t *q = getConstMemPtr(rdram, at[k]))
                        std::memcpy(v[k], q, sizeof(v[k]));
                    else
                        ok = false;
                if (!ok)
                    continue;
                if (const uint8_t *q = getConstMemPtr(rdram, at[3]))
                    std::memcpy(n, q, sizeof(n));
                else
                    continue;
                const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (!(len > 1e-6f))
                    continue;
                for (float &c : n)
                    c /= len;
                // Over the face: the centre's projection is on the same side of all three edges
                // (either winding).
                int sides = 0;
                for (int k = 0; k < 3; ++k)
                {
                    const float *a = v[k], *b = v[(k + 1) % 3];
                    const float e0[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
                    const float e1[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
                    const float c[3] = {e0[1] * e1[2] - e0[2] * e1[1], e0[2] * e1[0] - e0[0] * e1[2], e0[0] * e1[1] - e0[1] * e1[0]};
                    sides += c[0] * n[0] + c[1] * n[1] + c[2] * n[2] >= 0.f ? 1 : -1;
                }
                if (sides != 3 && sides != -3)
                    continue;
                const float h = (p[0] - v[0][0]) * n[0] + (p[1] - v[0][1]) * n[1] + (p[2] - v[0][2]) * n[2];
                best = h < best ? h : best;
            }
            return best;
        }

        // FUN_001177b0 is the game's McdGenericTriList generator, Karma's request for the level
        // triangles near one model: a0 a model pair on the stack, a1 the triangle
        // array, a2 the model's position, f12 its radius, a3 the array's size; it returns the
        // count. It asks FUN_001e1100 for every room the sphere overlaps and that walks the room's
        // atomics. With CW_KARMA_TRACE=1 each call is logged:
        // "[karma-q] frame F pos x y z r R tris N depth D" (see deepest).
        PS2Runtime::RecompiledFunction g_query = nullptr;
        const bool g_trace = std::getenv("CW_KARMA_TRACE") != nullptr;
        void queryHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!g_trace)
            {
                g_query(rdram, ctx, runtime);
                return;
            }
            const uint32_t at = getRegU32(ctx, 6);
            const float radius = ctx->f[12];
            float pos[3] = {};
            // a0 and the position point into the collision pass's stack, so nothing here names the
            // body; tools/karma/sink.py follows bodies from frame to frame by position instead.
            if (const uint8_t *p = getConstMemPtr(rdram, at))
                std::memcpy(pos, p, sizeof(pos));
            const uint32_t list = getRegU32(ctx, 5);
            g_query(rdram, ctx, runtime);
            const int32_t tris = static_cast<int32_t>(getRegU32(ctx, 2));
            const float depth = deepest(rdram, list, tris, pos);
            std::lock_guard<std::mutex> lock(g_mutex);
            std::fprintf(stderr, "[karma-q] frame %llu pos %.3f %.3f %.3f r %.3f tris %d depth %.2f\n",
                         static_cast<unsigned long long>(gameFrames()), pos[0], pos[1], pos[2], radius, tris, depth);
        }

        // HumanCharacter::Die (0x001d26e8, slot 38): a soldier killed, which is when the ragdoll
        // takes over.
        PS2Runtime::RecompiledFunction g_die = nullptr;
        void dieHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            std::fprintf(stderr, "[karma] frame %llu: HumanCharacter::Die 0x%08x\n",
                         static_cast<unsigned long long>(gameFrames()), getRegU32(ctx, 4));
            g_die(rdram, ctx, runtime);
        }

        void tickHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const float dt = ctx->f[12];
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                const uint64_t frame = gameFrames();
                if (g_steps.firstFrame == ~0ull)
                    g_steps.firstFrame = frame;
                ++g_steps.ticks;
                g_steps.min = dt < g_steps.min ? dt : g_steps.min;
                g_steps.max = dt > g_steps.max ? dt : g_steps.max;
                if (dt > 0.034f)
                    ++g_steps.long34;
                if (frame >= g_steps.firstFrame + 300u)
                {
                    std::fprintf(stderr, "[karma-step] frames %llu-%llu: %llu ticks, step %.1f..%.1f ms, over 34 ms: %llu; "
                                         "world collision: %llu atomics, %llu atomic and %llu sector triangles\n",
                                 static_cast<unsigned long long>(g_steps.firstFrame),
                                 static_cast<unsigned long long>(frame), static_cast<unsigned long long>(g_steps.ticks),
                                 g_steps.min * 1000.f, g_steps.max * 1000.f, static_cast<unsigned long long>(g_steps.long34),
                                 static_cast<unsigned long long>(g_steps.atoms), static_cast<unsigned long long>(g_steps.atomTris),
                                 static_cast<unsigned long long>(g_steps.worldTris));
                    g_steps = StepStats{};
                }
            }
            g_tick(rdram, ctx, runtime);
        }
    }

    bool installKarmaWatch(PS2Runtime &runtime)
    {
        installFrameClock(runtime);
        PS2Runtime::RecompiledFunction hooks[3] = {hook<0>, hook<1>, hook<2>};
        bool ok = true;
        for (int i = 0; i < 3; ++i)
        {
            g_sites[i].original = runtime.lookupFunction(g_sites[i].address);
            if (!g_sites[i].original)
            {
                std::fprintf(stderr, "[karma] no function at 0x%08x (%s)\n", g_sites[i].address, g_sites[i].kind);
                ok = false;
                continue;
            }
            runtime.replaceFunction(g_sites[i].address, hooks[i]);
        }
        g_tick = runtime.lookupFunction(kTick);
        if (g_tick)
            runtime.replaceFunction(kTick, tickHook);
        else
        {
            std::fprintf(stderr, "[karma] no function at 0x%08x (physics tick)\n", kTick);
            ok = false;
        }
        struct Extra
        {
            uint32_t address;
            PS2Runtime::RecompiledFunction *original;
            PS2Runtime::RecompiledFunction hook;
        } extras[] = {{0x00117848u, &g_atomCb, atomCbHook}, {0x001178b0u, &g_atomTri, atomTriHook},
                      {0x00117ab8u, &g_worldTri, worldTriHook}, {0x001d26e8u, &g_die, dieHook}, {0x001177b0u, &g_query, queryHook}};
        for (const Extra &e : extras)
        {
            *e.original = runtime.lookupFunction(e.address);
            if (*e.original)
                runtime.replaceFunction(e.address, e.hook);
            else
            {
                std::fprintf(stderr, "[karma] no function at 0x%08x\n", e.address);
                ok = false;
            }
        }
        return ok;
    }
}
