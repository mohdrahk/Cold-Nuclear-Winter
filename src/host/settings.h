// coldwinter.toml: the player's settings (docs/LAUNCHER.md, step 4).
// Only options the Phase 4 runtime can honour are here; display options arrive with Phase 5.
// A small TOML subset: [section] headers, key = value lines, # comments, booleans, integers, floats
// and double-quoted strings. Pure apart from loadSettings and saveSettings, and uses only the
// standard library, so it can be tested with no runtime.

#pragma once

#include <string>
#include <vector>

namespace cw::host
{
    // Written as settings_version in [general]. 3: 0.3, whose fast loading differs from the one
    // older files saved off (parseSettings).
    inline constexpr int kSettingsVersion = 3;

    struct Settings
    {
        // [general]
        bool skipIntros = false;
        bool pauseOnFocusLoss = true;
        bool checkForUpdates = true;
        bool fastLoading = true; // run as fast as the PC allows while a level loads (load_speed.cpp)
        // [input]
        double stickDeadzone = 0.15; // 0.0 to 0.9
        std::string padDevice = "";  // empty: the first controller found
        // [audio]
        int masterVolume = 100; // 0 to 100
        // [display]
        std::string aspect = "4:3"; // "4:3" or "16:9" (widens the gameplay camera, src/host/widescreen.cpp)
        std::string renderer = "parallel"; // "parallel" (paraLLEl-GS) or "pcsx2" (cw-gs.dll, docs/PCSX2_GS.md)
        std::string pcsx2Api = "dx11";     // renderer = "pcsx2": "dx11", "dx12" or "vulkan"
        int pcsx2Scale = 2;                // renderer = "pcsx2": internal resolution, 1 to 4
        bool native = false;               // draw with the native renderer (cw-native.dll); the GS then draws nothing
        int frameRate = 60;                // 60 or 30: 60 halves each level's frame interval (src/host/frame_rate.cpp)
    };

    // Reads settings from text. Never throws and never fails: anything it can't use keeps its
    // default and adds one line to warnings (if not null) that names the line number.
    // Warned about: unknown sections, unknown keys, a value of the wrong type, a value out of range,
    // and lines that aren't a section, a key = value pair, a comment or blank.
    Settings parseSettings(const std::string &text, std::vector<std::string> *warnings = nullptr);

    // Writes every setting, one section per struct group in the order above, so that
    // parseSettings(formatSettings(s)) gives back s with no warnings.
    std::string formatSettings(const Settings &settings);

    // A missing file gives the defaults with no warning.
    Settings loadSettings(const std::string &path, std::vector<std::string> *warnings = nullptr);

    // Writes to path + ".tmp" and renames it over path, so a crash can't leave half a file.
    // Returns false if it could not write.
    bool saveSettings(const std::string &path, const Settings &settings);
}
