// Cross or Start skips the Bink movie that is playing (owner request 2026-11-20). See
// movie_skip.cpp. Install after the pad script, so its presses are seen too.
#pragma once

class PS2Runtime;

namespace cw::host
{
    bool installMovieSkip(PS2Runtime &runtime);
    // True while a Bink movie plays (any thread): the native renderer hides so the GS shows it.
    bool moviePlaying();
}
