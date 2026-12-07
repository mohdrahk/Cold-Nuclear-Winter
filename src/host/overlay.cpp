#include "overlay.h"

#include "frame_rate.h"
#include "native_renderer.h"
#include "overlay_logic.h"
#include "update_prompt.h"

#include "ps2_runtime.h"
#include "raylib.h"
#include "runtime/gs/gs_pcsx2_backend.h"
#include "runtime/host_settings.h"
#include "runtime/settings_menu.h"
#include "rw_world.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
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
                                        "Volume", "Stick deadzone", "Pad device", "Frame rate", "Updates"};

        void applyToRuntime()
        {
            ps2x::hostSettings().volume = g.settings.masterVolume;
            ps2x::hostSettings().stickDeadzone = static_cast<float>(g.settings.stickDeadzone);
            ps2x::hostSettings().fastLoading = g.settings.fastLoading;
            ps2x::hostSettings().padDevice = g.settings.padDevice;
            setFrameRate(g.settings.frameRate);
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
            case kOverlayFrameRateRow: return std::to_string(g.settings.frameRate) + " fps";
            case kOverlayUpdateRow: return updateStatusText();
            default: return g.settings.padDevice.empty() ? "(first controller)" : g.settings.padDevice;
            }
        }

        void overlayInit(PS2Runtime &, void *)
        {
            std::fprintf(stderr, "[overlay] F10 opens the settings\n");
        }

        // A key that went down since the last draw. The window loop polls input every half
        // millisecond between draws (ps2_runtime.cpp), and raylib's IsKeyPressed holds only until
        // the next poll: read here, in the draw, it missed most presses whenever the game had no
        // new frame to show (the front end under the native renderer). A key held down is seen.
        bool pressedSinceDraw(int key)
        {
            static bool down[KEY_KB_MENU + 1] = {};
            const bool now = IsKeyDown(key);
            const bool pressed = now && !down[key];
            down[key] = now;
            return pressed || IsKeyPressed(key);
        }

        void overlayDraw(PS2Runtime &, void *)
        {
            cw::host::drawNativeWorld();
            OverlayKeys keys;
            keys.f10 = pressedSinceDraw(KEY_F10);
            keys.escape = pressedSinceDraw(KEY_ESCAPE);
            keys.up = pressedSinceDraw(KEY_UP);
            keys.down = pressedSinceDraw(KEY_DOWN);
            keys.left = pressedSinceDraw(KEY_LEFT);
            keys.right = pressedSinceDraw(KEY_RIGHT);
            keys.enter = pressedSinceDraw(KEY_ENTER);
            // Checks: CW_OVERLAY_OPEN_AT=S opens the overlay once, S seconds after the window opened.
            static const char *openAt = std::getenv("CW_OVERLAY_OPEN_AT");
            static bool opened = false;
            if (openAt && !opened && GetTime() >= std::atof(openAt))
            {
                opened = true;
                g.open = true;
            }
            if (applyOverlayKeys(g, keys))
            {
                applyToRuntime();
                saveSettings();
            }
            if (g.installRequested)
            {
                g.installRequested = false;
                startUpdateInstall(); // only when an update is available
            }
            // PCSX2's GS window covers this one: hidden while the overlay is open.
            ps2x::pcsx2_gs::setOverlay(ps2x::pcsx2_gs::kHostOverlay, g.open);
            if (!g.open)
            {
                // For 15 s after the check finds a release, a line in the corner points to F10.
                const double since = secondsSinceUpdateFound();
                if (since >= 0.0 && since < 15.0 && updateState() == UpdateState::Available)
                {
                    const std::string text = "Update " + updateTag() + " available: F10";
                    ps2x::markOverlayDrawn();
                    DrawRectangle(16, 16, MeasureText(text.c_str(), 20) + 24, 34, Color{0, 0, 0, 190});
                    DrawText(text.c_str(), 28, 23, 20, RAYWHITE);
                }
                return;
            }

            ps2x::markOverlayDrawn();
            const int x = 40, y = 40, width = 640;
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
                DrawText(valueText(row).c_str(), x + 250, lineY, 20, RAYWHITE);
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
