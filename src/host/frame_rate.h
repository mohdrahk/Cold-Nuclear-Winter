// The game's frame rate (frame_rate.cpp): `frame_rate = 60` halves each level's frame interval,
// and every 5 s of game time a line gives the frames, the ticks and the ticks per frame.
#pragma once

class PS2Runtime;

namespace cw::host
{
    // framesPerSecond: 60 or 30 (anything else is 60).
    void installFrameRate(PS2Runtime &runtime, int framesPerSecond);
    // Takes effect at the end of the next game frame; any thread.
    void setFrameRate(int framesPerSecond);
    // Game frames run so far (the Ticker's frame loop passes); any thread.
    unsigned long long gameFramesRun();
}
