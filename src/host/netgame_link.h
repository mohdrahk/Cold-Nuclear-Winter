// Statically links MODULES/NETGAME.REL (an SN Systems DLL) into the boot ELF at first start.
// A C++ port of tools/netgame/link_netgame.py, so the player's PC needs no Python for it; the
// output is byte-identical to the Python tool's (docs/FIRST_START.md, docs/NETGAME_LINK.md).
// Uses only the standard library.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace cw::host
{
    // SHA-256 of the USA disc's MODULES/NETGAME.REL, which pins the linker's constants.
    inline constexpr const char *kNetgameRelSha256 =
        "4d4cc3418edac4bc98fc1a739bf55ff1456da325165ba3e291e95650e8bde959";

    // The address the first-start build loads the module at.
    inline constexpr uint32_t kNetgameBase = 0x00800000u;

    struct NetgameLinkResult
    {
        bool ok = false;
        std::vector<uint8_t> elf; // the linked image (game.elf)
        std::string log;          // the same summary lines link_netgame.py prints
        std::string error;        // why it failed, when ok is false
    };

    // elf: the retail boot ELF; rel: NETGAME.REL's bytes; base: 64 KB aligned.
    NetgameLinkResult linkNetgame(const std::vector<uint8_t> &elf, const std::vector<uint8_t> &rel,
                                  uint32_t base = kNetgameBase);
}
