// --start-level: a new game starts in another level, for tools/windows/record_levels.py. See start_level.cpp.
#pragma once

#include <string>

class PS2Runtime;

namespace cw::host
{
    // name is a level file name on the disc, such as BIO1. Returns false if it can't be installed.
    bool installStartLevel(PS2Runtime &runtime, const std::string &name);
}
