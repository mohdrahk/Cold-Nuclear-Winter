// The native renderer in the game's window (docs/NATIVE_PORT.md, R5): `[display] native = true`
// or --native. The game publishes its scene to the shared memory ring (scene_capture.h) and, at
// the first frame, loads cw-native.dll, which draws the ring into a child window over the game
// window. By default the GS draws nothing underneath (the runtime's null GS, renderer "none",
// docs/NATIVE_PORT.md R7): the native picture keeps its last frame through loads, and the F1 and
// F10 menus come to it as a picture drawn over it (the runtime's overlay sink). CW_NATIVE_GS=1
// keeps the GS renderer drawing underneath, shown whenever the native picture hides (half a
// second without new frames) or if the DLL is missing.

#pragma once

#include <string>

class PS2Runtime;

namespace cw::host
{
    // disc: the image or folder the game runs from (the DLL reads level files from it).
    // noGS: the GS draws nothing under the native picture (the runtime runs its null GS).
    bool installNativeRenderer(PS2Runtime &runtime, const std::string &disc, bool noGS);
    // Stops the render thread; call before the game window closes.
    void closeNativeRenderer();
}
