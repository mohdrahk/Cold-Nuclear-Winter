// R0 of docs/NATIVE_PORT.md: a read-only capture of RenderWare's scene, per game frame, for a
// native renderer to draw from (Burnout 3 Native captures its scene the same way, at the
// game's own render functions). Every hook calls the original first or after reading; nothing
// in guest memory is written.
//
// File format (little endian), version 3:
//   header   "CWSC" u32 version
//   record   u32 type, u32 payload size, payload
// Types and payloads are in scene_capture.cpp and read by tools/render/scene_dump.py.

#pragma once

#include <string>

class PS2Runtime;

namespace cw::host
{
    // --capture-scene PATH [--capture-every N [--capture-run R]]: capture every Nth game frame
    // (1 = all), and with R > 1 the R - 1 frames before each as well, so an offline render can
    // build the post pass's blur from the frames before (docs/NATIVE_PORT.md, "Runs"). The GS
    // pictures (PS2X_DUMP_FRAMES_DIR) are still saved for every Nth frame only.
    bool installSceneCapture(PS2Runtime &runtime, const std::string &path, unsigned every = 1, unsigned run = 1);
    // --scene-ring: R5's live link, the same records every frame into a shared memory ring
    // (src/cwasset/scene_ring.h) that cwreplay --live draws from. Works with or without a file.
    bool installSceneRing(PS2Runtime &runtime, const std::string &name);
    // A file the game opened (disc_io.cpp): .DFF files go to the capture as record 13, so the
    // live renderer loads the same level files.
    void noteSceneFile(const std::string &path);
    // Runs once on the game thread right after the ring's first frame (native_renderer.cpp).
    void setSceneFirstFrameHook(void (*hook)());
    void closeSceneCapture();
}
