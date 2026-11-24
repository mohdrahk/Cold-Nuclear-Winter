// The native renderer in the game's window (docs/NATIVE_PORT.md, R5): `[display] native = true`
// or --native. The game publishes its scene to the shared memory ring (scene_capture.h) and, at
// the first frame, loads cw-native.dll, which draws the ring into a child window over the game
// window. The GS renderer still runs underneath and shows whenever the native picture hides
// (movies, loading screens, the F1 and F10 menus) or if the DLL is missing.

#pragma once

#include <string>

class PS2Runtime;

namespace cw::host
{
    // disc: the image or folder the game runs from (the DLL reads level files from it).
    bool installNativeRenderer(PS2Runtime &runtime, const std::string &disc);
    // Stops the render thread; call before the game window closes.
    void closeNativeRenderer();
}
