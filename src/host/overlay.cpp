#include "overlay.h"

#include "native_renderer.h"
#include "overlay_logic.h"

#include "ps2_runtime.h"
#include "raylib.h"
#include "runtime/gs/gs_pcsx2_backend.h"
#include "runtime/host_settings.h"
#include "rw_world.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace cw::host
{
    namespace
    {
        struct OverlayState : OverlayModel
        {
            std::filesystem::path path;
        } g;

        constexpr int kRowCount = kOverlayRowCount;
        const char *kRows[kRowCount] = {"Skip intros", "Pause on focus loss", "Fast loading",
                                        "Volume", "Stick deadzone", "Pad device"};

        void applyToRuntime()
        {
            ps2x::hostSettings().volume = g.settings.masterVolume;
            ps2x::hostSettings().stickDeadzone = static_cast<float>(g.settings.stickDeadzone);
            ps2x::hostSettings().fastLoading = g.settings.fastLoading;
            ps2x::hostSettings().padDevice = g.settings.padDevice;
        }

        void saveSettings()
        {
            if (!cw::host::saveSettings(g.path.string(), g.settings))
                std::fprintf(stderr, "[overlay] cannot write %s\n", g.path.string().c_str());
        }

        std::string valueText(int row)
        {
            const auto onOff = [](bool value) { return value ? "On" : "Off"; };
            switch (row)
            {
            case 0: return onOff(g.settings.skipIntros);
            case 1: return onOff(g.settings.pauseOnFocusLoss);
            case 2: return onOff(g.settings.fastLoading);
            case 3: return std::to_string(g.settings.masterVolume) + "%";
            case 4: return std::to_string(static_cast<int>(g.settings.stickDeadzone * 100.0 + 0.5)) + "%";
            default: return g.settings.padDevice.empty() ? "(first controller)" : g.settings.padDevice;
            }
        }

        void overlayInit(PS2Runtime &, void *)
        {
            std::fprintf(stderr, "[overlay] F10 opens the settings\n");
        }

        void overlayDraw(PS2Runtime &, void *)
        {
            cw::host::drawNativeWorld();
            OverlayKeys keys;
            keys.f10 = IsKeyPressed(KEY_F10);
            keys.escape = IsKeyPressed(KEY_ESCAPE);
            keys.up = IsKeyPressed(KEY_UP);
            keys.down = IsKeyPressed(KEY_DOWN);
            keys.left = IsKeyPressed(KEY_LEFT);
            keys.right = IsKeyPressed(KEY_RIGHT);
            keys.enter = IsKeyPressed(KEY_ENTER);
            if (applyOverlayKeys(g, keys))
            {
                applyToRuntime();
                saveSettings();
            }
            // PCSX2's GS window covers this one: hidden while the overlay is open.
            ps2x::pcsx2_gs::setOverlay(ps2x::pcsx2_gs::kHostOverlay, g.open);
            if (!g.open)
                return;

            const int x = 40, y = 40, width = 560;
            const int height = 46 + kRowCount * 34;
            DrawRectangle(x, y, width, height, Color{0, 0, 0, 210});
            DrawRectangleLines(x, y, width, height, Color{255, 255, 255, 220});
            DrawText("Settings  (F10 closes)", x + 16, y + 12, 22, RAYWHITE);
            for (int row = 0; row < kRowCount; ++row)
            {
                const int lineY = y + 46 + row * 34;
                const bool selected = row == g.row;
                if (selected)
                    DrawRectangle(x + 8, lineY - 4, width - 16, 30, Color{60, 90, 160, 220});
                DrawText(kRows[row], x + 20, lineY, 20, RAYWHITE);
                DrawText(valueText(row).c_str(), x + 320, lineY, 20, RAYWHITE);
            }
        }
    }

    bool overlayOpen()
    {
        return g.open;
    }

    void installOverlay(PS2Runtime &runtime, const std::filesystem::path &settingsPath, const Settings &settings)
    {
        g.settings = settings;
        g.path = settingsPath;
        g.open = false;
        g.row = 0;
        // The shutdown callback runs before the runtime closes the window: the native renderer's
        // child window and render thread go first (native_renderer.h).
        runtime.setDebugUiCallbacks(&overlayInit, &overlayDraw,
                                    [](PS2Runtime &, void *) { closeNativeRenderer(); }, nullptr);
    }
}
