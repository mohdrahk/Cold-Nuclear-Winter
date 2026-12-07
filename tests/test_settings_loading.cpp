// settings.h test for fast_loading (milestone M1): default, parse, warning and round trip.
// The rest of the settings surface is covered by test_settings.cpp, which stays untouched.

#include "settings.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace cw::host;

namespace
{
    int g_failures = 0;

#define CHECK(cond)                                                                      \
    do                                                                                   \
    {                                                                                    \
        if (!(cond))                                                                     \
        {                                                                                \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)
}

int main()
{
    { // on by default: the runtime's own default
        const Settings s = parseSettings("");
        CHECK(s.fastLoading);
    }
    { // parsed
        std::vector<std::string> w;
        const Settings s = parseSettings("[general]\nsettings_version = 3\nfast_loading = false\n", &w);
        CHECK(w.empty());
        CHECK(!s.fastLoading);
    }
    { // a file from 0.2 or older (no settings_version): its fast_loading = false was the old
      // default for another feature, so the new default applies; the rest is kept
        std::vector<std::string> w;
        const Settings s = parseSettings("[general]\nskip_intros = true\nfast_loading = false\n", &w);
        CHECK(w.empty());
        CHECK(s.fastLoading);
        CHECK(s.skipIntros);
    }
    { // a wrong value keeps the default and warns
        std::vector<std::string> w;
        const Settings s = parseSettings("[general]\nfast_loading = maybe\n", &w);
        CHECK(s.fastLoading);
        CHECK(w.size() == 1);
    }
    { // format then parse gives it back, with no warnings
        Settings a;
        a.fastLoading = false;
        std::vector<std::string> w;
        const Settings b = parseSettings(formatSettings(a), &w);
        CHECK(w.empty());
        CHECK(!b.fastLoading);
    }

    if (g_failures)
    {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return EXIT_FAILURE;
    }
    std::puts("ok");
    return EXIT_SUCCESS;
}
