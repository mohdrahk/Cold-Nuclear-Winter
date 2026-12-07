// cw-native.dll: the native renderer inside the game's window (docs/NATIVE_PORT.md, R5).
//
// The game (coldwinter.exe, `[display] native = true`) creates the scene ring, loads this DLL and
// calls cwnative_open with its window. A render thread then makes a child window over the game
// window's client area, as cw-gs.dll does for PCSX2's GS, and runs cwreplay's live loop in it:
// the newest two game frames from the ring, interpolated. The child window hides itself when no
// native frame has come for half a second (movies, loading screens) and while the game's own
// menus are open, so the GS picture underneath shows.

#include "cwreplay/embed.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C"
{
    // Keep in step with src/host/native_renderer.cpp.
    struct CwNativeConfig
    {
        uint32_t size;          // sizeof(CwNativeConfig)
        void *parent;           // the game window (HWND)
        const char *disc;       // the disc image or folder the game runs from
        const char *ring;       // the scene ring's name
        int (*hidden)(void);    // non-zero while the game's own menus are open
        void (*log)(const char *line);
        // Non-zero when the GS draws nothing under the native picture (the runtime's null GS):
        // the picture then stays up with the last frame when no new ones come (loads), as the
        // PS2 keeps showing its frame buffer, instead of stepping aside for the GS's.
        int noGS;
    };

    __declspec(dllexport) int cwnative_open(const CwNativeConfig *config);
    __declspec(dllexport) void cwnative_close(void);
    // The game window's overlays as a picture of its client area (RGBA, top row first, colour
    // premultiplied by alpha), drawn over the native picture; nullptr when there are none. The
    // pixels are copied. Call on one thread, between cwnative_open and cwnative_close.
    __declspec(dllexport) void cwnative_overlay(const void *rgba, int width, int height);
}

namespace
{
    struct State
    {
        CwNativeConfig config{};
        std::string disc, ring;
        HWND parent = nullptr, child = nullptr;
        bool visible = false;
        int width = 0, height = 0;
        std::atomic<bool> stop{false};
        std::thread thread;
        std::mutex overlayMutex;
        std::vector<uint8_t> overlay;
        int overlayWidth = 0, overlayHeight = 0;
        uint64_t overlaySerial = 0, overlayTaken = 0;
    };
    State *g_state = nullptr;

    void say(const State &s, const std::string &line)
    {
        const std::string text = "[native] " + line;
        if (s.config.log)
            s.config.log(text.c_str());
        else
            std::fprintf(stderr, "%s\n", text.c_str());
    }

    LRESULT CALLBACK childProc(HWND hwnd, UINT message, WPARAM w, LPARAM l)
    {
        switch (message)
        {
        case WM_ERASEBKGND:
            return 1; // the swapchain covers it
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE; // the game window keeps focus and input
        default:
            return DefWindowProcW(hwnd, message, w, l);
        }
    }

    void place(void *context, bool visible, int *width, int *height)
    {
        auto &s = *static_cast<State *>(context);
        RECT r{};
        GetClientRect(s.parent, &r);
        const int w = std::max<int>(1, r.right - r.left), h = std::max<int>(1, r.bottom - r.top);
        if (w != s.width || h != s.height)
        {
            s.width = w;
            s.height = h;
            SetWindowPos(s.child, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (visible != s.visible)
        {
            s.visible = visible;
            // Above PCSX2's child window when shown; never activated.
            SetWindowPos(s.child, visible ? HWND_TOP : nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW | SWP_NOZORDER));
        }
        *width = w;
        *height = h;
    }

    bool hidden(void *context)
    {
        const auto &s = *static_cast<State *>(context);
        return s.config.hidden && s.config.hidden() != 0;
    }

    bool takeOverlay(void *context, std::vector<uint8_t> &rgba, int *width, int *height)
    {
        auto &s = *static_cast<State *>(context);
        std::lock_guard<std::mutex> lock(s.overlayMutex);
        if (s.overlaySerial == s.overlayTaken)
            return false;
        s.overlayTaken = s.overlaySerial;
        rgba.swap(s.overlay);
        *width = s.overlayWidth;
        *height = s.overlayHeight;
        return true;
    }

    void log(void *context, const char *line)
    {
        say(*static_cast<State *>(context), line);
    }

    void run(State &s)
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = childProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"ColdWinterNativeView";
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        RegisterClassW(&wc);
        RECT r{};
        GetClientRect(s.parent, &r);
        s.width = std::max<int>(1, r.right - r.left);
        s.height = std::max<int>(1, r.bottom - r.top);
        s.child = CreateWindowExW(WS_EX_NOPARENTNOTIFY, wc.lpszClassName, L"", WS_CHILD | WS_CLIPSIBLINGS | WS_DISABLED, 0, 0,
                                  s.width, s.height, s.parent, nullptr, wc.hInstance, nullptr);
        if (!s.child)
        {
            say(s, "can't make the child window");
            return;
        }
        // Render at about the window's height, in whole multiples of the PS2's 448 lines.
        const int scale = std::clamp((s.height + 224) / 448, 1, 4);
        const std::string scaleText = std::to_string(scale);
        std::vector<std::string> args = {"cw-native", "--disc", s.disc, "--live", s.ring, "--scale", scaleText};
        std::vector<char *> argv;
        for (auto &a : args)
            argv.push_back(a.data());
        cw::replay::Embed embed;
        embed.window = s.child;
        embed.stop = &s.stop;
        embed.context = &s;
        embed.place = place;
        embed.hidden = hidden;
        embed.log = log;
        embed.holdLastFrame = s.config.noGS != 0;
        embed.overlay = takeOverlay;
        say(s, "rendering at " + std::to_string(640 * scale) + "x" + std::to_string(448 * scale) + " into the game window");
        try
        {
            cwreplayRun(static_cast<int>(argv.size()), argv.data(), &embed);
        }
        catch (const std::exception &e)
        {
            say(s, std::string("stopped: ") + e.what());
        }
        DestroyWindow(s.child);
        s.child = nullptr;
    }
}

extern "C" int cwnative_open(const CwNativeConfig *config)
{
    if (g_state || !config || config->size < sizeof(CwNativeConfig) || !config->parent || !config->disc)
        return 0;
    g_state = new State;
    g_state->config = *config;
    g_state->disc = config->disc;
    g_state->ring = config->ring ? config->ring : "ColdWinterSceneRing";
    g_state->parent = static_cast<HWND>(config->parent);
    g_state->thread = std::thread([] { run(*g_state); });
    return 1;
}

extern "C" void cwnative_overlay(const void *rgba, int width, int height)
{
    if (!g_state)
        return;
    State &s = *g_state;
    std::lock_guard<std::mutex> lock(s.overlayMutex);
    if (rgba && width > 0 && height > 0)
    {
        const auto *p = static_cast<const uint8_t *>(rgba);
        s.overlay.assign(p, p + 4ull * width * height);
        s.overlayWidth = width;
        s.overlayHeight = height;
    }
    else
    {
        s.overlay.clear();
        s.overlayWidth = s.overlayHeight = 0;
    }
    ++s.overlaySerial;
}

extern "C" void cwnative_close(void)
{
    if (!g_state)
        return;
    g_state->stop = true;
    if (g_state->thread.joinable())
        g_state->thread.join();
    delete g_state;
    g_state = nullptr;
}
