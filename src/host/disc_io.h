// Serves the game's cdrom0: file I/O from the disc layer. See disc_io.cpp.

#pragma once

#include "disc/disc.h"

class PS2Runtime;

namespace cw::host
{
    struct DiscIoOptions
    {
        // Ask the runtime to stop at the first cdrom0: path the disc lacks
        // (the smoke run's checkpoint).
        bool stopOnMiss = false;
        // Do not load RWA.IRX: the host stands in for it (rwa.cpp). Its load
        // still succeeds, so the game goes on as if the module were running.
        bool skipRwa = false;
    };

    // Replaces the bound sceOpen, sceClose, sceLseek, sceRead and
    // sceSifLoadModule entries in the function table. cdrom0: paths go to
    // the disc; every other path goes to the runtime's handler as before.
    void installDiscIo(PS2Runtime &runtime, const disc::Disc &disc, const DiscIoOptions &options);
}
