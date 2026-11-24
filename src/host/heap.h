// Guest memory layout: keeps the runtime's own guest RAM below the image so
// the game's malloc heap is the one it has on hardware. Call before loadELF.
#pragma once

class PS2Runtime;

namespace cw::host
{
    void installHeapLayout(PS2Runtime &runtime);
}
