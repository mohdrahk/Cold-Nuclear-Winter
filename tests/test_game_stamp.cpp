// game_stamp.h test: SHA-256 against FIPS 180-4 vectors, block edges, big files, stamp text and rebuild rules.

#include "game_stamp.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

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

    std::string hashOf(const std::string &s) { return sha256Hex(s.data(), s.size()); }
}

int main()
{
    // FIPS 180-4 examples
    CHECK(hashOf("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(hashOf("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hashOf("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    // padding edges: 55, 56 and 64 bytes of 'a' (Python hashlib)
    CHECK(hashOf(std::string(55, 'a')) == "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
    CHECK(hashOf(std::string(56, 'a')) == "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a");
    CHECK(hashOf(std::string(64, 'a')) == "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");

    { // files, including one bigger than the read chunk
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "cw_test_game_stamp";
        fs::remove_all(dir);
        fs::create_directories(dir);
        const std::string small = (dir / "abc.bin").string();
        std::ofstream(small, std::ios::binary) << "abc";
        CHECK(sha256File(small) == hashOf("abc"));
        const std::string big = (dir / "big.bin").string();
        const std::string million(2500000, 'a');
        std::ofstream(big, std::ios::binary).write(million.data(), million.size());
        CHECK(sha256File(big) == hashOf(million));
        // file sizes that sit on the padding edges, including none and whole blocks
        for (const size_t size : {size_t(0), size_t(55), size_t(56), size_t(64), size_t(128), size_t(1024 * 1024)})
        {
            const std::string edge = (dir / "edge.bin").string();
            const std::string content(size, 'b');
            std::ofstream(edge, std::ios::binary).write(content.data(), content.size());
            CHECK(sha256File(edge) == hashOf(content));
        }
        CHECK(!sha256File((dir / "missing.bin").string()).has_value());
        fs::remove_all(dir);
    }

    CHECK(isKnownRetailElf(kRetailElfSha256));
    CHECK(isKnownRetailElf("EF329EAC3EBD9F34EEBEAC4A4B4DEFE6F8A62A8E4A3A75AEED313A552D4B0C51"));
    CHECK(!isKnownRetailElf(hashOf("abc")));
    CHECK(!isKnownRetailElf(""));

    const GameStamp want{"abcd", "1.2", "7"};
    { // round trip
        const auto back = parseStamp(formatStamp(want));
        CHECK(back.has_value());
        if (back)
            CHECK(back->elfSha256 == "abcd" && back->recompilerVersion == "1.2" && back->configVersion == "7");
    }
    { // other order, CRLF, blanks, unknown keys
        const auto s = parseStamp("\r\nconfig_version=7\r\nfuture=x\r\nrecompiler_version=1.2\r\n\r\nelf_sha256=abcd\r\n");
        CHECK(s.has_value());
        if (s)
            CHECK(s->elfSha256 == "abcd" && s->recompilerVersion == "1.2" && s->configVersion == "7");
    }
    CHECK(!parseStamp("").has_value());
    CHECK(!parseStamp("elf_sha256=abcd\nrecompiler_version=1.2\n").has_value());
    CHECK(!parseStamp("elf_sha256=\nrecompiler_version=1.2\nconfig_version=7\n").has_value());

    CHECK(needsRebuild(std::nullopt, want));
    CHECK(!needsRebuild(want, want));
    CHECK(!needsRebuild(GameStamp{"ABCD", "1.2", "7"}, want));
    CHECK(needsRebuild(GameStamp{"abce", "1.2", "7"}, want));
    CHECK(needsRebuild(GameStamp{"abcd", "1.3", "7"}, want));
    CHECK(needsRebuild(GameStamp{"abcd", "1.2", "8"}, want));

    if (g_failures)
    {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return EXIT_FAILURE;
    }
    std::puts("ok");
    return EXIT_SUCCESS;
}
