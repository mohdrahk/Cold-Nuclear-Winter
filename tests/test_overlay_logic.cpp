// The F10 overlay's arrow keys (overlay_logic.h), driven frame by frame with no window.

#include "overlay_logic.h"

#include <cmath>
#include <cstdio>

using namespace cw::host;

static int failures = 0;
#define CHECK(x)                                                                 \
    do                                                                           \
    {                                                                            \
        if (!(x))                                                                \
        {                                                                        \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #x); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

static OverlayKeys key(bool OverlayKeys::*which)
{
    OverlayKeys k;
    k.*which = true;
    return k;
}

int main()
{
    OverlayModel m;
    m.settings.masterVolume = 50;
    m.settings.stickDeadzone = 0.2;

    // Closed: arrows do nothing.
    CHECK(!applyOverlayKeys(m, key(&OverlayKeys::down)));
    CHECK(m.row == 0);
    CHECK(!applyOverlayKeys(m, key(&OverlayKeys::right)));
    CHECK(m.settings.skipIntros == Settings{}.skipIntros);

    // F10 opens; Down walks every row and wraps; Up wraps the other way.
    applyOverlayKeys(m, key(&OverlayKeys::f10));
    CHECK(m.open);
    for (int i = 1; i <= kOverlayRowCount; ++i)
    {
        applyOverlayKeys(m, key(&OverlayKeys::down));
        CHECK(m.row == i % kOverlayRowCount);
    }
    applyOverlayKeys(m, key(&OverlayKeys::up));
    CHECK(m.row == kOverlayRowCount - 1);
    applyOverlayKeys(m, key(&OverlayKeys::up));
    CHECK(m.row == kOverlayRowCount - 2);

    // Row 3, volume: Right +5, Left -5, clamped to 0..100.
    m.row = 3;
    CHECK(applyOverlayKeys(m, key(&OverlayKeys::right)));
    CHECK(m.settings.masterVolume == 55);
    CHECK(applyOverlayKeys(m, key(&OverlayKeys::left)));
    CHECK(m.settings.masterVolume == 50);
    for (int i = 0; i < 30; ++i)
        applyOverlayKeys(m, key(&OverlayKeys::right));
    CHECK(m.settings.masterVolume == 100);
    for (int i = 0; i < 30; ++i)
        applyOverlayKeys(m, key(&OverlayKeys::left));
    CHECK(m.settings.masterVolume == 0);

    // Row 4, deadzone: steps of 0.05, clamped to 0..0.9.
    applyOverlayKeys(m, key(&OverlayKeys::down));
    CHECK(m.row == 4);
    applyOverlayKeys(m, key(&OverlayKeys::right));
    CHECK(std::fabs(m.settings.stickDeadzone - 0.25) < 1e-9);
    for (int i = 0; i < 30; ++i)
        applyOverlayKeys(m, key(&OverlayKeys::right));
    CHECK(std::fabs(m.settings.stickDeadzone - 0.9) < 1e-9);

    // Rows 0..2 toggle with Left, Right and Enter alike.
    for (int row = 0; row < 3; ++row)
    {
        m.row = row;
        const Settings before = m.settings;
        CHECK(applyOverlayKeys(m, key(&OverlayKeys::left)));
        CHECK(applyOverlayKeys(m, key(&OverlayKeys::enter)));
        CHECK(applyOverlayKeys(m, key(&OverlayKeys::right)));
        const bool was = row == 0 ? before.skipIntros : row == 1 ? before.pauseOnFocusLoss : before.fastLoading;
        const bool now = row == 0 ? m.settings.skipIntros : row == 1 ? m.settings.pauseOnFocusLoss : m.settings.fastLoading;
        CHECK(now == !was);
    }

    // Row 5, pad device: no change reported.
    m.row = 5;
    CHECK(!applyOverlayKeys(m, key(&OverlayKeys::right)));

    // The frame rate row: any change switches between 60 and 30.
    m.row = kOverlayFrameRateRow;
    CHECK(m.settings.frameRate == 60);
    CHECK(applyOverlayKeys(m, key(&OverlayKeys::left)));
    CHECK(m.settings.frameRate == 30);
    CHECK(applyOverlayKeys(m, key(&OverlayKeys::enter)));
    CHECK(m.settings.frameRate == 60);

    // The Updates row: Left does nothing, Enter and Right ask for the install, no setting changes.
    m.row = kOverlayUpdateRow;
    CHECK(!applyOverlayKeys(m, key(&OverlayKeys::left)));
    CHECK(!m.installRequested);
    CHECK(!applyOverlayKeys(m, key(&OverlayKeys::enter)));
    CHECK(m.installRequested);
    m.installRequested = false;
    CHECK(!applyOverlayKeys(m, key(&OverlayKeys::right)));
    CHECK(m.installRequested);

    // Escape closes, F10 toggles closed too.
    applyOverlayKeys(m, key(&OverlayKeys::escape));
    CHECK(!m.open);
    applyOverlayKeys(m, key(&OverlayKeys::f10));
    applyOverlayKeys(m, key(&OverlayKeys::f10));
    CHECK(!m.open);

    if (failures == 0)
        std::printf("overlay_logic: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
