// The first-start build's progress window, and the message boxes a player sees when the build or
// the disc check fails (docs/FIRST_START.md, "Progress window"). Windows draws a native window;
// elsewhere the builder's output stays on the console.

#pragma once

#include <filesystem>
#include <string>

namespace cw::host
{
    // How far a builder output line moves the bar: a stage the first-start script prints
    // ("[  21.3 s] recompiled: ...") or a compile step ("[compile] 120/352"). Returns the new
    // fraction in [0, 1] and the text to show, or a negative fraction for a line that is
    // neither. Pure, so it can be tested without a window.
    struct BuildProgress
    {
        double fraction = -1.0;
        std::string stage;
    };
    BuildProgress parseBuildLine(const std::string &line);

    // Runs the builder command line, shows its progress in a window, and copies every output
    // line to stderr and to log. Closing the window stops the build (the whole process tree).
    // Returns the builder's exit code, or -1 if it could not start or was cancelled.
    int runBuilderWithProgress(const std::string &commandLine, const std::filesystem::path &log);

    // A modal error box on Windows (the exe is often started by double-click, so the console
    // closes with it); the message also goes to stderr everywhere. CW_NO_DIALOGS=1 keeps it to
    // stderr, for automated runs.
    void showError(const std::string &title, const std::string &message);
}
