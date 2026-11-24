// SIF traffic log (RPC calls, RtFS and Bink commands). See sif_log.cpp.
#pragma once

class PS2Runtime;

namespace cw::host
{
    void installSifLog(PS2Runtime &runtime);
}
