// The game's disc (cdrom0:) behind one interface, with two backends: an
// ISO9660 image used in place, and a folder of extracted disc files. See
// docs/LAUNCHER.md ("Game files") and docs/RUNTIME.md ("Disc layer").
//
// Both backends build the whole directory tree when they are opened, so
// lookups never touch the host file system. Names are matched without
// regard to case, as on the PS2, and the ";1" version suffix is optional.
// The folder backend gives every file a sector range of its own (in name
// order), so sector reads by LSN work on both.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cw::disc
{
    constexpr uint32_t kSectorSize = 2048;

    struct Entry
    {
        std::string name; // as on the disc, without the ";1" suffix
        bool directory = false;
        uint64_t size = 0; // bytes
        uint32_t lsn = 0;  // first sector
    };

    class Disc
    {
    public:
        virtual ~Disc() = default;

        // "iso" or "folder".
        [[nodiscard]] virtual const char *kind() const = 0;
        [[nodiscard]] virtual const std::filesystem::path &source() const = 0;

        // path is a PS2 path such as "cdrom0:\MODULES\RWA.IRX;1",
        // "\MODULES\RWA.IRX" or "MODULES/rwa.irx". The empty path is the root.
        [[nodiscard]] virtual std::optional<Entry> find(std::string_view path) const = 0;
        [[nodiscard]] virtual std::vector<Entry> list(std::string_view directory) const = 0;

        // Reads up to size bytes of a file returned by find() from offset.
        // Returns the number of bytes read (0 at or past the end), or -1.
        [[nodiscard]] virtual int64_t read(const Entry &file, uint64_t offset, void *destination, size_t size) const = 0;

        // Reads count 2048-byte sectors from lsn. Fails past the last sector.
        // Sectors that belong to no file read as zeros.
        [[nodiscard]] virtual bool readSectors(uint32_t lsn, uint32_t count, void *destination) const = 0;
        [[nodiscard]] virtual uint32_t sectorCount() const = 0;
    };

    // Splits a PS2 path into its components: drops a "device:" prefix, splits
    // on '\' and '/', drops empty and "." components and a ";N" suffix.
    [[nodiscard]] std::vector<std::string> splitPath(std::string_view path);

    // True for the paths the disc serves: "cdrom0:..." and "cdrom:...".
    [[nodiscard]] bool isDiscPath(std::string_view path);

    [[nodiscard]] std::unique_ptr<Disc> openIso(const std::filesystem::path &image, std::string *error = nullptr);
    [[nodiscard]] std::unique_ptr<Disc> openFolder(const std::filesystem::path &root, std::string *error = nullptr);

    // A directory opens as a folder, anything else as an ISO image.
    [[nodiscard]] std::unique_ptr<Disc> mount(const std::filesystem::path &path, std::string *error = nullptr);

    // Reads a whole file from the disc. Empty optional if it does not exist.
    [[nodiscard]] std::optional<std::vector<uint8_t>> readFile(const Disc &disc, std::string_view path);

    // The boot ELF named by SYSTEM.CNF ("BOOT2 = cdrom0:\SLUS_208.45;1"),
    // as a disc path. Empty if SYSTEM.CNF is missing or has no BOOT2.
    [[nodiscard]] std::string bootPath(const Disc &disc);
}
