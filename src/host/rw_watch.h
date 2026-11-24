// RenderWare world-plugin atomic-destructor watcher. See rw_watch.cpp.
#pragma once

#include <cstdio>

class PS2Runtime;

namespace cw::host
{
    // Wraps _rpWorldObjAtomicDestructor and logs its sector-tie list walk, so
    // the hang in task 008 can be read off the dump. Read-only: every hook
    // always runs the original function afterwards.
    void installRwWatch(PS2Runtime &runtime);

    // The call counts accumulated so far, printed before the process exits
    // (std::_Exit skips static destructors and atexit handlers).
    void writeRwWatchSummary(std::FILE *out);
}
