// The F10 settings overlay (docs/LAUNCHER.md, step 4). Drawn with raylib from the runtime's
// debug UI hook, so it sits on top of the game frame without a second window. Changes apply to
// ps2x::hostSettings() at once and are written to coldwinter.toml.

#pragma once

#include "settings.h"

#include <filesystem>

class PS2Runtime;

namespace cw::host
{
    // Must be called before runtime.initialize(), which invokes the hook once after the window
    // exists. Settings are the values already loaded from settingsPath.
    void installOverlay(PS2Runtime &runtime, const std::filesystem::path &settingsPath, const Settings &settings);
    // True while the F10 overlay is open (read from cw-native.dll's render thread).
    bool overlayOpen();
}
