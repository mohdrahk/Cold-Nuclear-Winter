// pad_spec.h parsing test. Checks every item syntax and the bad-line error,
// with no runtime (pad_spec.h is pure).

#include "pad_spec.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace cw::host;

namespace
{
    int g_failures = 0;

#define CHECK(cond)                                                              \
    do                                                                           \
    {                                                                            \
        if (!(cond))                                                             \
        {                                                                        \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

    bool ok(const std::string &item, PadItem &out, std::string &error)
    {
        error.clear();
        return parsePadItem(item, out, error);
    }

    void checkButtonMask(const PadItem &item, uint16_t mask)
    {
        CHECK(item.mask == mask);
    }
}

int main()
{
    // Presses, as before: SECONDS:BUTTON[+BUTTON].
    {
        std::vector<PadItem> items;
        std::string error;
        CHECK(parsePadSpec("55:cross,70:start,80:cross+up", items, error));
        CHECK(items.size() == 3);
        CHECK(error.empty());
        if (items.size() == 3)
        {
            CHECK(items[0].kind == PadItemKind::Press && items[0].at == 55.0 && items[0].text == "cross");
            checkButtonMask(items[0], 0x0040);
            CHECK(items[1].kind == PadItemKind::Press && items[1].at == 70.0 && items[1].text == "start");
            checkButtonMask(items[1], 0x0800);
            CHECK(items[2].kind == PadItemKind::Press && items[2].at == 80.0 && items[2].text == "cross+up");
            checkButtonMask(items[2], 0x0040 | 0x1000);
        }
    }

    // Timed hold: SECONDS:BUTTON[+BUTTON]:hold=S.
    {
        PadItem item;
        std::string error;
        CHECK(ok("10:cross+square:hold=2.5", item, error));
        CHECK(item.kind == PadItemKind::Hold);
        CHECK(item.at == 10.0);
        CHECK(item.hasHold && item.hold == 2.5);
        CHECK(item.text == "cross+square:hold=2.5");
        checkButtonMask(item, 0x0040 | 0x0080);
    }

    // Stick, every axis and a hold.
    {
        PadItem item;
        std::string error;
        CHECK(ok("5:stick:lx=0:ly=255:rx=128:ry=64:hold=1.5", item, error));
        CHECK(item.kind == PadItemKind::Stick);
        CHECK(item.at == 5.0);
        CHECK(item.lx == 0 && item.ly == 255 && item.rx == 128 && item.ry == 64);
        CHECK(item.hasHold && item.hold == 1.5);
        CHECK(item.text == "stick:lx=0:ly=255:rx=128:ry=64:hold=1.5");
    }

    // Stick, partial axes and no hold (unset axes stay -1).
    {
        PadItem item;
        std::string error;
        CHECK(ok("5:stick:lx=128:ry=200", item, error));
        CHECK(item.kind == PadItemKind::Stick);
        CHECK(item.lx == 128 && item.ry == 200 && item.ly == -1 && item.rx == -1);
        CHECK(!item.hasHold);
    }

    // --pad-file: one item per line, '#' comments, blank lines ignored.
    {
        std::vector<PadItem> items;
        std::string error;
        const std::string text =
            "# a script\n"
            "\n"
            "5:cross\n"
            "10:cross+up:hold=2\n"
            "  12:stick:lx=128:ly=64  # walk\n"
            "\n"
            "20:start\n";
        CHECK(parsePadFile(text, items, error));
        CHECK(error.empty());
        CHECK(items.size() == 4);
        if (items.size() == 4)
        {
            CHECK(items[0].kind == PadItemKind::Press && items[0].at == 5.0);
            CHECK(items[1].kind == PadItemKind::Hold && items[1].at == 10.0 && items[1].hold == 2.0);
            CHECK(items[2].kind == PadItemKind::Stick && items[2].at == 12.0 && items[2].lx == 128 && items[2].ly == 64);
            CHECK(items[3].kind == PadItemKind::Press && items[3].at == 20.0);
        }
    }

    // A bad line reports its line number.
    {
        std::vector<PadItem> items;
        std::string error;
        const std::string text = "5:cross\nnonsense\n7:start\n";
        CHECK(!parsePadFile(text, items, error));
        CHECK(error.find("line 2") != std::string::npos);
        std::printf("  bad line error: %s\n", error.c_str());
    }

    // Individual bad items fail with a reason.
    {
        PadItem item;
        std::string error;
        CHECK(!ok("nonsense", item, error));
        CHECK(!ok("x:cross", item, error));              // bad seconds
        CHECK(!ok("5:nosuchbutton", item, error));       // unknown button
        CHECK(!ok("5:stick:lx=300", item, error));       // stick value out of range
        CHECK(!ok("5:stick:foo=1", item, error));        // unknown axis
        CHECK(!ok("5:stick:lx=1:lx=2", item, error));    // duplicate axis
        CHECK(!ok("5:stick", item, error));              // no axes
        CHECK(!ok("5:cross:hold", item, error));         // hold without =
        CHECK(!ok("5:cross:hold=zz", item, error));      // bad hold
        CHECK(!ok("5:cross:extra", item, error));        // trailing junk after buttons
        CHECK(!ok("5:", item, error));                   // empty buttons
    }

    std::printf(g_failures ? "test_pad_spec: %d failures\n" : "test_pad_spec: ok\n", g_failures);
    return g_failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
