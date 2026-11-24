// Development check for the C++ netgame linker (src/host/netgame_link.cpp): links the ELF with
// MODULES/NETGAME.REL read from a disc (ISO or folder) and writes the result, so its hash can be
// compared with tools/netgame/link_netgame.py's. The game itself links in the host at first start.
//
//   clang++ -std=c++20 -O2 -Isrc/host -Isrc/runtime tools/netgame/link_netgame_cli.cpp
//           src/host/netgame_link.cpp src/host/game_stamp.cpp src/runtime/disc/disc.cpp -o link_netgame.exe
//   link_netgame.exe ELF DISC OUT

#include "disc/disc.h"
#include "netgame_link.h"

#include <cstdio>
#include <fstream>
#include <iterator>

int main(int argc, char **argv)
{
    if (argc != 4)
    {
        std::fprintf(stderr, "usage: link_netgame ELF DISC OUT\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    const std::vector<uint8_t> elf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string error;
    const auto disc = cw::disc::mount(argv[2], &error);
    if (!disc)
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    const auto rel = cw::disc::readFile(*disc, "MODULES/NETGAME.REL");
    if (!rel)
    {
        std::fprintf(stderr, "cannot find MODULES/NETGAME.REL on the disc\n");
        return 1;
    }
    const cw::host::NetgameLinkResult result = cw::host::linkNetgame(elf, *rel);
    std::fputs(result.log.c_str(), stdout);
    if (!result.ok)
    {
        std::fprintf(stderr, "%s\n", result.error.c_str());
        return 1;
    }
    std::ofstream out(argv[3], std::ios::binary);
    out.write(reinterpret_cast<const char *>(result.elf.data()), static_cast<std::streamsize>(result.elf.size()));
    std::printf("wrote %s\n", argv[3]);
    return out ? 0 : 1;
}
