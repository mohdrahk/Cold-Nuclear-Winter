// Disc layer test. Writes a small synthetic ISO9660 image and the same files
// as a folder, then checks that both backends serve them alike. No game data.

#include "disc/disc.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace cw::disc;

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

    struct File
    {
        std::string dir; // "" or "MODULES"
        std::string name;
        std::vector<uint8_t> data;
    };

    std::vector<uint8_t> pattern(size_t size, uint8_t seed)
    {
        std::vector<uint8_t> v(size);
        for (size_t i = 0; i < size; ++i)
            v[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 11));
        return v;
    }

    void put32both(uint8_t *p, uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
        {
            p[i] = static_cast<uint8_t>(v >> (8 * i));
            p[7 - i] = static_cast<uint8_t>(v >> (8 * i));
        }
    }

    // One ISO9660 directory record. Returns its length.
    size_t record(uint8_t *p, uint32_t lsn, uint32_t size, bool dir, const std::string &id)
    {
        const size_t idLen = id.size();
        size_t len = 33 + idLen;
        len += len & 1;
        std::memset(p, 0, len);
        p[0] = static_cast<uint8_t>(len);
        put32both(p + 2, lsn);
        put32both(p + 10, size);
        p[25] = dir ? 0x02 : 0x00;
        p[28] = 1; // volume sequence number
        p[32] = static_cast<uint8_t>(idLen);
        std::memcpy(p + 33, id.data(), idLen);
        return len;
    }

    // Layout: 16 system sectors, PVD (16), terminator (17), root (18),
    // MODULES (19), then file data.
    void writeIso(const fs::path &path, const std::vector<File> &files)
    {
        constexpr uint32_t kRoot = 18, kModules = 19, kFirstData = 20;
        std::vector<uint32_t> lsn(files.size());
        uint32_t next = kFirstData;
        for (size_t i = 0; i < files.size(); ++i)
        {
            lsn[i] = next;
            next += static_cast<uint32_t>((files[i].data.size() + kSectorSize - 1) / kSectorSize);
            next += files[i].data.empty();
        }
        const uint32_t total = next;
        std::vector<uint8_t> image(size_t(total) * kSectorSize, 0);

        auto dirSector = [&](uint32_t self, uint32_t parent, const std::string &dir)
        {
            uint8_t *p = &image[size_t(self) * kSectorSize];
            size_t pos = record(p, self, kSectorSize, true, std::string(1, '\0'));
            pos += record(p + pos, parent, kSectorSize, true, std::string(1, '\1'));
            if (dir.empty())
                pos += record(p + pos, kModules, kSectorSize, true, "MODULES");
            for (size_t i = 0; i < files.size(); ++i)
            {
                if (files[i].dir != dir)
                    continue;
                std::string id = files[i].name;
                if (id.find('.') == std::string::npos)
                    id += '.';
                id += ";1";
                pos += record(p + pos, lsn[i], static_cast<uint32_t>(files[i].data.size()), false, id);
            }
        };

        uint8_t *pvd = &image[16 * kSectorSize];
        pvd[0] = 1;
        std::memcpy(pvd + 1, "CD001", 5);
        pvd[6] = 1;
        std::memset(pvd + 8, ' ', 32);
        std::memset(pvd + 40, ' ', 32);
        std::memcpy(pvd + 40, "CW_TEST", 7);
        put32both(pvd + 80, total);
        record(pvd + 156, kRoot, kSectorSize, true, std::string(1, '\0'));
        uint8_t *term = &image[17 * kSectorSize];
        term[0] = 255;
        std::memcpy(term + 1, "CD001", 5);
        term[6] = 1;
        dirSector(kRoot, kRoot, "");
        dirSector(kModules, kRoot, "MODULES");
        for (size_t i = 0; i < files.size(); ++i)
            std::memcpy(&image[size_t(lsn[i]) * kSectorSize], files[i].data.data(), files[i].data.size());

        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(image.data()), static_cast<std::streamsize>(image.size()));
    }

    void writeFolder(const fs::path &root, const std::vector<File> &files)
    {
        fs::create_directories(root / "MODULES");
        for (const File &f : files)
        {
            // Lower case on purpose: lookups must not depend on case.
            std::string name = f.name;
            if (!f.dir.empty())
                for (char &c : name)
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            std::ofstream out(f.dir.empty() ? root / name : root / f.dir / name, std::ios::binary);
            out.write(reinterpret_cast<const char *>(f.data.data()), static_cast<std::streamsize>(f.data.size()));
        }
    }

    void checkDisc(const Disc &disc, const std::vector<File> &files)
    {
        std::printf("  %s backend: %s, %u sectors\n", disc.kind(), disc.source().string().c_str(), disc.sectorCount());
        for (const File &f : files)
        {
            const std::string path = "cdrom0:\\" + (f.dir.empty() ? "" : f.dir + "\\") + f.name + ";1";
            const auto entry = disc.find(path);
            CHECK(entry.has_value());
            if (!entry)
                continue;
            CHECK(!entry->directory);
            CHECK(entry->size == f.data.size());
            const auto data = readFile(disc, path);
            CHECK(data.has_value() && *data == f.data);

            // Partial read across a sector boundary and a read past the end.
            if (f.data.size() > kSectorSize + 100)
            {
                std::vector<uint8_t> part(200);
                CHECK(disc.read(*entry, kSectorSize - 100, part.data(), part.size()) == 200);
                CHECK(std::memcmp(part.data(), f.data.data() + kSectorSize - 100, 200) == 0);
            }
            uint8_t byte = 0;
            CHECK(disc.read(*entry, f.data.size(), &byte, 1) == 0);

            // The same bytes by sector.
            const uint32_t sectors = static_cast<uint32_t>((f.data.size() + kSectorSize - 1) / kSectorSize);
            if (sectors)
            {
                std::vector<uint8_t> raw(size_t(sectors) * kSectorSize);
                CHECK(disc.readSectors(entry->lsn, sectors, raw.data()));
                CHECK(std::memcmp(raw.data(), f.data.data(), f.data.size()) == 0);
                for (size_t i = f.data.size(); i < raw.size(); ++i)
                    CHECK(raw[i] == 0);
            }
        }

        // Other spellings of the same path.
        CHECK(disc.find("\\MODULES\\RWA.IRX").has_value());
        CHECK(disc.find("modules/rwa.irx").has_value());
        CHECK(disc.find("cdrom:\\MODULES\\\\.\\RWA.IRX;1").has_value());
        const auto modules = disc.find("cdrom0:\\MODULES");
        CHECK(modules && modules->directory);
        CHECK(disc.list("cdrom0:\\MODULES").size() == 2);
        CHECK(!disc.find("cdrom0:\\MODULES\\NETGAME.REL").has_value());
        CHECK(!disc.find("cdrom0:\\SYSTEM.CNF\\X").has_value());
        CHECK(bootPath(disc) == "cdrom0:\\SLUS_000.00;1");

        std::vector<uint8_t> big(kSectorSize);
        CHECK(!disc.readSectors(disc.sectorCount(), 1, big.data()));
        CHECK(disc.readSectors(disc.sectorCount() - 1, 1, big.data()));
    }
}

int main(int argc, char **argv)
{
    const fs::path work = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "cw_test_disc";
    fs::remove_all(work);
    fs::create_directories(work);

    const std::string cnf = "BOOT2 = cdrom0:\\SLUS_000.00;1\r\nVER = 1.00\r\nVMODE = NTSC\r\n";
    const std::vector<File> files = {
        {"", "SYSTEM.CNF", std::vector<uint8_t>(cnf.begin(), cnf.end())},
        {"", "SLUS_000.00", pattern(3 * kSectorSize + 17, 1)},
        {"", "EMPTY", {}},
        {"MODULES", "RWA.IRX", pattern(kSectorSize * 2, 2)},
        {"MODULES", "SIO2MAN.IRX", pattern(5000, 3)},
    };

    writeIso(work / "test.iso", files);
    writeFolder(work / "folder", files);

    std::string error;
    const auto iso = openIso(work / "test.iso", &error);
    CHECK(iso != nullptr);
    if (!iso)
        std::fprintf(stderr, "openIso: %s\n", error.c_str());
    else
        checkDisc(*iso, files);

    const auto folder = mount(work / "folder", &error);
    CHECK(folder != nullptr && std::strcmp(folder->kind(), "folder") == 0);
    if (!folder)
        std::fprintf(stderr, "openFolder: %s\n", error.c_str());
    else
        checkDisc(*folder, files);

    // Not an image, not a folder.
    CHECK(mount(work / "missing.iso", &error) == nullptr);
    {
        std::ofstream junk(work / "junk.iso", std::ios::binary);
        junk << std::string(40000, 'x');
    }
    CHECK(openIso(work / "junk.iso", &error) == nullptr);

    CHECK(isDiscPath("cdrom0:\\A") && isDiscPath("CDROM:A") && !isDiscPath("host0:A") && !isDiscPath("mc0:A"));
    CHECK(splitPath("cdrom0:\\A\\B;1") == (std::vector<std::string>{"A", "B"}));
    CHECK(splitPath("cdrom0:").empty());

    fs::remove_all(work);
    std::printf(g_failures ? "test_disc: %d failures\n" : "test_disc: ok\n", g_failures);
    return g_failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
