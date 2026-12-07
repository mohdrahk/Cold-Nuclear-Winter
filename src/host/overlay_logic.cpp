#include "overlay_logic.h"

#include <algorithm>

namespace cw::host
{
    namespace
    {
        bool change(OverlayModel &m, int direction)
        {
            Settings &s = m.settings;
            switch (m.row)
            {
            case 0: s.skipIntros = !s.skipIntros; return true;
            case 1: s.pauseOnFocusLoss = !s.pauseOnFocusLoss; return true;
            case 2: s.fastLoading = !s.fastLoading; return true;
            case 3: s.masterVolume = std::clamp(s.masterVolume + 5 * direction, 0, 100); return true;
            case 4: s.stickDeadzone = std::clamp(s.stickDeadzone + 0.05 * direction, 0.0, 0.9); return true;
            case kOverlayFrameRateRow: s.frameRate = s.frameRate == 60 ? 30 : 60; return true;
            case kOverlayUpdateRow:
                if (direction > 0)
                    m.installRequested = true;
                return false; // not a setting
            default: return false; // pad_device: the first controller is the only choice for now
            }
        }
    }

    bool applyOverlayKeys(OverlayModel &m, const OverlayKeys &k)
    {
        if (k.f10)
            m.open = !m.open;
        if (k.escape)
            m.open = false;
        if (!m.open)
            return false;
        if (k.down)
            m.row = (m.row + 1) % kOverlayRowCount;
        if (k.up)
            m.row = (m.row + kOverlayRowCount - 1) % kOverlayRowCount;
        bool changed = false;
        if (k.left)
            changed |= change(m, -1);
        if (k.right || k.enter)
            changed |= change(m, 1);
        return changed;
    }
}
