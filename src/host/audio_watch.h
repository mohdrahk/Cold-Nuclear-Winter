// RenderWare Audio stream watcher: --audio-watch. See audio_watch.cpp.
#pragma once

class PS2Runtime;

namespace cw::host
{
    // Wraps the EE functions that start a sound stream and logs what they get and return, to find
    // where spoken dialogue stops. Read-only: every hook always runs the original function.
    void installAudioWatch(PS2Runtime &runtime);
}
