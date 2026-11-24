// RenderWare Audio (RWA.IRX) stood in for on the host. See rwa.cpp.
#pragma once

class PS2Runtime;

namespace cw::host
{
    // The IOP module the stand-in replaces; the disc loader skips it.
    inline constexpr const char *kRwaModuleFile = "RWA.IRX";
    inline constexpr const char *kRwaModuleName = "renderware_audio_spu2";

    // standIn false runs the real RWA.IRX and only logs the traffic.
    void installRwa(PS2Runtime &runtime, bool standIn);
}
