// The clock for host code whose timing the game can see (the movie skip's press window, the
// host speech player's line length): the wall clock, or in deterministic runs (--deterministic,
// docs/NATIVE_PORT.md V2) the VBlanks since boot at 59.94 a second, so two runs agree.
#pragma once

#include "ps2x/deterministic.h"

#include <chrono>

namespace cw::host
{
    inline double gameClockSeconds()
    {
        if (ps2x::deterministicTiming())
            return static_cast<double>(ps2x::g_vblanksSinceBoot.load(std::memory_order_relaxed)) * 1001.0 / 60000.0;
        static const auto start = std::chrono::steady_clock::now();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }
}
