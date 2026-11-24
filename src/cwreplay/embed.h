// cwreplay inside the game (docs/NATIVE_PORT.md, R5): the viewer's main loop run on a render
// thread of cw-native.dll, drawing into a child window over the game's window. The DLL side
// (native_dll.cpp) owns the Win32 window; this side only sees the hooks below.

#pragma once

#include <atomic>

namespace cw::replay
{
    struct Embed
    {
        void *window = nullptr;               // the child window (HWND) to draw into
        std::atomic<bool> *stop = nullptr;    // set by the game to end the loop
        void *context = nullptr;
        // Shows or hides the child window and fits it to the game window's client area; returns
        // the client size. Called once per loop on the render thread.
        void (*place)(void *context, bool visible, int *width, int *height) = nullptr;
        // True while the game shows something the native renderer does not draw over (the F1
        // settings menu, the F10 overlay).
        bool (*hidden)(void *context) = nullptr;
        void (*log)(void *context, const char *line) = nullptr;
    };
}

// The viewer's main: cwreplay.exe calls it with embed = nullptr, cw-native.dll with its window.
// Throws cw::replay::Failure on errors.
int cwreplayRun(int argc, char **argv, const cw::replay::Embed *embed);
