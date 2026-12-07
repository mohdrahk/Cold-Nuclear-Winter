// V0 of docs/NATIVE_PORT.md: a per-frame record of a run, for comparing two runs item by item
// (Burnout 3 Native's "golden recording", much reduced). Read-only: the hook calls the original.
//
// A game frame is one RwCameraShowRaster call (the game presents once per frame). Every frame
// counts; every `hashEvery` frames the log gets a 64-bit hash of the EE's 32 MB main RAM, and
// events (level opens) are logged with the frame they happened in.

#pragma once

#include <cstdint>
#include <string>

class PS2Runtime;

namespace cw::host
{
    // Counts game frames. Installed once by installRecorder or installFrameClock.
    void installFrameClock(PS2Runtime &runtime);
    // Game frames presented so far (0 before the first, or without a frame clock).
    uint64_t gameFrames();
    // Game time by the same clock, in seconds: two ticks of 1/60 s a frame at 30 fps (frames / 30)
    // and one at 60 (frame_rate = 60), so a script timed by it sees the same game time at both.
    double gameFrameSeconds();

    // --record PATH: the frame clock plus a text log at PATH.
    bool installRecorder(PS2Runtime &runtime, const std::string &path, unsigned hashEvery = 30);
    // Adds "e <frame> <text>" to the record, if one is open. Any thread.
    void recordEvent(const std::string &text);
    // Flushes and closes the record (also done at exit).
    void closeRecorder();
    // --frames N: the run stops after game frame N, so deterministic runs (V2) end on the same frame.
    void stopAfterFrames(PS2Runtime &runtime, uint64_t frames);
}
