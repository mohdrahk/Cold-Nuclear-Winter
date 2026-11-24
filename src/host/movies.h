// Bink movies skipped on the host. See movies.cpp.
#pragma once

#include <cstdint>
#include <string>

class PS2Runtime;

namespace cw::host
{
    // skip true makes every movie open fail, so the game goes on without it. With introsOnly
    // (skip_intros), that lasts only until the first story level opens (noteLevelOpen).
    void installMovies(bool skip, bool introsOnly = false);

    // True while Bink opens are being answered with no file.
    bool moviesSkipped();

    // True once the first story level has opened.
    bool storyStarted();

    // Called with every disc path the game opens.
    void noteLevelOpen(const std::string &ps2Path);

    // Called by the sceSifSendCmd wrapper (rwa.cpp) for each EE to IOP command
    // other than RWA's, with the packet's first 12 words. Returns true when the
    // command was answered here and must not go to the IOP.
    bool movieCommand(uint8_t *rdram, PS2Runtime *runtime, uint32_t commandId, const uint32_t (&words)[12]);
}
