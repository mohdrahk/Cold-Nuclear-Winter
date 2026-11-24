// Guest memory layout.
//
// The game's malloc is newlib's, on libkernl's sbrk: the heap starts at
// `_end` (0x00950e80 with netgame.rel linked in) and grows up to what
// EndOfHeap returns. On the EE kernel that is the base of the main thread's
// stack: crt0 calls SetupThread(stack -1, 0x40000), which puts the stack in
// the last 256 KB of RAM, and SetupHeap(_end, -1), which ends the heap there,
// at 0x01fc0000.
//
// By default the runtime keeps its own guest RAM (RPC and TLS pools, its
// heap for guestMalloc, the stacks of the callbacks it runs on guest
// threads) at 0x01f00000 and up, so the game's heap ended lower. The host
// first moved the runtime heap off the game's (it used to sit at `_end` and
// corrupt newlib's chunks) to 0x01e00000, which cost the game 1.75 MB against
// hardware. With netgame.rel resident as well, PRBR ran out: a 16 KB
// BaseMemAlloc failed, an effect's create gave up half done, and its destroy
// then walked an unset PTank atomic forever.
//
// PS2Recomp patch 0008 lets the host keep all of the runtime's RAM below the
// image (0x00080000 to 0x00100000, which the EE kernel area leaves to user
// code and this game never uses) and puts the main stack at the top of RAM
// as the kernel does. The runtime's SetupHeap and EndOfHeap then give the
// game the hardware heap, up to 0x01fc0000.

#include "heap.h"

#include "ps2_runtime.h"

namespace cw::host
{
    void installHeapLayout(PS2Runtime &runtime)
    {
        runtime.setReserveBelowImage(true);
    }
}
