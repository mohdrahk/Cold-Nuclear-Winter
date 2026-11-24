// update_logic.h test: versions, GitHub's JSON, which release is taken and which paths may be written.

#include "update_logic.h"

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

    const char *const kRelease = R"json({
  "url": "https://api.github.com/releases/1",
  "author": {"name": "not an asset", "login": "x", "url": "https://api.github.com/users/x"},
  "tag_name": "v1.2.0",
  "name": "Release \"one\"",
  "draft": false,
  "prerelease": false,
  "body": "text with [brackets] and {braces} and \"quotes\" and a \\ and \u0041",
  "assets": [
    {
      "url": "https://api.github.com/assets/9",
      "uploader": {"name": "uploader name", "url": "https://api.github.com/users/y"},
      "name": "ColdWinter-Linux.zip",
      "size": 123,
      "browser_download_url": "https://github.com/o/r/releases/download/v1.2.0/ColdWinter-Linux.zip"
    },
    {
      "browser_download_url": "https://github.com/o/r/releases/download/v1.2.0/ColdWinter-Windows.zip",
      "name": "ColdWinter-Windows.zip"
    }
  ]
})json";
}

int main()
{
    { // versions
        const auto v = parseVersion("v1.20.3");
        CHECK(v.has_value());
        if (v)
            CHECK((*v)[0] == 1 && (*v)[1] == 20 && (*v)[2] == 3);
        CHECK(parseVersion("0.0.1").has_value());
        for (const char *bad : {"", "v", "1", "1.2", "1.2.3.4", "1.2.x", "1.2.3-beta", " 1.2.3", "1.2.3 ", "-1.2.3", "+1.2.3", "V1.2.3", "1..3", "1.2.99999999999999"})
            CHECK(!parseVersion(bad).has_value());
        CHECK(isNewerVersion("v1.9.0", "v1.10.0"));
        CHECK(isNewerVersion("1.2.3", "v2.0.0"));
        CHECK(isNewerVersion("1.2.3", "1.2.4"));
        CHECK(!isNewerVersion("1.2.3", "1.2.3"));
        CHECK(!isNewerVersion("1.10.0", "1.9.0"));
        CHECK(!isNewerVersion("bad", "1.0.0"));
        CHECK(!isNewerVersion("1.0.0", "bad"));
    }
    { // the JSON
        const auto r = parseLatestRelease(kRelease);
        CHECK(r.has_value());
        if (r)
        {
            CHECK(r->tag == "v1.2.0" && !r->draft && !r->prerelease);
            CHECK(r->assets.size() == 2);
            if (r->assets.size() == 2)
            {
                CHECK(r->assets[0].name == "ColdWinter-Linux.zip");
                CHECK(r->assets[0].url == "https://github.com/o/r/releases/download/v1.2.0/ColdWinter-Linux.zip");
                CHECK(r->assets[1].name == "ColdWinter-Windows.zip");
                CHECK(r->assets[1].url == "https://github.com/o/r/releases/download/v1.2.0/ColdWinter-Windows.zip");
            }
        }
        const auto esc = parseLatestRelease(R"({"tag_name":"v\u0031.0.0","draft":true,"prerelease":true,"assets":[{"name":"a\/b\"c","browser_download_url":"x"}]})");
        CHECK(esc.has_value());
        if (esc)
        {
            CHECK(esc->tag == "v1.0.0" && esc->draft && esc->prerelease);
            CHECK(esc->assets.size() == 1 && esc->assets[0].name == "a/b\"c");
        }
        const auto none = parseLatestRelease(R"({"tag_name":"v1.0.0"})");
        CHECK(none.has_value() && none->assets.empty());
        for (const char *bad : {"", "[]", "{", "null", R"({"name":"no tag"})", R"({"tag_name":"v1.0.0")", R"({"tag_name":"v1.0.0"} junk)", R"({"tag_name":5})"})
            CHECK(!parseLatestRelease(bad).has_value());
    }
    { // choosing
        LatestRelease r;
        r.tag = "v1.2.0";
        r.assets = {{"ColdWinter-Windows.zip", "https://x/w.zip"}, {"Other.zip", "https://x/o.zip"}};
        CHECK(chooseUpdate(r, "1.1.0", "ColdWinter-Windows.zip") == "https://x/w.zip");
        CHECK(!chooseUpdate(r, "1.2.0", "ColdWinter-Windows.zip").has_value());
        CHECK(!chooseUpdate(r, "1.3.0", "ColdWinter-Windows.zip").has_value());
        CHECK(!chooseUpdate(r, "1.1.0", "coldwinter-windows.zip").has_value());
        auto d = r;
        d.draft = true;
        CHECK(!chooseUpdate(d, "1.1.0", "ColdWinter-Windows.zip").has_value());
        auto p = r;
        p.prerelease = true;
        CHECK(!chooseUpdate(p, "1.1.0", "ColdWinter-Windows.zip").has_value());
        auto h = r;
        h.assets[0].url = "http://x/w.zip";
        CHECK(!chooseUpdate(h, "1.1.0", "ColdWinter-Windows.zip").has_value());
    }
    { // paths
        for (const char *ok : {"ColdWinter.exe", "compiler/clang.exe", "compiler\\lld.exe", "compiler/saves/x", "assets.txt", "saves2/x", "docs/coldwinter.toml", "a..b/c"})
            CHECK(isSafeToReplace(ok));
        for (const char *bad : {"", "/etc/passwd", "\\x", "C:\\x", "C:x", "c:/x", "..", "../x", "a/../b", "a\\..\\b", "a/..",
                                "assets/x", "ASSETS/x", "assets\\x", "assets", "saves/x", "Saves/x", "mc0/a", "mc1/a", "userdata/a",
                                "coldwinter.toml", "ColdWinter.TOML", "./assets/x", "./coldwinter.toml", ".update/x", ".UPDATE/journal.txt"})
            CHECK(!isSafeToReplace(bad));
    }
    { // the plan
        std::vector<std::string> refused;
        const auto plan = planReplace({"ColdWinter.exe", "compiler/", "compiler/clang.exe", "assets/", "assets/x.iso", "../evil", "coldwinter.toml"}, &refused);
        CHECK((plan == std::vector<std::string>{"ColdWinter.exe", "compiler/clang.exe"}));
        CHECK((refused == std::vector<std::string>{"assets/x.iso", "../evil", "coldwinter.toml"}));
        CHECK(planReplace({"a"}).size() == 1);
    }

    { // SHA256SUMS
        const std::string a(64, 'a'), b(64, 'b');
        const std::string sums = a + "  ColdWinter.zip\n" + b + " *SHA256SUMS.sig\r\n" + "junk line\n";
        CHECK(findSha256(sums, "ColdWinter.zip") == a);
        CHECK(findSha256(sums, "SHA256SUMS.sig") == b);
        CHECK(!findSha256(sums, "coldwinter.zip").has_value());
        CHECK(!findSha256(sums, "ColdWinter").has_value());
        CHECK(findSha256(std::string(64, 'A') + "  x", "x") == a);
        CHECK(!findSha256(std::string(63, 'a') + "   x", "x").has_value());
        CHECK(!findSha256(std::string(64, 'g') + "  x", "x").has_value());
        CHECK(!findSha256(a + "  x\n" + b + "  x\n", "x").has_value());
        CHECK(findSha256(a + "  x\n" + a + "  x", "x") == a);
        CHECK(!findSha256("", "x").has_value());
    }
    { // assets by name
        LatestRelease r;
        r.assets = {{"SHA256SUMS", "https://x/SHA256SUMS"}, {"Other", "http://x/o"}};
        CHECK(findAssetUrl(r, "SHA256SUMS") == std::string("https://x/SHA256SUMS"));
        CHECK(!findAssetUrl(r, "Other").has_value());
        CHECK(findAssetUrl(r, "Other", true) == std::string("http://x/o"));
        CHECK(!findAssetUrl(r, "sha256sums").has_value());
    }

    if (g_failures)
    {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return EXIT_FAILURE;
    }
    std::puts("ok");
    return EXIT_SUCCESS;
}
