// The decisions the built-in updater makes (docs/LAUNCHER.md, step 5), with no network and no file
// changes, so they can be tested. The download and the actual replacing are written separately.
// Uses only the standard library.

#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace cw::host
{
    // "v1.2.3" or "1.2.3". Exactly three whole numbers, each with no sign and no spaces. A suffix
    // such as "-beta" or anything else makes it invalid: only plain releases are offered.
    std::optional<std::array<int, 3>> parseVersion(const std::string &tag);

    // True only if both parse and latest is higher. "1.10.0" is newer than "1.9.0".
    bool isNewerVersion(const std::string &current, const std::string &latest);

    struct ReleaseAsset
    {
        std::string name;
        std::string url;
    };

    struct LatestRelease
    {
        std::string tag;
        bool draft = false;
        bool prerelease = false;
        std::vector<ReleaseAsset> assets;
    };

    // Reads GitHub's "latest release" JSON: tag_name, draft, prerelease, and name and
    // browser_download_url of each entry in assets. Handles nested objects and arrays it doesn't
    // need (such as "author" and "uploader", which have their own "name" and "url" keys, and which
    // must not be mistaken for the asset's), any key order, whitespace, and escaped characters in
    // strings (\" \\ \/ \n \t \uXXXX below 0x80). Returns nullopt if the text isn't valid JSON of
    // that shape or tag_name is missing.
    std::optional<LatestRelease> parseLatestRelease(const std::string &json);

    // The url to download: not draft, not prerelease, valid and newer tag, an asset with exactly
    // the name zipName, and a url starting with "https://". Otherwise nullopt. allowInsecure
    // accepts any scheme, for a local test server only.
    std::optional<std::string> chooseUpdate(const LatestRelease &release, const std::string &current,
                                            const std::string &zipName, bool allowInsecure = false);

    // The url of the asset named exactly name, under the same scheme rule as chooseUpdate.
    std::optional<std::string> findAssetUrl(const LatestRelease &release, const std::string &name,
                                            bool allowInsecure = false);

    // The hash a SHA256SUMS file (`sha256sum` output) lists for name: lines of 64 hex digits, a
    // space, then a space or '*', then the file name. Returned in lowercase. nullopt if the name is
    // missing, listed twice with different hashes, or its line is malformed.
    std::optional<std::string> findSha256(const std::string &sums, const std::string &name);

    // True if a path in the zip may be written into the install folder. Refuses the empty path,
    // absolute paths ("/x", "\\x", "C:\x", "C:x"), any ".." part, either slash style, and anything
    // a player owns: assets/, saves/, mc0/, mc1/ and userdata/ at the top level (any case), the
    // updater's own work folder .update/, and the
    // file coldwinter.toml at the top level (any case). "compiler/saves/x" is fine: only the top
    // level is protected.
    bool isSafeToReplace(const std::string &zipPath);

    // The entries of a zip that would be written, in the order given, and the refused ones in
    // refused (if not null). A name ending in a slash is a folder and goes in neither list.
    std::vector<std::string> planReplace(const std::vector<std::string> &zipEntries,
                                         std::vector<std::string> *refused = nullptr);
}
