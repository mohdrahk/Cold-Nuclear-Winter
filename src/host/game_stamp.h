// Checks the player's game executable and decides when game.dll must be rebuilt (docs/LAUNCHER.md,
// steps 2 and 3). Uses only the standard library, so it can be tested with no runtime.

#pragma once

#include <optional>
#include <string>

namespace cw::host
{
    // SHA-256 of SLUS_208.45 from the USA disc, the executable releases are made from.
    inline constexpr const char *kRetailElfSha256 =
        "ef329eac3ebd9f34eebeac4a4b4defe6f8a62a8e4a3a75aeed313a552d4b0c51";

    // Lowercase hex SHA-256 (FIPS 180-4), implemented here with no library.
    std::string sha256Hex(const void *data, size_t size);

    // Reads the file in chunks of at most 1 MB, so a big file needs no big buffer.
    // Returns nullopt if the file can't be read.
    std::optional<std::string> sha256File(const std::string &path);

    // True if sha256 equals kRetailElfSha256, ignoring the case of the letters.
    bool isKnownRetailElf(const std::string &sha256);

    // What game.dll was built from.
    struct GameStamp
    {
        std::string elfSha256;
        std::string recompilerVersion;
        std::string configVersion;
    };

    // Text form: one "key=value" line each for elf_sha256, recompiler_version and config_version.
    std::string formatStamp(const GameStamp &stamp);

    // Accepts any key order, ignores unknown keys, blank lines and a trailing CR. Returns nullopt
    // if any of the three keys is missing or empty.
    std::optional<GameStamp> parseStamp(const std::string &text);

    // True if there is no stamp, or any of the three fields differs. Hash comparison ignores case.
    bool needsRebuild(const std::optional<GameStamp> &have, const GameStamp &want);
}
