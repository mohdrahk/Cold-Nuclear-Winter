// settings.h test: parsing, every warning case, the round trip and the file functions.

#include "settings.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

    bool anyContains(const std::vector<std::string> &lines, const std::string &text)
    {
        for (const auto &line : lines)
            if (line.find(text) != std::string::npos)
                return true;
        return false;
    }
}

int main()
{
    { // defaults
        std::vector<std::string> w;
        const Settings s = parseSettings("", &w);
        CHECK(w.empty());
        CHECK(!s.skipIntros && s.pauseOnFocusLoss && s.checkForUpdates);
        CHECK(s.stickDeadzone == 0.15 && s.padDevice.empty() && s.masterVolume == 100);
    }
    { // everything set, with comments, blanks, spaces and CRLF
        std::vector<std::string> w;
        const Settings s = parseSettings(
            "# my settings\r\n"
            "\r\n"
            "[general]\r\n"
            "skip_intros = true   # no logos\r\n"
            "pause_on_focus_loss=false\r\n"
            "  check_for_updates   =   false\r\n"
            "[input]\r\n"
            "stick_deadzone = 0.25\r\n"
            "pad_device = \"Xbox # Pad\"\r\n"
            "[audio]\r\n"
            "master_volume = 40\r\n",
            &w);
        CHECK(w.empty());
        CHECK(s.skipIntros && !s.pauseOnFocusLoss && !s.checkForUpdates);
        CHECK(s.stickDeadzone == 0.25);
        CHECK(s.padDevice == "Xbox # Pad"); // a # inside a string is not a comment
        CHECK(s.masterVolume == 40);
    }
    { // a whole number is accepted for a float setting
        std::vector<std::string> w;
        CHECK(parseSettings("[input]\nstick_deadzone = 0\n", &w).stickDeadzone == 0.0);
        CHECK(w.empty());
    }
    { // warnings keep the default and name the line
        std::vector<std::string> w;
        const Settings s = parseSettings(
            "[general]\n"                 // 1
            "skip_intros = yes\n"         // 2: wrong type
            "nonsense = true\n"           // 3: unknown key
            "[video]\n"                   // 4: unknown section
            "width = 640\n"               // 5: inside the unknown section, one warning is enough
            "[audio]\n"                   // 6
            "master_volume = 101\n"       // 7: out of range
            "[input]\n"                   // 8
            "stick_deadzone = 0.95\n"     // 9: out of range
            "this is not toml\n"          // 10: bad line
            "pad_device = 3\n",           // 11: wrong type
            &w);
        CHECK(!s.skipIntros && s.masterVolume == 100 && s.stickDeadzone == 0.15 && s.padDevice.empty());
        CHECK(w.size() == 7);
        for (const char *line : {"line 2", "line 3", "line 4", "line 7", "line 9", "line 10", "line 11"})
            CHECK(anyContains(w, line));
        CHECK(!anyContains(w, "line 5"));
    }
    { // a key before any section is unknown
        std::vector<std::string> w;
        const Settings s = parseSettings("skip_intros = true\n", &w);
        CHECK(!s.skipIntros && w.size() == 1 && anyContains(w, "line 1"));
    }
    { // null warnings is allowed
        CHECK(parseSettings("junk\n").masterVolume == 100);
    }
    { // range limits themselves are valid
        std::vector<std::string> w;
        const Settings s = parseSettings("[audio]\nmaster_volume = 0\n[input]\nstick_deadzone = 0.9\n", &w);
        CHECK(w.empty() && s.masterVolume == 0 && s.stickDeadzone == 0.9);
    }
    { // round trip, including a string with quotes and a backslash
        Settings a;
        a.skipIntros = true;
        a.pauseOnFocusLoss = false;
        a.checkForUpdates = false;
        a.stickDeadzone = 0.3;
        a.padDevice = "Pad \"2\" C:\\x";
        a.masterVolume = 7;
        const std::string text = formatSettings(a);
        CHECK(text.find("[general]") != std::string::npos);
        CHECK(text.find("[input]") != std::string::npos);
        CHECK(text.find("[audio]") != std::string::npos);
        std::vector<std::string> w;
        const Settings b = parseSettings(text, &w);
        CHECK(w.empty());
        CHECK(b.skipIntros && !b.pauseOnFocusLoss && !b.checkForUpdates);
        CHECK(b.stickDeadzone == 0.3 && b.padDevice == a.padDevice && b.masterVolume == 7);
    }
    { // [display] aspect: 4:3 by default, 16:9 accepted, anything else warned about
        CHECK(parseSettings("").aspect == "4:3");
        std::vector<std::string> w;
        CHECK(parseSettings("[display]\naspect = \"16:9\"\n", &w).aspect == "16:9" && w.empty());
        const Settings bad = parseSettings("[display]\naspect = \"21:9\"\n", &w);
        CHECK(bad.aspect == "4:3" && w.size() == 1 && anyContains(w, "line 2"));
        Settings a;
        a.aspect = "16:9";
        w.clear();
        CHECK(parseSettings(formatSettings(a), &w).aspect == "16:9" && w.empty());
    }
    { // [display] renderer, pcsx2_api, pcsx2_scale (docs/PCSX2_GS.md)
        const Settings d = parseSettings("");
        CHECK(d.renderer == "parallel" && d.pcsx2Api == "dx11" && d.pcsx2Scale == 2);
        std::vector<std::string> w;
        const Settings p = parseSettings("[display]\nrenderer = \"pcsx2\"\npcsx2_api = \"vulkan\"\npcsx2_scale = 3\n", &w);
        CHECK(p.renderer == "pcsx2" && p.pcsx2Api == "vulkan" && p.pcsx2Scale == 3 && w.empty());
        const Settings bad = parseSettings("[display]\nrenderer = \"gl\"\npcsx2_scale = 9\n", &w);
        CHECK(bad.renderer == "parallel" && bad.pcsx2Scale == 2 && w.size() == 2);
        w.clear();
        const Settings back = parseSettings(formatSettings(p), &w);
        CHECK(back.renderer == "pcsx2" && back.pcsx2Api == "vulkan" && back.pcsx2Scale == 3 && w.empty());
    }
    { // [display] frame_rate (src/host/frame_rate.cpp): 60 or 30, default 60
        CHECK(parseSettings("").frameRate == 60);
        std::vector<std::string> w;
        const Settings p = parseSettings("[display]\nframe_rate = 30\n", &w);
        CHECK(p.frameRate == 30 && w.empty());
        const Settings bad = parseSettings("[display]\nframe_rate = 45\n", &w);
        CHECK(bad.frameRate == 60 && w.size() == 1);
        w.clear();
        CHECK(parseSettings(formatSettings(p), &w).frameRate == 30 && w.empty());
    }
    { // files
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "cw_test_settings";
        fs::remove_all(dir);
        fs::create_directories(dir);
        const std::string path = (dir / "coldwinter.toml").string();

        std::vector<std::string> w;
        CHECK(loadSettings(path, &w).masterVolume == 100);
        CHECK(w.empty()); // a missing file is normal on first start

        Settings a;
        a.masterVolume = 55;
        CHECK(saveSettings(path, a));
        CHECK(fs::exists(path));
        CHECK(!fs::exists(path + ".tmp"));
        CHECK(loadSettings(path, &w).masterVolume == 55);
        a.masterVolume = 56; // replacing an existing file works
        CHECK(saveSettings(path, a));
        CHECK(loadSettings(path, &w).masterVolume == 56);
        CHECK(w.empty());

        CHECK(!saveSettings((dir / "no_such_folder" / "x.toml").string(), a));
        fs::remove_all(dir);
    }

    if (g_failures)
    {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return EXIT_FAILURE;
    }
    std::puts("ok");
    return EXIT_SUCCESS;
}
