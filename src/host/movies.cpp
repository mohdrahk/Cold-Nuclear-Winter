// Bink movies: skipped on the host with --no-movies.
//
// The game plays its movies with Bink, whose IOP module (RAD_IOP_SIDE) reads
// the .BIK file from the disc and talks to the EE over SIF command 6. An
// open is EE to IOP command 6 with opt 1; the module answers with command 6,
// type 1, and the payload {1, handle, 0, size}, where the handle is the file's
// LSN with the top bit set. The stream used to stop after its first blocks
// because Bink's EE side sends its next read request with isceSifSendCmd,
// which was left recompiled (docs/bink_stall.md); it is now bound to the
// runtime, and movies play. With --no-movies the host answers every open with
// handle 0 and size 0, the answer the old runtime gave because its IOP could
// not open files, and the game goes on without the movie.

#include "movies.h"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <string>

namespace ps2_stubs
{
    // ps2xRuntime's IOP-to-EE SIF command delivery (Kernel/Stubs/SIF.cpp).
    bool dispatchSifCommand(uint8_t *rdram, PS2Runtime *runtime, uint32_t commandId, const void *packet, size_t packetSize) noexcept;
}

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kBinkCommand = 6u;
        constexpr uint32_t kOpenOpt = 1u;

        bool g_skip = false;
        bool g_introsOnly = false;
        bool g_storyStarted = false;
    }

    void installMovies(bool skip, bool introsOnly)
    {
        g_skip = skip;
        g_introsOnly = skip && introsOnly;
        std::fprintf(stderr, "[movies] %s\n",
                     !skip ? "played by Bink's IOP module"
                     : g_introsOnly ? "intros skipped: Bink opens fail until the first story level loads"
                                    : "skipped: every Bink open fails");
    }

    bool moviesSkipped()
    {
        return g_skip;
    }

    bool storyStarted()
    {
        return g_storyStarted;
    }

    void noteLevelOpen(const std::string &ps2Path)
    {
        if (g_storyStarted)
            return;
        // A story level is a .DFF directly in LEVELS\PS2 (not SKINS\ or WEAPONS\), other than the
        // loading screen LASL and the front end N_FE. Its cutscenes need Bink: the PRBR opening
        // waits forever on a movie answered with no file (Kim frozen in the cell, 2026-11-07).
        std::string upper = ps2Path;
        for (char &c : upper)
        {
            c = char(std::toupper(static_cast<unsigned char>(c)));
            if (c == '/')
                c = '\\';
        }
        const std::string dir = "\\LEVELS\\PS2\\";
        const size_t at = upper.find(dir);
        if (at == std::string::npos || upper.find(".DFF") == std::string::npos)
            return;
        const std::string name = upper.substr(at + dir.size());
        if (name.find('\\') != std::string::npos || name.rfind("LASL.", 0) == 0 || name.rfind("N_FE.", 0) == 0)
            return;
        g_storyStarted = true;
        if (!g_introsOnly || !g_skip)
            return;
        g_skip = false;
        std::fprintf(stderr, "[movies] %s opened: movies play from here on\n", ps2Path.c_str());
    }

    bool movieCommand(uint8_t *rdram, PS2Runtime *runtime, uint32_t commandId, const uint32_t (&words)[12])
    {
        // Bink's control commands (everything but the 4 KB reads, opt 0) with the time since
        // start: when a movie opens and closes, and so how long it played.
        if (commandId == kBinkCommand && words[3] != 0u)
        {
            static const auto start = std::chrono::steady_clock::now();
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            std::fprintf(stderr, "[movies] %.2f s: EE -> IOP Bink opt %u (%08x %08x %08x)\n", t, words[3], words[4],
                         words[5], words[6]);
        }
        if (!g_skip || commandId != kBinkCommand || words[3] != kOpenOpt)
            return false;
        // Command 6, type 1: open done, handle 0, size 0.
        const uint32_t reply[8] = {0x20u, 0u, kBinkCommand, kOpenOpt, 1u, 0u, 0u, 0u};
        // The front end retries its movie every frame or so; log the first few.
        static unsigned opens = 0;
        if (++opens <= 5u)
            std::fprintf(stderr, "[movies] Bink open #%u (IOP buffer 0x%08x) answered with no file\n", opens, words[4]);
        (void)ps2_stubs::dispatchSifCommand(rdram, runtime, kBinkCommand, reply, sizeof reply);
        return true;
    }
}
