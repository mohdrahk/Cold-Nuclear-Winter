// Disc layer: path handling, the shared directory tree and both backends.
// See disc.h.

#include "disc.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <system_error>

namespace cw::disc
{
    namespace
    {
        std::string upper(std::string_view s)
        {
            std::string out(s);
            for (char &c : out)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return out;
        }

        void setError(std::string *error, std::string message)
        {
            if (error)
                *error = std::move(message);
        }

        struct Node
        {
            Entry entry;
            std::filesystem::path host;               // folder backend only
            std::map<std::string, size_t> children;   // upper-case name -> index into Tree::nodes
            std::vector<size_t> order;                // children in disc order
        };

        // The directory tree both backends share. Node 0 is the root.
        class TreeDisc : public Disc
        {
        public:
            explicit TreeDisc(std::filesystem::path source) : m_source(std::move(source))
            {
                m_nodes.push_back({});
                m_nodes[0].entry.directory = true;
            }

            const std::filesystem::path &source() const override { return m_source; }

            std::optional<Entry> find(std::string_view path) const override
            {
                const Node *node = lookup(path);
                if (!node)
                    return std::nullopt;
                return node->entry;
            }

            std::vector<Entry> list(std::string_view directory) const override
            {
                std::vector<Entry> out;
                const Node *node = lookup(directory);
                if (!node || !node->entry.directory)
                    return out;
                for (size_t index : node->order)
                    out.push_back(m_nodes[index].entry);
                return out;
            }

            uint32_t sectorCount() const override { return m_sectorCount; }

        protected:
            const Node *lookup(std::string_view path) const
            {
                const Node *node = &m_nodes[0];
                for (const std::string &part : splitPath(path))
                {
                    if (!node->entry.directory)
                        return nullptr;
                    auto it = node->children.find(upper(part));
                    if (it == node->children.end())
                        return nullptr;
                    node = &m_nodes[it->second];
                }
                return node;
            }

            size_t addChild(size_t parent, Node child)
            {
                const std::string key = upper(child.entry.name);
                auto existing = m_nodes[parent].children.find(key);
                if (existing != m_nodes[parent].children.end())
                    return existing->second; // first one wins, as in a case-insensitive lookup
                m_nodes.push_back(std::move(child));
                const size_t index = m_nodes.size() - 1;
                m_nodes[parent].children.emplace(key, index);
                m_nodes[parent].order.push_back(index);
                return index;
            }

            std::filesystem::path m_source;
            std::vector<Node> m_nodes;
            uint32_t m_sectorCount = 0;
        };

        uint32_t le32(const uint8_t *p)
        {
            return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                   (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
        }

        // ISO9660 image, 2048-byte sectors, read in place.
        class IsoDisc final : public TreeDisc
        {
        public:
            explicit IsoDisc(std::filesystem::path image) : TreeDisc(std::move(image)) {}

            const char *kind() const override { return "iso"; }

            bool open(std::string *error)
            {
                m_file.open(m_source, std::ios::binary);
                if (!m_file)
                {
                    setError(error, "cannot open " + m_source.string());
                    return false;
                }
                std::error_code ec;
                const uint64_t bytes = std::filesystem::file_size(m_source, ec);
                if (ec || bytes < 17ull * kSectorSize)
                {
                    setError(error, m_source.string() + " is too small to be an ISO9660 image");
                    return false;
                }
                m_imageSectors = static_cast<uint32_t>(std::min<uint64_t>(bytes / kSectorSize, UINT32_MAX));

                // Volume descriptors start at sector 16; type 1 is the primary one, 255 ends the set.
                std::vector<uint8_t> sector(kSectorSize);
                for (uint32_t lsn = 16; lsn < m_imageSectors; ++lsn)
                {
                    if (!readRaw(lsn, 1, sector.data()) || std::memcmp(&sector[1], "CD001", 5) != 0)
                        break;
                    if (sector[0] == 255)
                        break;
                    if (sector[0] != 1)
                        continue;
                    m_sectorCount = std::min(le32(&sector[80]), m_imageSectors);
                    const uint8_t *root = &sector[156];
                    m_nodes[0].entry.lsn = le32(root + 2);
                    m_nodes[0].entry.size = le32(root + 10);
                    std::set<uint32_t> visited;
                    if (!readDirectory(0, visited, 0, error))
                        return false;
                    return true;
                }
                setError(error, m_source.string() + " has no ISO9660 primary volume descriptor");
                return false;
            }

            int64_t read(const Entry &file, uint64_t offset, void *destination, size_t size) const override
            {
                if (file.directory)
                    return -1;
                if (offset >= file.size)
                    return 0;
                const size_t wanted = static_cast<size_t>(std::min<uint64_t>(size, file.size - offset));
                std::lock_guard<std::mutex> lock(m_mutex);
                m_file.clear();
                m_file.seekg(static_cast<std::streamoff>(uint64_t(file.lsn) * kSectorSize + offset));
                m_file.read(static_cast<char *>(destination), static_cast<std::streamsize>(wanted));
                return static_cast<int64_t>(m_file.gcount());
            }

            bool readSectors(uint32_t lsn, uint32_t count, void *destination) const override
            {
                if (uint64_t(lsn) + count > m_sectorCount)
                    return false;
                return readRaw(lsn, count, destination);
            }

        private:
            bool readRaw(uint32_t lsn, uint32_t count, void *destination) const
            {
                const size_t bytes = size_t(count) * kSectorSize;
                std::lock_guard<std::mutex> lock(m_mutex);
                m_file.clear();
                m_file.seekg(static_cast<std::streamoff>(uint64_t(lsn) * kSectorSize));
                m_file.read(static_cast<char *>(destination), static_cast<std::streamsize>(bytes));
                const size_t got = static_cast<size_t>(m_file.gcount());
                if (got < bytes)
                    std::memset(static_cast<uint8_t *>(destination) + got, 0, bytes - got);
                return got == bytes;
            }

            bool readDirectory(size_t index, std::set<uint32_t> &visited, int depth, std::string *error)
            {
                const uint32_t lsn = m_nodes[index].entry.lsn;
                const uint64_t size = m_nodes[index].entry.size;
                if (depth > 32 || !visited.insert(lsn).second)
                {
                    setError(error, "directory loop in " + m_source.string());
                    return false;
                }
                const uint32_t sectors = static_cast<uint32_t>((size + kSectorSize - 1) / kSectorSize);
                if (uint64_t(lsn) + sectors > m_imageSectors)
                {
                    setError(error, "directory past the end of " + m_source.string());
                    return false;
                }
                std::vector<uint8_t> data(size_t(sectors) * kSectorSize);
                if (!readRaw(lsn, sectors, data.data()))
                    return false;

                std::vector<size_t> subdirectories;
                size_t pos = 0;
                while (pos < size)
                {
                    const uint8_t length = data[pos];
                    if (length == 0)
                    {
                        // Records never cross a sector boundary; the rest of this sector is padding.
                        pos = (pos / kSectorSize + 1) * kSectorSize;
                        continue;
                    }
                    if (length < 34 || pos + length > data.size())
                        break;
                    const uint8_t *record = &data[pos];
                    const uint8_t nameLength = record[32];
                    pos += length;
                    if (33u + nameLength > length)
                        continue;
                    if (nameLength == 1 && (record[33] == 0 || record[33] == 1))
                        continue; // "." and ".."
                    Node child;
                    std::string name(reinterpret_cast<const char *>(record + 33), nameLength);
                    if (auto semicolon = name.find(';'); semicolon != std::string::npos)
                        name.resize(semicolon);
                    if (!name.empty() && name.back() == '.')
                        name.pop_back(); // "README." is a file without an extension
                    child.entry.name = name;
                    child.entry.directory = (record[25] & 0x02) != 0;
                    child.entry.lsn = le32(record + 2);
                    child.entry.size = le32(record + 10);
                    const size_t before = m_nodes.size();
                    const size_t added = addChild(index, std::move(child));
                    if (added == before && m_nodes[added].entry.directory)
                        subdirectories.push_back(added);
                }
                for (size_t sub : subdirectories)
                {
                    if (!readDirectory(sub, visited, depth + 1, error))
                        return false;
                }
                return true;
            }

            mutable std::mutex m_mutex;
            mutable std::ifstream m_file;
            uint32_t m_imageSectors = 0;
        };

        // A folder of extracted disc files. Sector ranges are synthetic: they
        // start after the 16 system sectors and follow the tree in name order.
        class FolderDisc final : public TreeDisc
        {
        public:
            explicit FolderDisc(std::filesystem::path root) : TreeDisc(std::move(root)) {}

            const char *kind() const override { return "folder"; }

            bool open(std::string *error)
            {
                std::error_code ec;
                if (!std::filesystem::is_directory(m_source, ec))
                {
                    setError(error, m_source.string() + " is not a folder");
                    return false;
                }
                m_nodes[0].host = m_source;
                m_nextLsn = 16;
                if (!scan(0, 0, error))
                    return false;
                m_sectorCount = m_nextLsn;
                return true;
            }

            int64_t read(const Entry &file, uint64_t offset, void *destination, size_t size) const override
            {
                const Node *node = byLsn(file.lsn);
                if (!node || node->entry.directory || node->entry.name != file.name)
                    return -1;
                if (offset >= node->entry.size)
                    return 0;
                std::ifstream in(node->host, std::ios::binary);
                if (!in)
                    return -1;
                in.seekg(static_cast<std::streamoff>(offset));
                const size_t wanted = static_cast<size_t>(std::min<uint64_t>(size, node->entry.size - offset));
                in.read(static_cast<char *>(destination), static_cast<std::streamsize>(wanted));
                return static_cast<int64_t>(in.gcount());
            }

            bool readSectors(uint32_t lsn, uint32_t count, void *destination) const override
            {
                if (uint64_t(lsn) + count > m_sectorCount)
                    return false;
                auto *out = static_cast<uint8_t *>(destination);
                std::memset(out, 0, size_t(count) * kSectorSize);
                const uint64_t begin = uint64_t(lsn) * kSectorSize;
                const uint64_t end = begin + uint64_t(count) * kSectorSize;
                // Files overlapping [begin, end): start at the last file that begins at or before lsn.
                auto it = m_byLsn.upper_bound(lsn);
                if (it != m_byLsn.begin())
                    --it;
                for (; it != m_byLsn.end(); ++it)
                {
                    const Node &node = m_nodes[it->second];
                    const uint64_t fileBegin = uint64_t(node.entry.lsn) * kSectorSize;
                    if (fileBegin >= end)
                        break;
                    const uint64_t fileEnd = fileBegin + node.entry.size;
                    const uint64_t from = std::max(begin, fileBegin);
                    const uint64_t to = std::min(end, fileEnd);
                    if (from >= to)
                        continue;
                    if (read(node.entry, from - fileBegin, out + (from - begin), size_t(to - from)) < 0)
                        return false;
                }
                return true;
            }

        private:
            const Node *byLsn(uint32_t lsn) const
            {
                auto it = m_byLsn.find(lsn);
                return it == m_byLsn.end() ? nullptr : &m_nodes[it->second];
            }

            bool scan(size_t index, int depth, std::string *error)
            {
                if (depth > 32)
                {
                    setError(error, "folder nesting too deep under " + m_source.string());
                    return false;
                }
                std::vector<std::filesystem::directory_entry> entries;
                std::error_code ec;
                for (const auto &e : std::filesystem::directory_iterator(m_nodes[index].host, ec))
                    entries.push_back(e);
                if (ec)
                {
                    setError(error, "cannot list " + m_nodes[index].host.string() + ": " + ec.message());
                    return false;
                }
                std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b)
                          { return upper(a.path().filename().string()) < upper(b.path().filename().string()); });

                std::vector<size_t> subdirectories;
                for (const auto &e : entries)
                {
                    Node child;
                    child.host = e.path();
                    child.entry.name = e.path().filename().string();
                    child.entry.directory = e.is_directory(ec);
                    if (!child.entry.directory)
                    {
                        if (!e.is_regular_file(ec))
                            continue;
                        child.entry.size = e.file_size(ec);
                        if (ec)
                            continue;
                    }
                    child.entry.lsn = m_nextLsn;
                    const uint64_t sectors = child.entry.directory ? 1 : std::max<uint64_t>(1, (child.entry.size + kSectorSize - 1) / kSectorSize);
                    if (m_nextLsn + sectors > UINT32_MAX)
                    {
                        setError(error, m_source.string() + " is larger than a disc");
                        return false;
                    }
                    const size_t before = m_nodes.size();
                    const size_t added = addChild(index, std::move(child));
                    if (added != before)
                        continue; // a name that differs only in case
                    m_nextLsn += static_cast<uint32_t>(sectors);
                    if (m_nodes[added].entry.directory)
                        subdirectories.push_back(added);
                    else
                        m_byLsn.emplace(m_nodes[added].entry.lsn, added);
                }
                for (size_t sub : subdirectories)
                {
                    if (!scan(sub, depth + 1, error))
                        return false;
                }
                return true;
            }

            std::map<uint32_t, size_t> m_byLsn; // files only
            uint32_t m_nextLsn = 16;
        };
    }

    std::vector<std::string> splitPath(std::string_view path)
    {
        if (auto colon = path.find(':'); colon != std::string_view::npos)
            path.remove_prefix(colon + 1);
        std::vector<std::string> parts;
        std::string current;
        auto flush = [&]()
        {
            if (!current.empty() && current != ".")
                parts.push_back(current);
            current.clear();
        };
        for (char c : path)
        {
            if (c == '\\' || c == '/')
                flush();
            else
                current.push_back(c);
        }
        flush();
        if (!parts.empty())
        {
            std::string &last = parts.back();
            if (auto semicolon = last.find(';'); semicolon != std::string::npos)
                last.resize(semicolon);
            if (last.empty())
                parts.pop_back();
        }
        return parts;
    }

    bool isDiscPath(std::string_view path)
    {
        const std::string head = upper(path.substr(0, 7));
        return head.rfind("CDROM0:", 0) == 0 || head.rfind("CDROM:", 0) == 0;
    }

    std::unique_ptr<Disc> openIso(const std::filesystem::path &image, std::string *error)
    {
        auto disc = std::make_unique<IsoDisc>(image);
        if (!disc->open(error))
            return nullptr;
        return disc;
    }

    std::unique_ptr<Disc> openFolder(const std::filesystem::path &root, std::string *error)
    {
        auto disc = std::make_unique<FolderDisc>(root);
        if (!disc->open(error))
            return nullptr;
        return disc;
    }

    std::unique_ptr<Disc> mount(const std::filesystem::path &path, std::string *error)
    {
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec))
            return openFolder(path, error);
        return openIso(path, error);
    }

    std::optional<std::vector<uint8_t>> readFile(const Disc &disc, std::string_view path)
    {
        const auto entry = disc.find(path);
        if (!entry || entry->directory)
            return std::nullopt;
        std::vector<uint8_t> data(static_cast<size_t>(entry->size));
        if (disc.read(*entry, 0, data.data(), data.size()) != static_cast<int64_t>(data.size()))
            return std::nullopt;
        return data;
    }

    std::string bootPath(const Disc &disc)
    {
        const auto cnf = readFile(disc, "SYSTEM.CNF");
        if (!cnf)
            return {};
        const std::string text(cnf->begin(), cnf->end());
        size_t pos = 0;
        while (pos < text.size())
        {
            size_t end = text.find_first_of("\r\n", pos);
            if (end == std::string::npos)
                end = text.size();
            std::string_view line(text.data() + pos, end - pos);
            pos = end + 1;
            const size_t eq = line.find('=');
            if (eq == std::string_view::npos)
                continue;
            std::string key = upper(line.substr(0, eq));
            key.erase(std::remove_if(key.begin(), key.end(), [](unsigned char c) { return std::isspace(c); }), key.end());
            if (key != "BOOT2")
                continue;
            std::string_view value = line.substr(eq + 1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
                value.remove_prefix(1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
                value.remove_suffix(1);
            return std::string(value);
        }
        return {};
    }
}
