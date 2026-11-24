// Scripted pad input for unattended runs. See pad_script.cpp and pad_spec.h.
#pragma once

#include <string>

class PS2Runtime;

namespace cw::host
{
    // spec: "55:cross,70:start,80:cross+up": comma-separated items, each
    // SECONDS:BUTTON[+BUTTON] with optional :hold=S, or SECONDS:stick:...
    // (see pad_spec.h). False if the spec does not parse.
    bool installPadScript(PS2Runtime &runtime, const std::string &spec);

    // The same items, one per line, '#' comments and blank lines ignored.
    // False if the file cannot be read or a line does not parse.
    bool installPadScriptFile(PS2Runtime &runtime, const std::string &path);

    // --pad-clock frames: item times count presented game frames (30 a second), not wall
    // time, so a script presses on the same game frame on every run.
    void setPadClockFrames(PS2Runtime &runtime);
}
