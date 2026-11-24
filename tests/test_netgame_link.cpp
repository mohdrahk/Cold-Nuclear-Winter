// The netgame linker's refusals, with no game data: the byte-identical check against
// link_netgame.py needs the player's disc and is recorded in docs/FIRST_START.md.

#include "netgame_link.h"

#include <cstdio>

namespace
{
    int failures = 0;

    void expect(bool condition, const char *what)
    {
        if (!condition)
        {
            std::fprintf(stderr, "FAIL: %s\n", what);
            ++failures;
        }
    }
}

int main()
{
    const std::vector<uint8_t> elf(64, 0), rel(64, 0);

    const auto misaligned = cw::host::linkNetgame(elf, rel, 0x00801000u);
    expect(!misaligned.ok, "a base with low 16 bits set is refused");
    expect(misaligned.error.find("64 KB") != std::string::npos, "the refusal names the alignment");

    const auto wrongRel = cw::host::linkNetgame(elf, rel);
    expect(!wrongRel.ok, "a NETGAME.REL with another hash is refused");
    expect(wrongRel.error.find("USA disc") != std::string::npos, "the refusal names the expected disc");
    expect(wrongRel.elf.empty(), "a refusal writes no image");

    if (failures == 0)
        std::printf("netgame_link: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
