// Cold Winter runtime host.
//
// Mounts the disc (an ISO or a folder of extracted files), loads the game
// library that tools/recomp/build_game.py builds (libcoldwinter_game.so,
// later game.dll / game.so built on first start, see docs/LAUNCHER.md),
// points PS2Recomp's runtime at the disc and the user's data folder, and
// boots the ELF at _start.
//
//   coldwinter [--disc PATH] [--elf PATH] [--game PATH] [--data PATH]
//              [--trace] [--seconds N] [--stop-on-disc-miss] [--check] [--rwa-stand-in] [--no-movies]
//              [--rw-watch] [--bink-watch] [--pad SECONDS:BUTTON,...] [--pad-file PATH]
//
// --disc defaults to assets/ beside the executable or in a folder above it:
// the folder itself when it holds SYSTEM.CNF, else its first .iso by name.
// --elf defaults to the disc's BOOT2 executable, copied to the data folder.
// --check only loads the game library and checks its function table (what
// tools/recomp/link_check.sh did), without booting.
// --rwa-stand-in answers the game's audio commands on the host (rwa.cpp), silently,
// instead of running the real RWA.IRX on the IOP.
// --no-movies skips every Bink movie (movies.cpp); by default they play.
// --deterministic (or BDR_DETERMINISTIC=1) runs on emulated time: VBlanks, timers and the IOP
// step from the EE's cycles, not the wall clock, and pad scripts count game frames, so two runs
// with the same script take the same path (docs/NATIVE_PORT.md, V2). The game then runs as fast
// as the host allows and the sound plays at the wrong speed.
// --bink-watch logs the re-entrant isceSifSendCmd path the Bink reader takes
// for its third read, the one the IOP never answers (bink_watch.cpp).

#include "audio_watch.h"
#include "bink_watch.h"
#include "disc/disc.h"
#include "disc_io.h"
#include "first_start_ui.h"
#include "game_stamp.h"
#include "heap.h"
#if defined(CW_PROFILE)
#include "burnout_profile.h"
#endif
#include "movies.h"
#include "netgame_link.h"
#include "overlay.h"
#include "pad_script.h"
#include "rwa.h"
#include "rw_world.h"
#include "rw_watch.h"
#include "settings.h"
#include "widescreen.h"
#include "frame_rate.h"
#include "load_speed.h"
#include "recorder.h"
#include "movie_skip.h"
#include "game_clock.h"
#include "karma_vanilla.h"
#include "karma_watch.h"
#include "native_renderer.h"
#include "scene_capture.h"
#include "../cwasset/scene_ring.h"
#include "sif_log.h"
#include "start_level.h"
#include "trace.h"
#include "updater.h"
#include "update_prompt.h"

#include "ps2_runtime.h"
#include "runtime/ee_idle_loops.h"
#include "runtime/host_audio.h"
#include "runtime/host_settings.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

// ps2_vu1_program.cpp: replaces the runtime's compiled VU table with a game library's.
extern "C" void ps2x_set_vu_programs(const void *entries, unsigned count);

// The function table the runtime dispatches through. The game library
// defines the same symbols (register_functions.cpp) and fills its own copy
// at load; loadGameLibrary() copies it here. Base and slot count must cover
// the library's table, which loadGameLibrary() checks. The end covers the
// whole address space the map recompiles: the main ELF (up to 0x007fe1bc)
// and the linked netgame.rel module (code up to 0x008c5b50).
#if defined(CW_STATIC_GAME)
// tools/windows: the game is linked in, and register_functions.cpp defines the table.
extern const uint32_t g_ps2RecompiledFunctionTableBase;
extern const uint32_t g_ps2RecompiledFunctionTableEnd;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount;
extern PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[];
#else
extern const uint32_t g_ps2RecompiledFunctionTableBase = 0x0u;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = 0x00920000u;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = 0x00920000u / 4u;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[0x00920000u / 4u] = {};
#endif

namespace
{
    struct Options
    {
        fs::path disc, elf, game, data;
        fs::path repo; // for --trace: config/coldwinter.toml and the function map
        bool trace = false;
        bool stopOnDiscMiss = false;
        bool check = false;
        bool rwaIop = true;  // run the real RWA.IRX, not the host stand-in
        bool movies = true;  // false (--no-movies): skip Bink movies
        bool rwWatch = false; // log _rpWorldObjAtomicDestructor's tie list (task 008)
        bool rwWorld = false; // count the sky2 world pipeline (M6)
        bool binkWatch = false; // log the re-entrant isceSifSendCmd Bink reads (task 010)
        bool audioWatch = false; // log how the game starts sound streams (audio_watch.cpp)
        std::string playMovie;  // --play-movie PATH: play this .BIK with FFmpeg before the game
        std::string startLevel;  // a new game starts in this level (start_level.cpp)
        std::string pad;      // scripted presses, see pad_script.h
        std::string padFile;  // scripted presses from a file, one item per line
        bool padClockFrames = false; // --pad-clock frames: script times count game frames
        bool padClockWall = false;   // --pad-clock wall given
        bool deterministic = false;  // --deterministic: emulated time (V2)
        uint64_t frames = 0;         // --frames N: stop after game frame N
        std::string record;          // --record PATH: V0 per-frame record (recorder.h)
        unsigned recordEvery = 30;   // --record-every N: RAM hash every N frames
        std::string captureScene;    // --capture-scene PATH: R0 scene capture (scene_capture.h)
        unsigned captureEvery = 1;   // --capture-every N
        unsigned captureRun = 1;     // --capture-run N: also the N-1 frames before each Nth
        std::string sceneRing;       // --scene-ring [NAME]: R5 live link to cwreplay --live
        bool native = false;         // --native: the native renderer in the game window (native_renderer.h)
        std::string updateApi; // --update-check/--update-apply: release API base
        fs::path updateDir;    // --update-dir: install folder to replace (default: beside the exe)
        bool updateCheck = false;
        bool updateApply = false;
        bool updateAllowHttp = false;
        bool updateRestart = false;          // --update-restart: start the new exe once installed
        unsigned long updateFinishedPid = 0; // --update-finished PID: the updating process to wait for
        std::vector<std::string> args;       // the arguments as given, for a restart after a rollback
        double seconds = 0;
        unsigned logPerPoint = 8;
    };

    [[noreturn]] void usage(const char *message)
    {
        if (message)
            std::fprintf(stderr, "coldwinter: %s\n", message);
        std::fprintf(stderr,
                     "usage: coldwinter [--disc PATH] [--elf PATH] [--game PATH] [--data PATH]\n"
                     "                  [--trace] [--trace-calls N] [--repo PATH] [--seconds N]\n"
                     "                  [--stop-on-disc-miss] [--check] [--rwa-stand-in] [--no-movies] [--rw-watch] [--bink-watch] [--pad SPEC] [--pad-file PATH]\n"
                     "                  [--pad-clock frames|wall] [--deterministic] [--frames N] [--record PATH [--record-every N]] [--capture-scene PATH [--capture-every N [--capture-run N]]] [--scene-ring [NAME]] [--native]\n"
                     "                  [--play-movie PATH]  play a .BIK with FFmpeg before the game\n");
        std::exit(2);
    }

    fs::path executableDir(const char *argv0)
    {
#if defined(_WIN32)
        wchar_t buffer[MAX_PATH];
        const DWORD n = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
        if (n > 0 && n < MAX_PATH)
            return fs::path(buffer).parent_path();
#else
        std::error_code ec;
        const fs::path self = fs::read_symlink("/proc/self/exe", ec);
        if (!ec)
            return self.parent_path();
#endif
        return fs::absolute(argv0).parent_path();
    }

    // Saves and other per-user files live outside the install folder, so
    // updates and reinstalls never touch them (docs/LAUNCHER.md, "Saves").
    fs::path userDataDir()
    {
        if (const char *env = std::getenv("COLDWINTER_DATA_DIR"); env && *env)
            return env;
#if defined(_WIN32)
        if (const char *appdata = std::getenv("APPDATA"); appdata && *appdata)
            return fs::path(appdata) / "ColdWinter";
#else
        if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg)
            return fs::path(xdg) / "ColdWinter";
        if (const char *home = std::getenv("HOME"); home && *home)
            return fs::path(home) / ".local" / "share" / "ColdWinter";
#endif
        return fs::current_path() / "userdata";
    }

    fs::path findDisc(const fs::path &exeDir)
    {
        for (fs::path dir = exeDir;; dir = dir.parent_path())
        {
            const fs::path assets = dir / "assets";
            std::error_code ec;
            if (fs::is_directory(assets, ec))
            {
                if (fs::exists(assets / "SYSTEM.CNF", ec))
                    return assets;
                std::vector<fs::path> isos;
                for (const auto &e : fs::directory_iterator(assets, ec))
                {
                    std::string ext = e.path().extension().string();
                    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
                    if (ext == ".iso" && e.is_regular_file(ec))
                        isos.push_back(e.path());
                }
                std::sort(isos.begin(), isos.end());
                if (!isos.empty())
                    return isos.front();
            }
            if (dir == dir.parent_path())
                break;
        }
        return {};
    }

    fs::path findGameLibrary(const fs::path &exeDir)
    {
#if defined(_WIN32)
        const char *names[] = {"game.dll", "coldwinter_game.dll"};
#else
        const char *names[] = {"game.so", "libcoldwinter_game.so"};
#endif
        const fs::path dirs[] = {exeDir, exeDir / "game", exeDir.parent_path() / "game"};
        for (const fs::path &dir : dirs)
            for (const char *name : names)
                if (std::error_code ec; fs::exists(dir / name, ec))
                    return dir / name;
        return {};
    }

    bool loadGameLibrary(const fs::path &path)
    {
#if defined(_WIN32)
        HMODULE lib = LoadLibraryW(path.wstring().c_str());
        if (!lib)
        {
            std::fprintf(stderr, "coldwinter: cannot load %s (error %lu)\n", path.string().c_str(), GetLastError());
            return false;
        }
        auto symbol = [&](const char *name) { return reinterpret_cast<void *>(GetProcAddress(lib, name)); };
#else
        void *lib = dlopen(path.c_str(), RTLD_NOW | RTLD_GLOBAL);
        if (!lib)
        {
            std::fprintf(stderr, "coldwinter: cannot load %s: %s\n", path.c_str(), dlerror());
            return false;
        }
        auto symbol = [&](const char *name) { return dlsym(lib, name); };
#endif
        const auto *base = static_cast<const uint32_t *>(symbol("g_ps2RecompiledFunctionTableBase"));
        const auto *end = static_cast<const uint32_t *>(symbol("g_ps2RecompiledFunctionTableEnd"));
        if (!base || !end)
        {
            std::fprintf(stderr, "coldwinter: %s has no function table\n", path.string().c_str());
            return false;
        }
        if (*base != g_ps2RecompiledFunctionTableBase || *end > g_ps2RecompiledFunctionTableEnd)
        {
            std::fprintf(stderr, "coldwinter: game table 0x%08x..0x%08x does not fit the host's 0x%08x..0x%08x\n",
                         *base, *end, g_ps2RecompiledFunctionTableBase, g_ps2RecompiledFunctionTableEnd);
            return false;
        }
        // Clang binds the library's own references to its table locally, so
        // its start-up code fills the library's copy; copy that one over.
        // (A compiler that lets the executable's definition interpose has
        // filled the host's table already.)
        uint32_t used = 0;
        for (uint32_t i = 0; i < g_ps2RecompiledFunctionTableSlotCount; ++i)
            used += g_ps2RecompiledFunctionTable[i] != nullptr;
        const auto *table = static_cast<const PS2Runtime::RecompiledFunction *>(symbol("g_ps2RecompiledFunctionTable"));
        if (used == 0 && table && table != g_ps2RecompiledFunctionTable)
        {
            const uint32_t slots = (*end - *base) / 4u;
            for (uint32_t i = 0; i < slots; ++i)
                if ((g_ps2RecompiledFunctionTable[i] = table[i]) != nullptr)
                    ++used;
        }
        std::printf("game library: %s, table 0x%08x..0x%08x, %u entries\n", path.string().c_str(), *base, *end, used);
        // VU programs compiled at first start from the player's disc (tools/vu, docs/VU_MANIFEST.md).
        const void *vuEntries = symbol("cw_vu_entries");
        const auto *vuCount = static_cast<const uint32_t *>(symbol("cw_vu_entry_count"));
        if (vuEntries && vuCount && *vuCount)
        {
            ps2x_set_vu_programs(vuEntries, *vuCount);
            std::printf("game library: %u compiled VU program entries\n", *vuCount);
        }
        if (used == 0)
        {
            std::fprintf(stderr, "coldwinter: the game library did not fill the host's function table\n");
            return false;
        }
        return true;
    }

    std::string readTextFile(const fs::path &path)
    {
        std::ifstream file(path, std::ios::binary);
        std::ostringstream text;
        text << file.rdbuf();
        return text.str();
    }

    std::map<std::string, std::string> readKeyValues(const fs::path &path)
    {
        std::map<std::string, std::string> values;
        std::istringstream lines(readTextFile(path));
        std::string line;
        while (std::getline(lines, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const size_t eq = line.find('=');
            if (eq != std::string::npos)
                values[line.substr(0, eq)] = line.substr(eq + 1);
        }
        return values;
    }

    // What game.dll must have been built from: the player's ELF and the release's toolchain
    // and config versions (compiler/stamp.txt beside the exe).
    cw::host::GameStamp wantedStamp(const fs::path &exeDir, const fs::path &elf)
    {
        cw::host::GameStamp want;
        if (const auto hash = cw::host::sha256File(elf.string()))
            want.elfSha256 = *hash;
        const auto versions = readKeyValues(exeDir / "compiler" / "stamp.txt");
        const auto value = [&](const char *key)
        {
            const auto it = versions.find(key);
            return it == versions.end() ? std::string("dev") : it->second;
        };
        want.recompilerVersion = value("recompiler_version");
        want.configVersion = value("config_version");
        return want;
    }

    bool firstStartNeeded(const fs::path &exeDir, const fs::path &elf)
    {
        if (findGameLibrary(exeDir).empty())
            return true;
        // No stamp: a development build copied beside the exe. Load it rather than rebuilding.
        const fs::path stampPath = exeDir / "game.stamp";
        if (!fs::exists(stampPath))
            return false;
        const cw::host::GameStamp want = wantedStamp(exeDir, elf);
        if (want.elfSha256.empty())
            return true;
        const auto have = cw::host::parseStamp(readTextFile(stampPath));
        return cw::host::needsRebuild(have, want);
    }

    // Runs compiler/first_start.cmd (Windows) or compiler/first_start.sh (Linux) with the ELF, the
    // netgame input and the release folder, behind the progress window (first_start_ui.cpp). On
    // Windows the input is the ELF already linked with NETGAME.REL by the host (netgame_link.cpp);
    // the Linux script still links it itself from a folder holding MODULES/NETGAME.REL. The script
    // writes the game, then the host records the stamp it expects.
    bool runFirstStart(const fs::path &exeDir, const fs::path &elf, const fs::path &netgameInput, const fs::path &cache)
    {
#if defined(_WIN32)
        const fs::path builder = exeDir / "compiler" / "first_start.cmd";
#else
        const fs::path builder = exeDir / "compiler" / "first_start.sh";
#endif
        if (!fs::exists(builder))
        {
            std::fprintf(stderr, "[first-start] no builder at %s\n", builder.string().c_str());
            return false;
        }
#if defined(_WIN32)
        const std::string command = "cmd.exe /c \"\"" + builder.string() + "\" \"" + elf.string() + "\" \"" +
                                    netgameInput.string() + "\" \"" + exeDir.string() + "\"\"";
#else
        const std::string command = "bash \"" + builder.string() + "\" \"" + elf.string() + "\" \"" +
                                    netgameInput.string() + "\" \"" + exeDir.string() + "\"";
#endif
        std::fprintf(stderr, "[first-start] %s\n", command.c_str());
        std::fflush(stderr);
        const fs::path log = cache / "first_start.log";
        const int status = cw::host::runBuilderWithProgress(command, log);
        if (status != 0)
        {
            std::fprintf(stderr, "[first-start] the builder failed (status %d)\n", status);
            if (status != -1)
                cw::host::showError("Cold Winter",
                                    "Building the game code failed.\n\nThe builder's output is in\n" + log.string() +
                                        "\n\nPlease include that file when you report the problem.");
            return false;
        }
        std::ofstream stamp(exeDir / "game.stamp", std::ios::binary);
        stamp << cw::host::formatStamp(wantedStamp(exeDir, elf));
        return true;
    }

#if defined(_WIN32)
    // Links MODULES/NETGAME.REL from the disc into the player's ELF (netgame_link.cpp, the port of
    // tools/netgame/link_netgame.py), so first start needs no Python for it.
    fs::path linkNetgame(const fs::path &cache, const cw::disc::Disc &disc, const fs::path &elf)
    {
        const auto rel = cw::disc::readFile(disc, "\\MODULES\\NETGAME.REL");
        if (!rel)
        {
            std::fprintf(stderr, "[first-start] the disc has no MODULES\\NETGAME.REL\n");
            return {};
        }
        std::ifstream in(elf, std::ios::binary);
        const std::vector<uint8_t> elfBytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const cw::host::NetgameLinkResult linked = cw::host::linkNetgame(elfBytes, *rel);
        if (!linked.ok)
        {
            std::fprintf(stderr, "%s[first-start] netgame link failed: %s\n", linked.log.c_str(), linked.error.c_str());
            return {};
        }
        const fs::path out = cache / (elf.filename().string() + ".linked");
        std::ofstream file(out, std::ios::binary);
        file.write(reinterpret_cast<const char *>(linked.elf.data()), static_cast<std::streamsize>(linked.elf.size()));
        if (!file)
            return {};
        std::fprintf(stderr, "[first-start] netgame linked into %s (%zu bytes)\n", out.string().c_str(), linked.elf.size());
        return out;
    }
#else
    // The Linux netgame linker reads MODULES/NETGAME.REL from a folder, so an ISO is unpacked this
    // far even when the rest of the disc stays an image.
    fs::path netgameFolder(const fs::path &cache, const cw::disc::Disc &disc)
    {
        const auto data = cw::disc::readFile(disc, "\\MODULES\\NETGAME.REL");
        if (!data)
            return {};
        const fs::path folder = cache / "firststart_disc";
        std::error_code error;
        fs::create_directories(folder / "MODULES", error);
        std::ofstream file(folder / "MODULES" / "NETGAME.REL", std::ios::binary);
        file.write(reinterpret_cast<const char *>(data->data()), static_cast<std::streamsize>(data->size()));
        return folder;
    }
#endif

    // The release is built from the USA disc's executable alone (game_stamp.h). Names the region
    // from the boot file's prefix, so a player with another disc learns why it is refused.
    std::string discRefusal(const std::string &bootName, const std::string &sha256)
    {
        std::string upper = bootName;
        for (char &c : upper)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        const auto starts = [&](const char *prefix) { return upper.rfind(prefix, 0) == 0; };
        std::string release;
        if (starts("SLUS_208.45"))
            return "This disc's game executable (SLUS_208.45) is not the one the Cold Winter PC port is made "
                   "from. Its SHA-256 is\n" + sha256 + "\nand the USA retail disc's is\n" +
                   cw::host::kRetailElfSha256 +
                   "\n\nThe image may be a different revision, a modified copy or damaged. Please make a fresh "
                   "image of the USA disc and put it in assets/.";
        if (starts("SLES") || starts("SCES"))
            release = "a European (PAL) release";
        else if (starts("SLPM") || starts("SLPS") || starts("SCPS"))
            release = "a Japanese release";
        else if (starts("SLKA") || starts("SCKA"))
            release = "a Korean release";
        else if (starts("SLUS") || starts("SCUS"))
            release = "another North American game";
        else
            release = "not a disc the port knows";
        return "The disc in assets/ boots " + bootName + ", which is " + release +
               ".\n\nThe Cold Winter PC port only works with the USA release of Cold Winter (SLUS-20845). "
               "Please put an image of that disc in assets/ instead.";
    }

    // The entries a working game library must have (formerly link_check).
    int checkTable()
    {
        const struct
        {
            uint32_t address;
            const char *what;
        } probes[] = {
            {0x00100008u, "_start (ELF entry)"},
            {0x00000000u, "address 0: cw_null_call (netgame.rel imports)"},
            {0x003aec90u, "FUN_003aec90 (netgame.rel loader, recompiled)"},
            {0x003d42e0u, "cw_netgame_link (snDllLoaded)"},
            {0x003d4428u, "cw_netgame_unlink (snDllUnload)"},
            {0x00525c20u, "strcmp"},
            {0x00533aa0u, "sceSifCallRpc (bound to the runtime)"},
            {0x00534b98u, "sceOpen (bound to the runtime)"},
        };
        int missing = 0;
        for (const auto &p : probes)
        {
            const bool ok = g_ps2RecompiledFunctionTable[p.address >> 2] != nullptr;
            std::printf("  0x%08x %-48s %s\n", p.address, p.what, ok ? "ok" : "MISSING");
            missing += !ok;
        }
        return missing;
    }

    bool copyOut(const cw::disc::Disc &disc, const std::string &path, const fs::path &to)
    {
        const auto data = cw::disc::readFile(disc, path);
        if (!data)
            return false;
        std::error_code ec;
        fs::create_directories(to.parent_path(), ec);
        std::ofstream out(to, std::ios::binary);
        out.write(reinterpret_cast<const char *>(data->data()), static_cast<std::streamsize>(data->size()));
        return static_cast<bool>(out);
    }

    // --- Host-native streamed speech ---------------------------------------------
    // The game's speech stream opens in RWA but never reaches the SPU2 voice, so the
    // line is decoded here from PRBR_S.RWS and mixed over the SPU2 output. The line
    // name is the string at name-struct + 0x40, the same field the stream path uses.
    struct RwsSegment
    {
        std::string name;
        uint32_t offset = 0u;
        uint32_t size = 0u;
    };

    struct SpeechBank
    {
        std::vector<uint8_t> data;
        uint32_t dataStart = 0u;
        uint32_t sampleRate = 44094u;
        std::vector<RwsSegment> segments;
        std::string bankPath;

        static uint32_t le32(const uint8_t *p, size_t o)
        {
            uint32_t value = 0u;
            std::memcpy(&value, p + o, sizeof value);
            return value;
        }
        static uint32_t be32(const uint8_t *p, size_t o)
        {
            return (uint32_t(p[o]) << 24u) | (uint32_t(p[o + 1u]) << 16u) | (uint32_t(p[o + 2u]) << 8u) |
                   uint32_t(p[o + 3u]);
        }
        static size_t stringSize(const uint8_t *p, size_t o)
        {
            for (size_t i = 0u; i < 0x800u; ++i)
                if (p[o + i] == 0u)
                    return i + (0x10u - (i % 0x10u));
            return 0u;
        }
        static std::string stringAt(const uint8_t *p, size_t o)
        {
            std::string s;
            for (size_t i = 0u; i < 0x200u && p[o + i] != 0u; ++i)
                s.push_back(char(p[o + i]));
            return s;
        }

        bool load(const cw::disc::Disc &disc, const std::string &path)
        {
            auto bytes = cw::disc::readFile(disc, path);
            if (!bytes || bytes->size() < 0x100u)
                return false;
            data = std::move(*bytes);
            bankPath = path;
            segments.clear();
            const uint8_t *p = data.data();
            const size_t size = data.size();
            if (le32(p, 0u) != 0x0000080du || size_t(le32(p, 4u)) + 0x0cu != size)
                return false;
            if (le32(p, 0x0cu) != 0x0000080eu)
                return false;
            const uint32_t headerSize = le32(p, 0x10u);
            const size_t dataChunk = 0x18u + size_t(headerSize);
            if (dataChunk + 0x0cu > size || le32(p, dataChunk) != 0x0000080fu)
                return false;
            const size_t base = 0x18u;
            const bool bigEndian = le32(p, base) > headerSize;
            const auto rd = [&](size_t o) { return bigEndian ? be32(p, o) : le32(p, o); };
            const uint32_t totalSegments = rd(base + 0x20u);
            const uint32_t totalSubsongs = rd(base + 0x28u);
            if (totalSegments == 0u || totalSegments > 4096u || totalSubsongs == 0u)
                return false;
            size_t off = base + 0x50u;
            off += stringSize(p, off);
            std::vector<uint32_t> segOffset(totalSegments);
            for (uint32_t i = 0u; i < totalSegments; ++i)
            {
                segOffset[i] = rd(off + 0x20u * i + 0x1cu);
            }
            off += 0x20u * totalSegments;
            std::vector<uint32_t> usable(totalSegments);
            for (uint32_t i = 0u; i < totalSegments; ++i)
                usable[i] = rd(off + 4u * i);
            off += size_t(4u) * totalSegments * totalSubsongs;
            off += size_t(16u) * totalSegments;
            std::vector<std::string> segNames(totalSegments);
            for (uint32_t i = 0u; i < totalSegments; ++i)
            {
                segNames[i] = stringAt(p, off);
                off += stringSize(p, off);
            }
            uint32_t totalBlock = 0u, blockSize = 0u, streamOffset = 0u;
            for (uint32_t i = 0u; i < totalSubsongs; ++i)
            {
                totalBlock = rd(off + 0x10u + 0x28u * i);
                if (i == 0u)
                {
                    blockSize = rd(off + 0x20u + 0x28u * i);
                    streamOffset = rd(off + 0x24u + 0x28u * i);
                }
            }
            off += 0x28u * totalSubsongs;
            for (uint32_t i = 0u; i < totalSubsongs; ++i)
            {
                const uint32_t rate = rd(off);
                const uint32_t codec = be32(p, off + 0x1cu);
                if (i == 0u)
                {
                    sampleRate = rate != 0u ? rate : 44094u;
                    if (codec != 0x9897EAD9u)
                        return false;
                }
                off += 0x2cu;
                if (codec == 0xF86215B0u)
                    off += 0x60u;
                off += 4u;
            }
            if (totalBlock != blockSize || blockSize == 0u)
                return false;
            dataStart = uint32_t(dataChunk + 0x0cu + streamOffset);
            if (dataStart > size)
                return false;
            segments.clear();
            for (uint32_t i = 0u; i < totalSegments; ++i)
            {
                if (segNames[i].empty() || usable[i] == 0u)
                    continue;
                if (size_t(dataStart) + segOffset[i] + usable[i] > size)
                    continue;
                segments.push_back({segNames[i], segOffset[i], usable[i]});
            }
            return !segments.empty();
        }

        const RwsSegment *find(const std::string &name) const
        {
            for (const RwsSegment &s : segments)
                if (s.name == name)
                    return &s;
            for (const RwsSegment &s : segments)
                if (s.name.rfind(name + "-", 0u) == 0u)
                    return &s;
            for (const RwsSegment &s : segments)
                if (!s.name.empty() && s.name.find(name) != std::string::npos)
                    return &s;
            return nullptr;
        }

        bool decode(const RwsSegment &segment, std::vector<int16_t> &pcm) const
        {
            static const int coefficients[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
            const uint8_t *src = data.data() + dataStart + segment.offset;
            const size_t blocks = size_t(segment.size) / 16u;
            std::vector<int32_t> samples;
            samples.reserve(blocks * 28u);
            int32_t h1 = 0, h2 = 0;
            for (size_t b = 0u; b < blocks; ++b)
            {
                const uint8_t *block = src + b * 16u;
                int shift = block[0] & 0xFu;
                if (shift > 12)
                    shift = 9;
                const int predictor = std::min(int((block[0] >> 4u) & 0xFu), 4);
                const int c0 = coefficients[predictor][0], c1 = coefficients[predictor][1];
                for (int i = 0; i < 28; ++i)
                {
                    const uint8_t byte = block[2u + size_t(i) / 2u];
                    const int nibble = (i & 1) ? (byte >> 4u) & 0xFu : byte & 0xFu;
                    int32_t s = (nibble << 12);
                    if (s >= 0x8000)
                        s -= 0x10000;
                    s >>= shift;
                    s += (h1 * c0 + h2 * c1) >> 6u;
                    s = std::clamp<int32_t>(s, -32768, 32767);
                    samples.push_back(s);
                    h2 = h1;
                    h1 = s;
                }
            }
            if (samples.empty())
                return false;
            const size_t outFrames = size_t(double(samples.size()) * 48000.0 / double(sampleRate));
            pcm.resize(outFrames * 2u);
            const double step = double(sampleRate) / 48000.0;
            for (size_t i = 0u; i < outFrames; ++i)
            {
                const double position = double(i) * step;
                const size_t i0 = size_t(position);
                const size_t i1 = std::min(i0 + 1u, samples.size() - 1u);
                const double fraction = position - double(i0);
                const double value =
                    double(samples[i0]) * (1.0 - fraction) + double(samples[i1]) * fraction;
                const int16_t s = int16_t(std::clamp<double>(value, -32768.0, 32767.0));
                pcm[i * 2u] = s;
                pcm[i * 2u + 1u] = s;
            }
            return true;
        }
    };

    SpeechBank g_speechBank;
    std::string g_speechCurrent;
    uint32_t g_speechVoice = 0u;
    bool g_speechActive = false;
    double g_speechEnd = 0.0; // on gameClockSeconds(): deterministic runs end the line on the same frame

    // The lip animation waits on the voice state, which RWA leaves at 2 because the
    // stream never plays. While the host clip runs, present the voice as playing (6)
    // to the game's stream poll; the poll reads it immediately after this write.
    void forceSpeechState(uint8_t *rdram)
    {
        if (!g_speechActive || g_speechVoice == 0u)
            return;
        if (cw::host::gameClockSeconds() >= g_speechEnd)
        {
            g_speechActive = false;
            return;
        }
        uint8_t *p = getMemPtr(rdram, g_speechVoice + 0xf40u);
        if (!p)
            return;
        const uint32_t playing = 6u;
        std::memcpy(p, &playing, sizeof playing);
        std::memcpy(p + 8u, &playing, sizeof playing);
    }

    bool isSpeechName(const std::string &name)
    {
        if (name.empty())
            return false;
        // The level banks mix ambient loops and music with the speech. The ambient names
        // carry Area/area/Courtyard/Ambient, the music carries Music; everything else the
        // game opens through the stream API is a spoken line.
        if (name.find("Area") != std::string::npos || name.find("area") != std::string::npos ||
            name.find("Courtyard") != std::string::npos || name.find("Music") != std::string::npos ||
            name.find("Ambient") != std::string::npos)
            return false;
        return true;
    }

    std::string guestString(uint8_t *rdram, uint32_t address)
    {
        std::string s;
        for (uint32_t i = 0u; i < 200u; ++i)
        {
            const uint8_t *p = getConstMemPtr(rdram, address + i);
            if (!p || *p == 0u)
                break;
            s.push_back(char(*p));
        }
        return s;
    }

    uint32_t guestWord(uint8_t *rdram, uint32_t address)
    {
        uint32_t value = 0u;
        if (const uint8_t *p = getConstMemPtr(rdram, address))
            std::memcpy(&value, p, sizeof value);
        return value;
    }

    std::string streamNameAt(uint8_t *rdram, uint32_t params)
    {
        return guestString(rdram, guestWord(rdram, params) + 0x40u);
    }

    void startSpeechLine(const std::string &name, uint32_t voice)
    {
        if (name == g_speechCurrent)
            return;
        const RwsSegment *segment = g_speechBank.find(name);
        if (!segment)
        {
            std::fprintf(stderr, "[speech] no RWS segment for '%s'\n", name.c_str());
            return;
        }
        std::vector<int16_t> pcm;
        if (!g_speechBank.decode(*segment, pcm) || pcm.empty())
            return;
        ps2x::pushSpeech(pcm.data(), pcm.size() / 2u, 70);
        g_speechCurrent = name;
        g_speechVoice = voice;
        g_speechActive = true;
        g_speechEnd = cw::host::gameClockSeconds() + double(pcm.size() / 2u) / 48000.0;
        std::fprintf(stderr, "[speech] '%s' -> '%s', %zu frames\n", name.c_str(), segment->name.c_str(),
                     pcm.size() / 2u);
    }

    PS2Runtime::RecompiledFunction g_buildPathOriginal = nullptr;
    PS2Runtime::RecompiledFunction g_requestOriginal = nullptr;

    const cw::disc::Disc *g_speechDisc = nullptr;

    void loadSpeechBank(const std::string &path)
    {
        if (!g_speechDisc || path.empty() || path == g_speechBank.bankPath)
            return;
        if (path.find(".RWS") == std::string::npos && path.find(".rws") == std::string::npos)
            return; // the path field is not filled in yet on some streams
        if (!g_speechBank.load(*g_speechDisc, path))
        {
            std::fprintf(stderr, "[speech] bank '%s' not loaded\n", path.c_str());
            return;
        }
        ps2x::stopSpeech();
        g_speechCurrent.clear();
        g_speechActive = false;
        std::fprintf(stderr, "[speech] %zu segments from '%s'\n", g_speechBank.segments.size(), path.c_str());
    }

    void speechBuildHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t stream = getRegU32(ctx, 4);
        loadSpeechBank(guestString(rdram, stream + 0x19u));
        const std::string name = streamNameAt(rdram, getRegU32(ctx, 5));
        if (isSpeechName(name))
            startSpeechLine(name, guestWord(rdram, stream + 4u));
        if (g_buildPathOriginal)
            g_buildPathOriginal(rdram, ctx, runtime);
    }

    void speechRequestHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t stream = getRegU32(ctx, 4);
        const uint32_t stop = getRegU32(ctx, 5);
        if (stop == 0u)
        {
            loadSpeechBank(guestString(rdram, stream + 0x19u));
            const std::string name = streamNameAt(rdram, getRegU32(ctx, 6));
            if (isSpeechName(name))
                startSpeechLine(name, guestWord(rdram, stream + 4u));
        }
        // A stop here is the stream's chunk refill, not the end of the line; the host
        // clip runs to its segment end so the line is not restarted every few seconds.
        if (g_requestOriginal)
            g_requestOriginal(rdram, ctx, runtime);
    }

    PS2Runtime::RecompiledFunction g_pollOriginal = nullptr;

    void speechPollHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        forceSpeechState(rdram);
        if (g_pollOriginal)
            g_pollOriginal(rdram, ctx, runtime);
    }

    void installSpeech(PS2Runtime &runtime, const cw::disc::Disc &disc)
    {
        // CW_NO_HOST_SPEECH=1 leaves the speech to RWA.IRX and the SPU2. Since runtime patch
        // 0049 RWA plays a line cleanly, but its tick stops at a later voice start
        // (docs/AUDIO.md, "RWA's tick stops"), so the host player stays the default.
        if (std::getenv("CW_NO_HOST_SPEECH") != nullptr)
        {
            std::fprintf(stderr, "[speech] host player off (CW_NO_HOST_SPEECH)\n");
            return;
        }
        g_speechDisc = &disc;
        g_buildPathOriginal = runtime.lookupFunction(0x0039b818u);
        g_requestOriginal = runtime.lookupFunction(0x0039b960u);
        g_pollOriginal = runtime.lookupFunction(0x0039b9e8u);
        if (g_buildPathOriginal)
            runtime.replaceFunction(0x0039b818u, speechBuildHook);
        if (g_requestOriginal)
            runtime.replaceFunction(0x0039b960u, speechRequestHook);
        if (g_pollOriginal)
            runtime.replaceFunction(0x0039b9e8u, speechPollHook);
        std::fprintf(stderr, "[speech] host player ready; banks load from each stream path\n");
    }
}

int main(int argc, char **argv)
{
    Options o;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto value = [&]() -> const char *
        {
            if (i + 1 >= argc)
                usage(("missing value for " + a).c_str());
            return argv[++i];
        };
        if (a == "--disc")
            o.disc = value();
        else if (a == "--elf")
            o.elf = value();
        else if (a == "--game")
            o.game = value();
        else if (a == "--data")
            o.data = value();
        else if (a == "--repo")
            o.repo = value();
        else if (a == "--trace")
            o.trace = true;
        else if (a == "--trace-calls")
            o.logPerPoint = static_cast<unsigned>(std::atoi(value()));
        else if (a == "--seconds")
            o.seconds = std::atof(value());
        else if (a == "--stop-on-disc-miss")
            o.stopOnDiscMiss = true;
        else if (a == "--check")
            o.check = true;
        else if (a == "--rwa-stand-in")
            o.rwaIop = false;
        else if (a == "--no-movies")
            o.movies = false;
        else if (a == "--play-movie")
            o.playMovie = value();
        else if (a == "--rw-watch")
            o.rwWatch = true;
        else if (a == "--rw-world")
            o.rwWorld = true;
        else if (a == "--bink-watch")
            o.binkWatch = true;
        else if (a == "--audio-watch")
            o.audioWatch = true;
        else if (a == "--start-level")
            o.startLevel = value();
        else if (a == "--update-check")
            o.updateCheck = true;
        else if (a == "--update-apply")
            o.updateApply = true;
        else if (a == "--update-api")
            o.updateApi = value();
        else if (a == "--update-dir")
            o.updateDir = value();
        else if (a == "--update-allow-http")
            o.updateAllowHttp = true;
        else if (a == "--update-restart")
            o.updateRestart = true;
        else if (a == "--update-finished")
            o.updateFinishedPid = std::strtoul(value(), nullptr, 10);
        else if (a == "--pad")
            o.pad = value();
        else if (a == "--pad-file")
            o.padFile = value();
        else if (a == "--pad-clock")
        {
            const std::string clock = value();
            if (clock != "frames" && clock != "wall")
                usage("--pad-clock: frames or wall");
            o.padClockFrames = clock == "frames";
            o.padClockWall = clock == "wall";
        }
        else if (a == "--deterministic")
            o.deterministic = true;
        else if (a == "--frames")
            o.frames = std::strtoull(value(), nullptr, 10);
        else if (a == "--record")
            o.record = value();
        else if (a == "--record-every")
            o.recordEvery = static_cast<unsigned>(std::atoi(value()));
        else if (a == "--capture-scene")
            o.captureScene = value();
        else if (a == "--capture-every")
            o.captureEvery = static_cast<unsigned>(std::atoi(value()));
        else if (a == "--capture-run")
            o.captureRun = static_cast<unsigned>(std::atoi(value()));
        else if (a == "--native")
            o.native = true;
        else if (a == "--scene-ring")
            o.sceneRing = (i + 1 < argc && argv[i + 1][0] != '-') ? argv[++i] : cw::ring::kDefaultName;
        else if (a == "--version")
        {
            std::printf("Cold Winter PC port %s\n", cw::host::kVersion);
            return 0;
        }
        else if (a == "--help" || a == "-h")
            usage(nullptr);
        else
            usage(("unknown option " + a).c_str());
    }
    // Before anything reads it: the runtime and the IOP read BDR_DETERMINISTIC once.
    if (o.deterministic)
    {
#ifdef _WIN32
        _putenv_s("BDR_DETERMINISTIC", "1");
#else
        setenv("BDR_DETERMINISTIC", "1", 1);
#endif
    }
    if (ps2x::deterministicTiming())
    {
        if (o.padClockWall)
            usage("--pad-clock wall: a deterministic run counts game frames");
        o.padClockFrames = true;
        std::fprintf(stderr, "[deterministic] emulated time: VBlanks, timers and the IOP follow the EE's cycles\n");
    }

    const fs::path exeDir = executableDir(argv[0]);
    // The 0.1.x updater renamed the running exe to <name>.old; it is free now.
    {
        std::error_code oldError;
        const fs::path self = fs::path(argv[0]).filename();
        if (!self.empty())
            fs::remove(exeDir / (self.string() + ".old"), oldError);
    }
    // Finish or roll back an update (updater.h). After a rollback that restored the old exe over
    // this one, the old one is started with the same arguments and this process ends.
    for (int i = 1; i < argc; ++i)
    {
        if (std::string(argv[i]) == "--update-finished")
            ++i;
        else
            o.args.push_back(argv[i]);
    }
    if (cw::host::updateHousekeeping(exeDir, o.updateFinishedPid, o.args))
        return 0;

    // coldwinter.toml beside the executable (docs/LAUNCHER.md, step 4). A missing file is
    // written with the defaults on first start. The runtime reads these three through
    // ps2x::hostSettings(); the rest are handled by the host below.
    const fs::path settingsPath = exeDir / "coldwinter.toml";
    std::vector<std::string> settingsWarnings;
    cw::host::Settings settings = cw::host::loadSettings(settingsPath.string(), &settingsWarnings);
    if (!fs::exists(settingsPath))
    {
        if (cw::host::saveSettings(settingsPath.string(), settings))
            std::printf("[settings] wrote defaults to %s\n", settingsPath.string().c_str());
        else
            std::fprintf(stderr, "[settings] cannot write %s; using defaults\n", settingsPath.string().c_str());
    }
    for (const std::string &warning : settingsWarnings)
        std::fprintf(stderr, "[settings] %s: %s\n", settingsPath.string().c_str(), warning.c_str());
    ps2x::hostSettings().volume = settings.masterVolume;
    ps2x::hostSettings().stickDeadzone = static_cast<float>(settings.stickDeadzone);
    ps2x::hostSettings().fastLoading = settings.fastLoading;
    ps2x::hostSettings().padDevice = settings.padDevice;
    ps2x::hostSettings().aspect = settings.aspect;
    ps2x::hostSettings().renderer = settings.renderer;
    // With the native renderer the GS draws nothing (docs/NATIVE_PORT.md, R7): the runtime's null
    // GS follows the GIF stream only for what the game reads back. CW_NATIVE_GS=1 keeps the GS
    // renderer drawing under the native picture (to compare, or to see loads and boot).
    if ((o.native || settings.native) && !std::getenv("CW_NATIVE_GS"))
    {
        if (fs::exists(exeDir / "cw-native.dll"))
            ps2x::hostSettings().renderer = "none";
        else
            std::fprintf(stderr, "[native] no cw-native.dll beside the game; the GS draws the game\n");
    }
    ps2x::hostSettings().pcsx2Api = settings.pcsx2Api;
    ps2x::hostSettings().pcsx2Scale = settings.pcsx2Scale;
    std::printf("[settings] %s: skip_intros=%d pause_on_focus_loss=%d volume=%d stick_deadzone=%.2f "
                "fast_loading=%d pad_device=%s frame_rate=%d\n",
                settingsPath.string().c_str(), settings.skipIntros ? 1 : 0, settings.pauseOnFocusLoss ? 1 : 0,
                settings.masterVolume, settings.stickDeadzone, settings.fastLoading ? 1 : 0,
                settings.padDevice.empty() ? "(first)" : settings.padDevice.c_str(), settings.frameRate);
    if (!settings.padDevice.empty())
        std::fprintf(stderr, "[settings] pad_device=\"%s\": only that controller is opened\n",
                     settings.padDevice.c_str());

    // The updater: check the release API, then optionally install. The API base defaults to the
    // public builds repository (updater.h, kDefaultUpdateApi).
    if (o.updateCheck || o.updateApply)
    {
        cw::host::UpdateCommand command;
        command.api = o.updateApi.empty() ? cw::host::kDefaultUpdateApi : o.updateApi;
        command.dir = o.updateDir;
        command.check = o.updateCheck;
        command.apply = o.updateApply;
        command.allowHttp = o.updateAllowHttp;
        command.restart = o.updateRestart;
        return cw::host::runUpdateCommand(command, exeDir);
    }

#if !defined(CW_STATIC_GAME)
    if (o.check)
    {
        if (o.game.empty())
            o.game = findGameLibrary(exeDir);
        if (o.game.empty())
            usage("no game library found; run the game once to build it");
        if (!loadGameLibrary(o.game))
            return 1;
        return checkTable() == 0 ? 0 : 1;
    }
#endif

    if (o.data.empty())
        o.data = userDataDir();
    if (o.disc.empty())
        o.disc = findDisc(exeDir);
    if (o.disc.empty())
        usage("no disc: put the ISO or the extracted disc in assets/, or pass --disc");
    std::string error;
    const auto disc = cw::disc::mount(o.disc, &error);
    if (!disc)
    {
        std::fprintf(stderr, "coldwinter: %s\n", error.c_str());
        return 1;
    }
    std::printf("disc: %s %s, %u sectors\n", disc->kind(), disc->source().string().c_str(), disc->sectorCount());

    std::error_code ec;
    const fs::path cache = o.data / "cache";
    fs::create_directories(cache, ec);
    const bool explicitElf = !o.elf.empty();
    if (o.elf.empty())
    {
        const std::string boot = cw::disc::bootPath(*disc);
        const auto parts = cw::disc::splitPath(boot);
        if (parts.empty())
        {
            cw::host::showError("Cold Winter", "The disc in assets/ (" + disc->source().string() +
                                                   ") has no SYSTEM.CNF naming a boot file, so it is not a "
                                                   "PlayStation 2 game disc. The port needs the USA disc of "
                                                   "Cold Winter (SLUS-20845).");
            return 1;
        }
        o.elf = cache / parts.back();
        if (!copyOut(*disc, boot, o.elf))
        {
            std::fprintf(stderr, "coldwinter: cannot read %s from the disc\n", boot.c_str());
            return 1;
        }
        // Only the USA executable is supported: the recompiler config, the function map and the
        // netgame link are all pinned to it. CW_ALLOW_UNKNOWN_DISC=1 skips the check for
        // development.
        const char *allowUnknown = std::getenv("CW_ALLOW_UNKNOWN_DISC");
        const auto hash = cw::host::sha256File(o.elf.string());
        if (!(allowUnknown && *allowUnknown == '1') && (!hash || !cw::host::isKnownRetailElf(*hash)))
        {
            cw::host::showError("Cold Winter: unsupported disc",
                                discRefusal(parts.back(), hash ? *hash : std::string("(unreadable)")));
            return 1;
        }
        std::printf("disc check: %s is the USA retail executable\n", parts.back().c_str());
    }

#if !defined(CW_STATIC_GAME)
    // The game library is built from the player's own ELF on first start, and rebuilt when the
    // ELF or the release's compiler/config changes (game.stamp).
    if (o.game.empty())
        o.game = findGameLibrary(exeDir);
    // A kit built before game.elf existed has a game library but no linked image; build again
    // so the runtime gets one. Development runs have no compiler folder and keep their own ELF.
#if defined(_WIN32)
    const fs::path builder = exeDir / "compiler" / "first_start.cmd";
#else
    const fs::path builder = exeDir / "compiler" / "first_start.sh";
#endif
    const bool missingLinked = !explicitElf && fs::exists(builder) && !fs::exists(exeDir / "game.elf");
    if (firstStartNeeded(exeDir, o.elf) || missingLinked)
    {
        std::fprintf(stderr, "[first-start] building the game library from %s\n", o.elf.string().c_str());
#if defined(_WIN32)
        const fs::path netgameInput = linkNetgame(cache, *disc, o.elf);
#else
        const fs::path netgameInput = netgameFolder(cache, *disc);
#endif
        if (netgameInput.empty() || !runFirstStart(exeDir, o.elf, netgameInput, cache))
            usage("the game library is missing and could not be built; see compiler/first_start.cmd");
        o.game = findGameLibrary(exeDir);
    }
    if (o.game.empty())
        usage("no game library found after the first-start build");
    // The first-start builder links MODULES/NETGAME.REL into the player's ELF and writes the
    // combined image beside the game library. The runtime must load that image, not the retail
    // ELF: the recompiled netgame code and its data live at and above 0x800000, and without
    // them the module's constructors walk an unloaded table and jump into the heap.
    if (!explicitElf && fs::exists(exeDir / "game.elf"))
        o.elf = exeDir / "game.elf";
    if (!loadGameLibrary(o.game))
        return 1;
#endif

    PS2Runtime runtime;
    // F10 settings overlay, drawn by the runtime's debug UI hook inside its frame loop.
    cw::host::installOverlay(runtime, settingsPath, settings);
    // The update check at launch (check_for_updates, on by default), on its own thread; the
    // overlay's Updates row shows the answer and installs on Enter (update_prompt.h).
    if (settings.checkForUpdates)
        cw::host::startUpdateCheck(o.updateApi.empty() ? cw::host::kDefaultUpdateApi : o.updateApi,
                                   o.updateAllowHttp, exeDir);
    // VU1 with VIF1 and the GIF, and GS submission, on their own threads, as Burnout
    // Dominator Reversed's port runs them. CW_GS_THREAD=0 keeps them on the game thread.
    const char *gsThread = std::getenv("CW_GS_THREAD");
    runtime.setGsThread(!gsThread || *gsThread != '0');
    if (!runtime.initialize("Cold Winter"))
        return 1;
    cw::host::installHeapLayout(runtime);
    if (!runtime.loadELF(fs::absolute(o.elf).string()))
        return 1;

    // loadELF points every device at the ELF's folder; point them at the
    // disc and the user's data folder instead. A folder disc is also the
    // runtime's cdRoot (the IOP side reads it directly); an ISO is its
    // cdImage, for sector reads, with an empty cdRoot.
    PS2Runtime::IoPaths paths = PS2Runtime::getIoPaths();
    paths.hostRoot = o.data / "host0";
    paths.mcRoot = o.data / "memcard" / "mc0";
    if (std::strcmp(disc->kind(), "folder") == 0)
    {
        paths.cdRoot = disc->source();
        paths.cdImage.clear();
    }
    else
    {
        paths.cdRoot = cache / "empty_cdroot";
        paths.cdImage = disc->source();
    }
    for (const fs::path &dir : {paths.hostRoot, paths.mcRoot, paths.cdRoot})
        fs::create_directories(dir, ec);
    PS2Runtime::setIoPaths(paths);
    std::printf("data: %s (memory card %s)\n", o.data.string().c_str(), paths.mcRoot.string().c_str());

    cw::host::installDiscIo(runtime, *disc, {o.stopOnDiscMiss, !o.rwaIop});
    cw::host::installRwa(runtime, !o.rwaIop);
    // --no-movies and skip_intros skip the boot movies only: a story level's cutscenes wait on
    // their Bink movie, so refusing those freezes the game (the PRBR cell opening).
    cw::host::installMovies(!o.movies || settings.skipIntros, true);
    cw::host::installSifLog(runtime);
    // The in-engine speech never reaches the SPU2 voice; play the decoded line on the host.
    installSpeech(runtime, *disc);
    cw::host::installWidescreen(runtime);
    cw::host::installFrameRate(runtime, settings.frameRate);
    cw::host::installLoadSpeed(runtime);
    if (o.rwWatch)
        cw::host::installRwWatch(runtime);
    if (o.rwWorld)
        cw::host::installRwWorldWatch(runtime, disc.get());
    if (o.binkWatch)
        cw::host::installBinkWatch(runtime);
    if (o.audioWatch)
        cw::host::installAudioWatch(runtime);
    if (!o.record.empty() && !cw::host::installRecorder(runtime, o.record, o.recordEvery))
        usage("--record: can't write the record file");
    if (o.frames != 0)
        cw::host::stopAfterFrames(runtime, o.frames);
    if ((o.native || settings.native) &&
        !cw::host::installNativeRenderer(runtime, o.disc.string(), ps2x::hostSettings().renderer == "none"))
        std::fprintf(stderr, "[native] can't create the scene ring; the GS picture stays\n");
    else if (!o.sceneRing.empty() && !o.native && !settings.native && !cw::host::installSceneRing(runtime, o.sceneRing))
        usage("--scene-ring: can't create the ring (see the [scene] line)");
    if (!o.captureScene.empty() && !cw::host::installSceneCapture(runtime, o.captureScene, o.captureEvery, o.captureRun))
        usage("--capture-scene: can't capture (see the [scene] line)");
    if (o.padClockFrames)
        cw::host::setPadClockFrames(runtime);
    if (!o.startLevel.empty() && !cw::host::installStartLevel(runtime, o.startLevel))
        usage("--start-level: can't start there");
    if (!o.pad.empty() && !cw::host::installPadScript(runtime, o.pad))
        usage("--pad: expected SECONDS:BUTTON[+BUTTON][:hold=S] or SECONDS:stick:..., comma separated (cross, circle, square, triangle, start, select, up, down, left, right, l1, l2, l3, r1, r2, r3)");
    if (!o.padFile.empty() && !cw::host::installPadScriptFile(runtime, o.padFile))
        usage("--pad-file: see --pad for the item syntax");
    // After the pad script, so its presses count too.
    cw::host::installMovieSkip(runtime);
    cw::host::installKarmaVanilla(runtime);
    cw::host::installKarmaWatch(runtime);
    if (o.trace)
    {
        const fs::path repo = o.repo.empty() ? fs::current_path() : o.repo;
        const auto points = cw::host::loadTracePoints(repo / "config/coldwinter.toml",
                                                      repo / "config/coldwinter_functions.csv");
        const size_t n = cw::host::installTrace(runtime, points, o.logPerPoint);
        std::printf("trace: %zu of %zu points\n", n, points.size());
        runtime.setMissingFunctionPolicy(PS2Runtime::MissingFunctionPolicy::Stop);
    }
    std::fflush(stdout);

    std::atomic<bool> done{false};
    std::thread watchdog;
    if (o.seconds > 0)
    {
        watchdog = std::thread([&]()
                               {
            const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(o.seconds);
            while (!done.load() && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (done.load())
                return;
            std::fprintf(stderr, "coldwinter: %.0f s elapsed, stopping\n", o.seconds);
            runtime.requestStop();
            // The game thread may be blocked; do not wait on it for long.
            for (int i = 0; i < 60 && !done.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (!done.load())
            {
                if (o.trace)
                    cw::host::writeTraceSummary(stderr);
                if (o.rwWatch)
                    cw::host::writeRwWatchSummary(stderr);
            cw::host::writeRwWorldSummary(stderr);
                if (o.binkWatch)
                    cw::host::writeBinkWatchSummary(stderr);
                cw::host::closeRecorder();
                cw::host::closeSceneCapture();
                std::fflush(stdout);
                std::_Exit(3);
            } });
    }

    // pause_on_focus_loss: the game window is the foreground one when its title contains
    // "Cold Winter". Pausing goes through the runtime's own pause flag, which the EE
    // scheduler waits on. Windows only for now; Linux needs a display-server hook.
    std::thread focus;
#if defined(_WIN32)
    if (settings.pauseOnFocusLoss)
        focus = std::thread([&]()
                            {
            bool paused = false;
            while (!done.load(std::memory_order_relaxed))
            {
                wchar_t title[128] = {};
                HWND foreground = GetForegroundWindow();
                const bool focused = foreground != nullptr && GetWindowTextW(foreground, title, 128) > 0 &&
                                     std::wcsstr(title, L"Cold Winter") != nullptr;
                if (!focused && !paused)
                {
                    ps2x::setEmulationPaused(true);
                    paused = true;
                }
                else if (focused && paused)
                {
                    ps2x::setEmulationPaused(false);
                    paused = false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            if (paused)
                ps2x::setEmulationPaused(false); });
#else
    if (settings.pauseOnFocusLoss)
        std::fprintf(stderr, "[settings] pause_on_focus_loss is Windows only for now\n");
#endif

#if defined(CW_PROFILE)
    bdr_profile::installCrashReport();
    bdr_profile::Sampler profile; // BDR_PROFILE=1
#endif
    // Host-native movie: the Bink IOP path is a black screen on this build, so a .BIK
    // can be played with FFmpeg before the game starts. BDR_FFMPEG names the player.
    if (!o.playMovie.empty())
    {
        const char *playerEnv = std::getenv("BDR_FFMPEG");
        const std::string player = playerEnv && *playerEnv ? playerEnv : "ffplay";
        const std::string command = "\"" + player + "\" -autoexit -window_title \"Cold Winter movie\" \"" + o.playMovie + "\"";
        // cmd.exe strips one outer quote pair; the player path keeps its own.
        const std::string shellCommand = "\"" + command + "\"";
        std::fprintf(stderr, "[movie] starting %s\n", command.c_str());
        std::fflush(stderr);
        const int rc = std::system(shellCommand.c_str());
        std::fprintf(stderr, "[movie] player exited with %d\n", rc);
    }
    {
        // CW_STATUS_SECONDS=N: the runtime's status line (VSync, the EE's PC and RA, IOP and SPU2
        // counters) every N seconds of host time, to see where a stalled run sits.
        PS2Runtime::RunOptions runOptions;
        if (const char *status = std::getenv("CW_STATUS_SECONDS"))
            runOptions.statusInterval = std::chrono::milliseconds(static_cast<long long>(std::atof(status) * 1000.0));
        runtime.run(runOptions);
    }
    done.store(true);
    cw::host::closeRecorder();
    cw::host::closeSceneCapture();
    if (watchdog.joinable())
        watchdog.join();
    if (focus.joinable())
        focus.join();
    // IOP modules, threads, semaphores and event flags as the run left them.
    for (const std::string &row : runtime.iopDebugSnapshot().diagnostics)
        std::fprintf(stderr, "%s\n", row.c_str());
    if (o.trace)
        cw::host::writeTraceSummary(stderr);
    if (o.rwWatch)
        cw::host::writeRwWatchSummary(stderr);
            cw::host::writeRwWorldSummary(stderr);
    if (o.binkWatch)
        cw::host::writeBinkWatchSummary(stderr);
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(0);
}
