// See native_renderer.h. windows.h stays in this file: its macros clash with ps2_runtime.h.

#include "native_renderer.h"

#include "movie_skip.h"
#include "overlay.h"
#include "scene_capture.h"

#include "../cwasset/scene_ring.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "runtime/settings_menu.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

extern "C" void *GetWindowHandle(void); // raylib: the game window's HWND

namespace cw::host
{
    namespace
    {
        // Keep in step with src/cwreplay/native_dll.cpp.
        struct CwNativeConfig
        {
            uint32_t size;
            void *parent;
            const char *disc;
            const char *ring;
            int (*hidden)(void);
            void (*log)(const char *line);
            int noGS;
        };
        using OpenFn = int (*)(const CwNativeConfig *);
        using CloseFn = void (*)(void);
        using OverlayFn = void (*)(const void *rgba, int width, int height);

        std::string g_disc;
        bool g_noGS = false;
        // The ring lives only between this process and its own cw-native.dll, so it is named per
        // process: a second instance creating the default name would reset this one's ring and
        // both would write into it (docs/HARNESS.md, "Several game instances at once").
        std::string g_ring;
        HMODULE g_module = nullptr;
        CloseFn g_close = nullptr;
        // cwnative_overlay: the window loop's overlays go to the DLL as a picture (the runtime's
        // overlay sink), so the native picture stays up under the F1 and F10 menus.
        OverlayFn g_overlay = nullptr;
        std::atomic<bool> g_overlays{false};

        void overlaySink(const uint8_t *rgba, int width, int height)
        {
            if (g_overlay)
                g_overlay(rgba, width, height);
            // Checks: CW_OVERLAY_DUMP=DIR saves the picture every 2 s as overlay_<n>_<w>x<h>.rgba
            // (cwreplay's CWREPLAY_OVERLAY draws one over a captured frame).
            static const char *dump = std::getenv("CW_OVERLAY_DUMP");
            static ULONGLONG last = 0;
            static int count = 0;
            if (dump && rgba && GetTickCount64() - last >= 2000)
            {
                last = GetTickCount64();
                const std::string path = std::string(dump) + "\\overlay_" + std::to_string(count++) + "_" +
                                         std::to_string(width) + "x" + std::to_string(height) + ".rgba";
                if (FILE *f = std::fopen(path.c_str(), "wb"))
                {
                    std::fwrite(rgba, 4, size_t(width) * size_t(height), f);
                    std::fclose(f);
                }
            }
        }

        int hidden()
        {
            // Movies are drawn natively from record 21 (scene_capture.cpp); a movie that sends no
            // frames leaves the native picture without new frames, and it hides after half a
            // second, as on a loading screen. CW_NATIVE_HIDE_MOVIES=1 shows the GS's movies.
            // A DLL without cwnative_overlay steps aside for the menus, drawn on the game window.
            static const bool hideMovies = std::getenv("CW_NATIVE_HIDE_MOVIES") != nullptr;
            const bool menus = overlayOpen() || ps2x::settingsMenuOpen();
            return (menus && !g_overlays.load()) || (hideMovies && moviePlaying()) ? 1 : 0;
        }

        void log(const char *line)
        {
            std::fprintf(stderr, "%s\n", line);
        }

        // Called once, on the game thread, when the first frame goes to the ring: by then the
        // window exists.
        void start()
        {
            void *window = GetWindowHandle();
            if (!window)
            {
                std::fprintf(stderr, "[native] no game window; the GS picture stays\n");
                return;
            }
            g_module = LoadLibraryA("cw-native.dll");
            if (!g_module)
            {
                std::fprintf(stderr, "[native] cw-native.dll not found (error %lu); the GS picture stays\n",
                             GetLastError());
                return;
            }
            const auto open = reinterpret_cast<OpenFn>(GetProcAddress(g_module, "cwnative_open"));
            g_close = reinterpret_cast<CloseFn>(GetProcAddress(g_module, "cwnative_close"));
            g_overlay = reinterpret_cast<OverlayFn>(GetProcAddress(g_module, "cwnative_overlay"));
            g_overlays.store(g_overlay != nullptr);
            static CwNativeConfig config{};
            config.size = sizeof config;
            config.parent = window;
            config.disc = g_disc.c_str();
            config.ring = g_ring.c_str();
            config.hidden = hidden;
            config.log = log;
            config.noGS = g_noGS ? 1 : 0;
            if (!open || !g_close || !open(&config))
            {
                std::fprintf(stderr, "[native] cw-native.dll did not start; the GS picture stays\n");
                g_close = nullptr;
                g_overlay = nullptr;
                g_overlays.store(false);
                return;
            }
            if (g_overlay)
                ps2x::setOverlaySink(overlaySink);
            std::fprintf(stderr, g_noGS ? "[native] started: the native renderer draws the game, the GS draws nothing\n"
                                        : "[native] started: the native renderer draws over the GS picture\n");
        }
    }

    bool installNativeRenderer(PS2Runtime &runtime, const std::string &disc, bool noGS)
    {
        g_disc = disc;
        g_noGS = noGS;
        g_ring = std::string(cw::ring::kDefaultName) + "-" + std::to_string(GetCurrentProcessId());
        if (!installSceneRing(runtime, g_ring))
            return false;
        setSceneFirstFrameHook(start);
        return true;
    }

    void closeNativeRenderer()
    {
        ps2x::setOverlaySink(nullptr);
        g_overlays.store(false);
        if (g_close)
            g_close();
        g_close = nullptr;
    }
}
