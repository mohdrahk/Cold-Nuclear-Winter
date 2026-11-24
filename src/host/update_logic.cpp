// The updater's decisions (update_logic.h): version order, GitHub's release JSON, which release to take and which
// paths in a zip may be written. No network and no file changes. Hand-written: this guards the player's saves, and
// a model's draft failed its tests.

#include "update_logic.h"

#include <algorithm>
#include <cctype>
#include <cstddef>

namespace cw::host
{
    namespace
    {
        constexpr int kMaxDepth = 64;

        // A strict JSON reader that fills in only the fields a release needs. `depth` is nesting below the root:
        // the root's own keys are at depth 1, an asset's at depth 3 (root, assets array, asset).
        class ReleaseReader
        {
        public:
            explicit ReleaseReader(const std::string &text) : m_text(text) {}

            bool read(LatestRelease &out, bool &hasTag)
            {
                skipSpace();
                if (!peekIs('{') || !readRootObject(out, hasTag))
                    return false;
                skipSpace();
                return m_pos == m_text.size();
            }

        private:
            const std::string &m_text;
            size_t m_pos = 0;

            bool peekIs(char c) const { return m_pos < m_text.size() && m_text[m_pos] == c; }

            void skipSpace()
            {
                while (m_pos < m_text.size() && (m_text[m_pos] == ' ' || m_text[m_pos] == '\t' || m_text[m_pos] == '\n' || m_text[m_pos] == '\r'))
                    ++m_pos;
            }

            bool eat(char c)
            {
                skipSpace();
                if (!peekIs(c))
                    return false;
                ++m_pos;
                return true;
            }

            bool readHex4(unsigned &value)
            {
                if (m_pos + 4 > m_text.size())
                    return false;
                value = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const char c = m_text[m_pos++];
                    value <<= 4;
                    if (c >= '0' && c <= '9')
                        value |= static_cast<unsigned>(c - '0');
                    else if (c >= 'a' && c <= 'f')
                        value |= static_cast<unsigned>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F')
                        value |= static_cast<unsigned>(c - 'A' + 10);
                    else
                        return false;
                }
                return true;
            }

            bool readString(std::string &out)
            {
                skipSpace();
                if (!peekIs('"'))
                    return false;
                ++m_pos;
                out.clear();
                while (m_pos < m_text.size())
                {
                    const char c = m_text[m_pos++];
                    if (c == '"')
                        return true;
                    if (static_cast<unsigned char>(c) < 0x20)
                        return false;
                    if (c != '\\')
                    {
                        out.push_back(c);
                        continue;
                    }
                    if (m_pos >= m_text.size())
                        return false;
                    const char e = m_text[m_pos++];
                    switch (e)
                    {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u':
                    {
                        unsigned code = 0;
                        if (!readHex4(code))
                            return false;
                        // Only below 0x80 matters for names and urls; others stay out of them on purpose.
                        out.push_back(code < 0x80u ? static_cast<char>(code) : '?');
                        break;
                    }
                    default:
                        return false;
                    }
                }
                return false;
            }

            bool readLiteral(const char *word)
            {
                for (const char *p = word; *p; ++p, ++m_pos)
                    if (m_pos >= m_text.size() || m_text[m_pos] != *p)
                        return false;
                return true;
            }

            bool skipNumber()
            {
                const size_t start = m_pos;
                if (peekIs('-'))
                    ++m_pos;
                while (m_pos < m_text.size() && (std::isdigit(static_cast<unsigned char>(m_text[m_pos])) || m_text[m_pos] == '.' ||
                                                 m_text[m_pos] == 'e' || m_text[m_pos] == 'E' || m_text[m_pos] == '+' || m_text[m_pos] == '-'))
                    ++m_pos;
                return m_pos > start && std::isdigit(static_cast<unsigned char>(m_text[m_pos - 1]));
            }

            bool skipValue(int depth)
            {
                if (depth > kMaxDepth)
                    return false;
                skipSpace();
                if (m_pos >= m_text.size())
                    return false;
                const char c = m_text[m_pos];
                if (c == '"')
                {
                    std::string ignored;
                    return readString(ignored);
                }
                if (c == '{')
                {
                    ++m_pos;
                    if (eat('}'))
                        return true;
                    do
                    {
                        std::string key;
                        if (!readString(key) || !eat(':') || !skipValue(depth + 1))
                            return false;
                    } while (eat(','));
                    return eat('}');
                }
                if (c == '[')
                {
                    ++m_pos;
                    if (eat(']'))
                        return true;
                    do
                    {
                        if (!skipValue(depth + 1))
                            return false;
                    } while (eat(','));
                    return eat(']');
                }
                if (c == 't')
                    return readLiteral("true");
                if (c == 'f')
                    return readLiteral("false");
                if (c == 'n')
                    return readLiteral("null");
                return skipNumber();
            }

            bool readBool(bool &out)
            {
                skipSpace();
                if (peekIs('t'))
                {
                    out = true;
                    return readLiteral("true");
                }
                if (peekIs('f'))
                {
                    out = false;
                    return readLiteral("false");
                }
                return skipValue(1); // null or another type: keep the default
            }

            bool readAsset(ReleaseAsset &asset)
            {
                if (!eat('{'))
                    return false;
                if (eat('}'))
                    return true;
                do
                {
                    std::string key;
                    if (!readString(key) || !eat(':'))
                        return false;
                    skipSpace();
                    if (key == "name" && peekIs('"'))
                    {
                        if (!readString(asset.name))
                            return false;
                    }
                    else if (key == "browser_download_url" && peekIs('"'))
                    {
                        if (!readString(asset.url))
                            return false;
                    }
                    else if (!skipValue(3))
                        return false; // author, uploader and asset "url" go here
                } while (eat(','));
                return eat('}');
            }

            bool readAssets(std::vector<ReleaseAsset> &assets)
            {
                if (!eat('['))
                    return false;
                if (eat(']'))
                    return true;
                do
                {
                    ReleaseAsset asset;
                    if (!readAsset(asset))
                        return false;
                    assets.push_back(std::move(asset));
                } while (eat(','));
                return eat(']');
            }

            bool readRootObject(LatestRelease &out, bool &hasTag)
            {
                if (!eat('{'))
                    return false;
                if (eat('}'))
                    return true;
                do
                {
                    std::string key;
                    if (!readString(key) || !eat(':'))
                        return false;
                    skipSpace();
                    if (key == "tag_name")
                    {
                        if (!peekIs('"') || !readString(out.tag))
                            return false;
                        hasTag = true;
                    }
                    else if (key == "draft")
                    {
                        if (!readBool(out.draft))
                            return false;
                    }
                    else if (key == "prerelease")
                    {
                        if (!readBool(out.prerelease))
                            return false;
                    }
                    else if (key == "assets" && peekIs('['))
                    {
                        if (!readAssets(out.assets))
                            return false;
                    }
                    else if (!skipValue(1))
                        return false;
                } while (eat(','));
                return eat('}');
            }
        };

        std::string lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }

        // Splits on either slash, dropping "." and empty parts. Sets dotDot if any part is "..".
        std::vector<std::string> pathParts(const std::string &path, bool &dotDot)
        {
            std::vector<std::string> parts;
            std::string part;
            const auto flush = [&]()
            {
                if (part == "..")
                    dotDot = true;
                if (!part.empty() && part != ".")
                    parts.push_back(part);
                part.clear();
            };
            for (const char c : path)
            {
                if (c == '/' || c == '\\')
                    flush();
                else
                    part.push_back(c);
            }
            flush();
            return parts;
        }
    }

    std::optional<std::array<int, 3>> parseVersion(const std::string &tag)
    {
        size_t pos = !tag.empty() && tag[0] == 'v' ? 1u : 0u;
        std::array<int, 3> out{};
        for (int field = 0; field < 3; ++field)
        {
            const size_t start = pos;
            long long value = 0;
            while (pos < tag.size() && tag[pos] >= '0' && tag[pos] <= '9')
            {
                value = value * 10 + (tag[pos] - '0');
                if (value > 2147483647LL)
                    return std::nullopt;
                ++pos;
            }
            if (pos == start)
                return std::nullopt;
            out[static_cast<size_t>(field)] = static_cast<int>(value);
            if (field < 2)
            {
                if (pos >= tag.size() || tag[pos] != '.')
                    return std::nullopt;
                ++pos;
            }
        }
        if (pos != tag.size())
            return std::nullopt;
        return out;
    }

    bool isNewerVersion(const std::string &current, const std::string &latest)
    {
        const auto a = parseVersion(current), b = parseVersion(latest);
        return a && b && *b > *a;
    }

    std::optional<LatestRelease> parseLatestRelease(const std::string &json)
    {
        LatestRelease out;
        bool hasTag = false;
        ReleaseReader reader(json);
        if (!reader.read(out, hasTag) || !hasTag)
            return std::nullopt;
        return out;
    }

    std::optional<std::string> chooseUpdate(const LatestRelease &release, const std::string &current,
                                            const std::string &zipName, bool allowInsecure)
    {
        if (release.draft || release.prerelease || !isNewerVersion(current, release.tag))
            return std::nullopt;
        return findAssetUrl(release, zipName, allowInsecure);
    }

    std::optional<std::string> findAssetUrl(const LatestRelease &release, const std::string &name, bool allowInsecure)
    {
        for (const auto &asset : release.assets)
            if (asset.name == name && (allowInsecure || asset.url.rfind("https://", 0) == 0))
                return asset.url;
        return std::nullopt;
    }

    std::optional<std::string> findSha256(const std::string &sums, const std::string &name)
    {
        std::optional<std::string> found;
        size_t start = 0;
        while (start < sums.size())
        {
            size_t end = sums.find('\n', start);
            if (end == std::string::npos)
                end = sums.size();
            std::string line = sums.substr(start, end - start);
            start = end + 1;
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.size() < 67 || line[64] != ' ' || (line[65] != ' ' && line[65] != '*'))
                continue;
            if (line.compare(66, std::string::npos, name) != 0)
                continue;
            std::string hash = lower(line.substr(0, 64));
            if (!std::all_of(hash.begin(), hash.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
                return std::nullopt;
            if (found && *found != hash)
                return std::nullopt;
            found = hash;
        }
        return found;
    }

    bool isSafeToReplace(const std::string &zipPath)
    {
        if (zipPath.empty() || zipPath[0] == '/' || zipPath[0] == '\\')
            return false;
        if (zipPath.size() >= 2 && zipPath[1] == ':' && std::isalpha(static_cast<unsigned char>(zipPath[0])))
            return false;
        bool dotDot = false;
        const auto parts = pathParts(zipPath, dotDot);
        if (dotDot || parts.empty())
            return false;
        const std::string top = lower(parts[0]);
        for (const char *owned : {"assets", "saves", "mc0", "mc1", "userdata", ".update"})
            if (top == owned)
                return false;
        return !(parts.size() == 1 && top == "coldwinter.toml");
    }

    std::vector<std::string> planReplace(const std::vector<std::string> &zipEntries, std::vector<std::string> *refused)
    {
        std::vector<std::string> plan;
        for (const auto &entry : zipEntries)
        {
            if (!entry.empty() && (entry.back() == '/' || entry.back() == '\\'))
                continue; // a folder
            if (isSafeToReplace(entry))
                plan.push_back(entry);
            else if (refused)
                refused->push_back(entry);
        }
        return plan;
    }
}
