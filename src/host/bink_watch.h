// Bink re-entrant SIF send watcher. See bink_watch.cpp.
#pragma once

#include <cstdio>

class PS2Runtime;

namespace cw::host
{
    // Wraps isceSifSendCmd (0x00533040), the send path the Bink command
    // dispatcher takes when it is re-entered from inside its own command 6
    // handler, and logs the command packet it sends. Read-only: the hook
    // always runs the original function afterwards.
    void installBinkWatch(PS2Runtime &runtime);

    // The number of isceSifSendCmd calls seen so far, printed before the
    // process exits (std::_Exit skips static destructors and atexit handlers).
    void writeBinkWatchSummary(std::FILE *out);
}
