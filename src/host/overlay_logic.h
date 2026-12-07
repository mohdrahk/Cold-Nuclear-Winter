// The F10 overlay's key handling (overlay.cpp), with no raylib and no file writes, so the arrow
// keys can be tested (tests/test_overlay_logic.cpp).

#pragma once

#include "settings.h"

namespace cw::host
{
    inline constexpr int kOverlayRowCount = 8;
    // Row 6 switches the frame rate between 60 and 30 (Settings::frameRate).
    inline constexpr int kOverlayFrameRateRow = 6;
    // The last row is "Updates": Enter or Right on it asks for the install (installRequested).
    inline constexpr int kOverlayUpdateRow = 7;

    // The keys pressed this frame.
    struct OverlayKeys
    {
        bool f10 = false, escape = false, up = false, down = false, left = false, right = false, enter = false;
    };

    struct OverlayModel
    {
        Settings settings;
        bool open = false;
        int row = 0;
        bool installRequested = false; // set by Enter or Right on the Updates row; the caller clears it
    };

    // Applies one frame's keys. F10 toggles and Escape closes; the others act only while open:
    // Up and Down move the selection (wrapping), Left lowers and Right or Enter raises or toggles
    // the selected value. Returns true when a setting changed (the caller applies and saves it).
    bool applyOverlayKeys(OverlayModel &model, const OverlayKeys &keys);
}
