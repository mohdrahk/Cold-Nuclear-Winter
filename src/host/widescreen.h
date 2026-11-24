// 16:9 for the gameplay and first-person weapon cameras. See widescreen.cpp.
#pragma once

class PS2Runtime;

namespace cw::host
{
    // Wraps RwCameraSetViewWindow (0x00413ae8). While ps2x::hostSettings().aspect is "16:9",
    // the two calls that set up the gameplay camera and the weapon camera get a view window
    // 4/3 wider; every other camera is left as the game set it.
    void installWidescreen(PS2Runtime &runtime);
}
