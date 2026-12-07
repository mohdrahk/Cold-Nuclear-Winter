// cwreplay inside the game (docs/NATIVE_PORT.md, R5): the viewer's main loop run on a render
// thread of cw-native.dll, drawing into a child window over the game's window. The DLL side
// (native_dll.cpp) owns the Win32 window; this side only sees the hooks below.

#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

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
        // Nothing is under the native picture (the game runs the null GS): keep showing the last
        // frame when no new ones come, rather than hiding after half a second.
        bool holdLastFrame = false;
        // The game window's overlays (the F1 menu, the F10 overlay, the FPS counter) as a picture
        // to draw over everything: hands over the newest (RGBA, top row first, colour
        // premultiplied by alpha; empty when there is none) and returns true when it changed
        // since the last call. Called once per loop on the render thread.
        bool (*overlay)(void *context, std::vector<uint8_t> &rgba, int *width, int *height) = nullptr;
    };
}

// The viewer's main: cwreplay.exe calls it with embed = nullptr, cw-native.dll with its window.
// Throws cw::replay::Failure on errors.
int cwreplayRun(int argc, char **argv, const cw::replay::Embed *embed);
