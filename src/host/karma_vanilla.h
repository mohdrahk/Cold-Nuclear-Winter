// Runs MathEngine Karma's plain C solver functions in place of its PS2 (VU0 and scratchpad) ones.
// See karma_vanilla.cpp.
#pragma once

class PS2Runtime;

namespace cw::host
{
    bool installKarmaVanilla(PS2Runtime &runtime);
}
