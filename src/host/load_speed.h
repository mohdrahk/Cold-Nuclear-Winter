// Fast-forward while a level loads, so loads take as long as the PC needs (load_speed.cpp).
#pragma once

class PS2Runtime;

namespace cw::host
{
    // Before PS2Runtime::run(); after installFrameRate (it counts the game's frames).
    void installLoadSpeed(PS2Runtime &runtime);
}
