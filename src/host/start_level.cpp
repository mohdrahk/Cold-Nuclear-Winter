// The game keeps the current level's name at kLevelName, and FUN_001091c0 reads it to load that level. The first level a
// new game asks for, PRBR, comes from the front end's data on the disc rather than from the ELF, so this swaps the name
// once, on the way into that function. It lets each level be tested without playing through the ones before it.

#include "start_level.h"

#include "ps2_runtime.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kLoadLevel = 0x001091c0u;
        constexpr uint32_t kLevelName = 0x007219b0u;
        constexpr char kFirstLevel[] = "PRBR";

        PS2Runtime::RecompiledFunction g_original = nullptr;
        char g_target[8] = {};
        bool g_done = false;

        void loadLevelHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            char *name = reinterpret_cast<char *>(rdram + kLevelName);
            if (!g_done && std::memcmp(name, kFirstLevel, sizeof(kFirstLevel)) == 0)
            {
                g_done = true;
                std::memcpy(name, g_target, sizeof(g_target));
                std::fprintf(stderr, "[start-level] %s instead of %s\n", g_target, kFirstLevel);
            }
            g_original(rdram, ctx, runtime);
        }
    }

    bool installStartLevel(PS2Runtime &runtime, const std::string &name)
    {
        if (name.empty() || name.size() >= sizeof(g_target))
            return false;
        std::memcpy(g_target, name.c_str(), name.size() + 1);
        g_original = runtime.lookupFunction(kLoadLevel);
        if (!g_original)
            return false;
        runtime.replaceFunction(kLoadLevel, loadLevelHook);
        return true;
    }
}
