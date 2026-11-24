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

#include <cstdint>
#include <cstdio>
#include <string>

extern "C" void *GetWindowHandle(void); // raylib: the game window's HWND

namespace ps2x
{
    bool settingsMenuOpen(); // runtime/settings_menu.h
}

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
        };
        using OpenFn = int (*)(const CwNativeConfig *);
        using CloseFn = void (*)(void);

        std::string g_disc;
        // The ring lives only between this process and its own cw-native.dll, so it is named per
        // process: a second instance creating the default name would reset this one's ring and
        // both would write into it (docs/HARNESS.md, "Several game instances at once").
        std::string g_ring;
        HMODULE g_module = nullptr;
        CloseFn g_close = nullptr;

        int hidden()
        {
            // Movies are GS pictures the native renderer does not draw (yet).
            return overlayOpen() || ps2x::settingsMenuOpen() || moviePlaying() ? 1 : 0;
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
            static CwNativeConfig config{};
            config.size = sizeof config;
            config.parent = window;
            config.disc = g_disc.c_str();
            config.ring = g_ring.c_str();
            config.hidden = hidden;
            config.log = log;
            if (!open || !g_close || !open(&config))
            {
                std::fprintf(stderr, "[native] cw-native.dll did not start; the GS picture stays\n");
                g_close = nullptr;
                return;
            }
            std::fprintf(stderr, "[native] started: the native renderer draws over the GS picture\n");
        }
    }

    bool installNativeRenderer(PS2Runtime &runtime, const std::string &disc)
    {
        g_disc = disc;
        g_ring = std::string(cw::ring::kDefaultName) + "-" + std::to_string(GetCurrentProcessId());
        if (!installSceneRing(runtime, g_ring))
            return false;
        setSceneFirstFrameHook(start);
        return true;
    }

    void closeNativeRenderer()
    {
        if (g_close)
            g_close();
        g_close = nullptr;
    }
}
