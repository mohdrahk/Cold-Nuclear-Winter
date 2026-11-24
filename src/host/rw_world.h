// M6 instrumentation: count the sky2 world render path once a second. Read-only: every hook calls
// the original. The counts say how much world drawing a level does per second, which is the first
// number the native renderer has to match.

#pragma once

#include <cstdio>

class PS2Runtime;

namespace cw::disc
{
    class Disc;
}

namespace cw::host
{
    // Wraps the sky2 all-atomic, all-sector and all-im3d pipeline functions (--rw-world).
    // The disc, when present, lets the native path read the level's embedded RenderWare
    // geometry (CW_NATIVE_WORLD).
    void installRwWorldWatch(PS2Runtime &runtime, const cw::disc::Disc *disc = nullptr);

    void writeRwWorldSummary(std::FILE *out);

    // M6 native path: captures atomics at AtomicDefaultRenderCallBack and draws the largest one
    // with raylib in the frame callback (CW_NATIVE_WORLD=1).
    void drawNativeWorld();
    bool nativeWorldEnabled();
}
