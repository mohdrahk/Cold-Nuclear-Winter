// C++ port of tools/netgame/link_netgame.py. The Python file documents the loader behaviour this
// mirrors (snDllLoaded at 0x003d42e0 in the retail ELF); the steps, their order and every byte
// written follow it exactly, so the two produce the same linked ELF.

#include "netgame_link.h"

#include "game_stamp.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>
#include <utility>

namespace cw::host
{
    namespace
    {
        constexpr int kR32 = 2;
        constexpr int kR26 = 4;
        constexpr int kHi16 = 5;
        constexpr int kLo16 = 6;

        constexpr int kSymImport = 1;
        constexpr int kSymGlobal = 2;
        constexpr int kSymWeak = 3;
        constexpr int kSymAbsolute = 4;

        constexpr uint32_t kHeaderPointerFields[] = {0x04, 0x0C, 0x14, 0x18, 0x1C, 0x20, 0x34, 0x38};
        constexpr uint32_t kEndLiterals[][2] = {{0x001001d0u, 0x001001d8u}};
        constexpr uint32_t kEndDataWords[] = {0x00692a2cu};
        constexpr int kKey[13] = {24, 45, 34, 45, 48, 69, 31, 19, 76, 19, 40, 27, 41};

        struct Fail : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        std::string format(const char *fmt, ...)
        {
            char buffer[1024];
            va_list args;
            va_start(args, fmt);
            std::vsnprintf(buffer, sizeof buffer, fmt, args);
            va_end(args);
            return buffer;
        }

        // Bounds-checked little-endian access, as struct.unpack_from raises past the end.
        uint32_t le32(const std::vector<uint8_t> &data, uint64_t offset)
        {
            if (offset + 4 > data.size())
                throw Fail(format("read past the end at %#llx", static_cast<unsigned long long>(offset)));
            return static_cast<uint32_t>(data[offset]) | (static_cast<uint32_t>(data[offset + 1]) << 8) |
                   (static_cast<uint32_t>(data[offset + 2]) << 16) | (static_cast<uint32_t>(data[offset + 3]) << 24);
        }

        uint16_t le16(const std::vector<uint8_t> &data, uint64_t offset)
        {
            if (offset + 2 > data.size())
                throw Fail(format("read past the end at %#llx", static_cast<unsigned long long>(offset)));
            return static_cast<uint16_t>(data[offset] | (data[offset + 1] << 8));
        }

        void put32(std::vector<uint8_t> &data, uint64_t offset, uint32_t value)
        {
            if (offset + 4 > data.size())
                throw Fail(format("write past the end at %#llx", static_cast<unsigned long long>(offset)));
            for (int i = 0; i < 4; ++i)
                data[offset + i] = static_cast<uint8_t>(value >> (8 * i));
        }

        void put16(std::vector<uint8_t> &data, uint64_t offset, uint16_t value)
        {
            if (offset + 2 > data.size())
                throw Fail(format("write past the end at %#llx", static_cast<unsigned long long>(offset)));
            data[offset] = static_cast<uint8_t>(value);
            data[offset + 1] = static_cast<uint8_t>(value >> 8);
        }

        void append32(std::vector<uint8_t> &data, uint32_t value)
        {
            for (int i = 0; i < 4; ++i)
                data.push_back(static_cast<uint8_t>(value >> (8 * i)));
        }

        int64_t s16(uint32_t x) { return (x & 0x8000) ? static_cast<int64_t>(x) - 0x10000 : x; }

        // The SNR2 name cipher (tools/snr2/decode_snr2.py), with Python's non-negative modulo.
        std::string decodeName(const std::vector<uint8_t> &enc)
        {
            std::string out;
            for (size_t i = 0; i < enc.size(); ++i)
            {
                int v = (static_cast<int>(enc[i]) - 0x21 + kKey[i % 13]) % 94;
                if (v < 0)
                    v += 94;
                out.push_back(static_cast<char>(0x21 + v));
            }
            return out;
        }

        struct Symbol
        {
            uint32_t index;
            uint32_t value;
            int type;
            uint16_t hash;
            std::string name;
        };

        struct Reloc
        {
            uint32_t site;
            uint32_t symbol;
            int reloc;
            uint32_t addend;
        };

        struct Snr2
        {
            std::vector<Symbol> symbols;
            std::vector<Reloc> relocs;
        };

        Snr2 parseSnr2(const std::vector<uint8_t> &data, uint32_t base)
        {
            if (data.size() < 4 || std::memcmp(data.data(), "SNR2", 4) != 0)
                throw Fail("bad SNR2 magic");
            const uint32_t relPtr = le32(data, 4), relCount = le32(data, 8);
            const uint32_t symPtr = le32(data, 12), symCount = le32(data, 16);
            Snr2 table;
            for (uint32_t i = 0; i < symCount; ++i)
            {
                const uint64_t at = static_cast<uint64_t>(symPtr - base) + 12ull * i;
                const uint32_t namePtr = le32(data, at), value = le32(data, at + 4), info = le32(data, at + 8);
                const uint64_t start = static_cast<uint32_t>(namePtr - base);
                uint64_t end = start;
                while (end < data.size() && data[end] != 0)
                    ++end;
                if (end >= data.size())
                    throw Fail("SNR2 name without a terminator");
                const std::vector<uint8_t> enc(data.begin() + static_cast<ptrdiff_t>(start),
                                               data.begin() + static_cast<ptrdiff_t>(end));
                table.symbols.push_back({i, value, static_cast<int>((info >> 16) & 0xFF),
                                         static_cast<uint16_t>(info & 0xFFFF), decodeName(enc)});
            }
            for (uint32_t i = 0; i < relCount; ++i)
            {
                const uint64_t at = static_cast<uint64_t>(relPtr - base) + 12ull * i;
                const uint32_t site = le32(data, at), info = le32(data, at + 4), addend = le32(data, at + 8);
                table.relocs.push_back({site, info >> 8, static_cast<int>(info & 0xFF), addend});
            }
            return table;
        }

        struct StreamReloc
        {
            uint64_t site;
            int type;
            uint64_t value;
        };

        // decode_byte_stream: the module's compact relocation stream at header +0x34.
        std::vector<StreamReloc> decodeByteStream(const std::vector<uint8_t> &data, uint64_t base)
        {
            const auto byteAt = [&](uint64_t pos)
            {
                if (pos >= data.size())
                    throw Fail("relocation stream runs past the module");
                return data[pos];
            };
            uint64_t pos = le32(data, 0x34);
            std::vector<StreamReloc> out;
            uint64_t site = 0;
            for (;;)
            {
                const uint8_t b = byteAt(pos++);
                const int typ = b & 3;
                const uint32_t delta = b & 0xFC;
                if (delta)
                    site += delta;
                else
                {
                    const uint32_t w = le32(data, pos);
                    pos += 4;
                    if (w == 0)
                        break;
                    site = base + w;
                }
                if (typ == 0)
                    out.push_back({site, kLo16, base + le16(data, site - base)});
                else if (typ == 1)
                {
                    // The sub-stream uses its own cursor; the main cursor stays where it was.
                    uint64_t acc = static_cast<uint64_t>(le16(data, site - base)) << 16;
                    uint64_t subSite = site;
                    uint64_t subPos = pos;
                    for (;;)
                    {
                        const uint8_t sb = byteAt(subPos++);
                        const int st = sb & 3;
                        const uint32_t sd = sb & 0xFC;
                        if (sd)
                            subSite += sd;
                        else
                        {
                            const uint32_t sw = le32(data, subPos);
                            subPos += 4;
                            if (sw == 0)
                                throw Fail(format("HI16 sub-stream word 0 at file offset %#llx",
                                                  static_cast<unsigned long long>(subPos)));
                            subSite = base + sw;
                        }
                        if (st != 0)
                            continue;
                        acc = static_cast<uint64_t>(static_cast<int64_t>(acc) + s16(le16(data, subSite - base))) &
                              0xFFFFFFFFull;
                        out.push_back({site, kHi16, base + acc});
                        break;
                    }
                }
                else if (typ == 2)
                    out.push_back({site, kR26, base + (static_cast<uint64_t>(le32(data, site - base) & 0x3FFFFFF) << 2)});
                else
                    out.push_back({site, kR32, base + le32(data, site - base)});
            }
            return out;
        }

        // apply_reloc: true if patched, false for a `break` placeholder the loader skips.
        bool applyReloc(std::vector<uint8_t> &blob, uint64_t offset, int type, uint64_t value)
        {
            const uint32_t word = le32(blob, offset);
            if (type == kR32)
            {
                put32(blob, offset, static_cast<uint32_t>(value));
                return true;
            }
            if ((word & 0xFC00003Fu) == 0xD)
                return false;
            uint32_t next;
            if (type == kR26)
                next = (word & 0xFC000000u) | static_cast<uint32_t>((value >> 2) & 0x3FFFFFF);
            else if (type == kHi16)
                next = (word & 0xFFFF0000u) | static_cast<uint32_t>(((value + 0x8000) >> 16) & 0xFFFF);
            else if (type == kLo16)
                next = (word & 0xFFFF0000u) | static_cast<uint32_t>(value & 0xFFFF);
            else
                return false;
            put32(blob, offset, next);
            return true;
        }

        struct Section
        {
            uint32_t w[10];
        };

        struct Elf
        {
            std::vector<uint8_t> data;
            uint32_t shoff = 0, phoff = 0;
            uint16_t shentsize = 0, shnum = 0, shstrndx = 0, phentsize = 0, phnum = 0;
            std::vector<Section> sections;
            uint32_t shstrOff = 0, shstrSize = 0;

            explicit Elf(const std::vector<uint8_t> &bytes) : data(bytes)
            {
                if (data.size() < 0x34 || std::memcmp(data.data(), "\x7f" "ELF", 4) != 0 || data[4] != 1 ||
                    data[5] != 1)
                    throw Fail("expected a 32-bit little-endian ELF");
                shoff = le32(data, 0x20);
                shentsize = le16(data, 0x2E);
                shnum = le16(data, 0x30);
                shstrndx = le16(data, 0x32);
                phoff = le32(data, 0x1C);
                phentsize = le16(data, 0x2A);
                phnum = le16(data, 0x2C);
                for (uint32_t i = 0; i < shnum; ++i)
                {
                    Section s{};
                    for (int k = 0; k < 10; ++k)
                        s.w[k] = le32(data, static_cast<uint64_t>(shoff) + i * shentsize + 4 * k);
                    sections.push_back(s);
                }
                if (shstrndx >= sections.size())
                    throw Fail("bad section-name table index");
                shstrOff = sections[shstrndx].w[4];
                shstrSize = sections[shstrndx].w[5];
            }

            bool offsetOf(uint32_t va, uint64_t &offset) const
            {
                for (const Section &s : sections)
                {
                    const uint64_t addr = s.w[3], off = s.w[4], size = s.w[5];
                    if (addr && s.w[1] != 8 && addr <= va && va < addr + size)
                    {
                        offset = off + (va - addr);
                        return true;
                    }
                }
                return false;
            }

            uint32_t loadedEnd() const
            {
                uint64_t end = 0;
                for (uint32_t i = 0; i < phnum; ++i)
                {
                    const uint64_t at = static_cast<uint64_t>(phoff) + i * phentsize;
                    if (le32(data, at) == 1)
                        end = std::max<uint64_t>(end, static_cast<uint64_t>(le32(data, at + 8)) + le32(data, at + 20));
                }
                return static_cast<uint32_t>(end);
            }
        };

        // read_sections from decode_snr2.py: name -> (addr, offset, size); a later name wins.
        bool findSection(const std::vector<uint8_t> &elf, const std::string &wanted, uint32_t &addr, uint32_t &off,
                         uint32_t &size)
        {
            const uint32_t shoff = le32(elf, 0x20);
            const uint16_t shentsize = le16(elf, 0x2E), shnum = le16(elf, 0x30), shstrndx = le16(elf, 0x32);
            const uint32_t strtab = le32(elf, static_cast<uint64_t>(shoff) + shstrndx * shentsize + 16);
            bool found = false;
            for (uint32_t i = 0; i < shnum; ++i)
            {
                const uint64_t at = static_cast<uint64_t>(shoff) + i * shentsize;
                uint64_t name = static_cast<uint64_t>(strtab) + le32(elf, at);
                std::string text;
                while (name < elf.size() && elf[name] != 0)
                    text.push_back(static_cast<char>(elf[name++]));
                if (name >= elf.size())
                    throw Fail("section name without a terminator");
                if (text == wanted)
                {
                    addr = le32(elf, at + 12);
                    off = le32(elf, at + 16);
                    size = le32(elf, at + 20);
                    found = true;
                }
            }
            return found;
        }

        std::pair<uint32_t, uint32_t> loadImm(uint32_t value)
        {
            int64_t hi, lo;
            if (value & 0x8000)
            {
                hi = (value >> 16) + 1;
                lo = static_cast<int64_t>(value & 0xffff) - 0x10000;
            }
            else
            {
                hi = value >> 16;
                lo = value & 0xffff;
            }
            return {static_cast<uint32_t>(hi & 0xffff), static_cast<uint32_t>(lo & 0xffff)};
        }

        void patchHeapBottom(Elf &image, uint32_t oldEnd, uint32_t newEnd, std::string &log)
        {
            for (const auto &pair : kEndLiterals)
            {
                uint64_t luiOff = 0, addiuOff = 0;
                if (!image.offsetOf(pair[0], luiOff) || !image.offsetOf(pair[1], addiuOff))
                    throw Fail(format("cannot locate the _end literal at 0x%08x / 0x%08x", pair[0], pair[1]));
                const uint32_t lui = le32(image.data, luiOff), addiu = le32(image.data, addiuOff);
                if ((lui >> 26) != 0x0F || (addiu >> 26) != 0x09)
                    throw Fail(format("the _end literal at 0x%08x is not lui/addiu", pair[0]));
                const uint32_t rt = (lui >> 16) & 31;
                if (((addiu >> 21) & 31) != rt || ((addiu >> 16) & 31) != rt)
                    throw Fail(format("the _end literal at 0x%08x has mismatched registers", pair[0]));
                const uint32_t current =
                    static_cast<uint32_t>((static_cast<int64_t>(lui & 0xffff) << 16) + s16(addiu & 0xffff));
                if (current != oldEnd)
                    throw Fail(format("the _end literal at 0x%08x builds 0x%08x, expected 0x%08x", pair[0], current,
                                      oldEnd));
                const auto [hi, lo] = loadImm(newEnd);
                put32(image.data, luiOff, (0x0Fu << 26) | (rt << 16) | hi);
                put32(image.data, addiuOff, (0x09u << 26) | (rt << 21) | (rt << 16) | lo);
                log += format("heap bottom: _end at 0x%08x/0x%08x 0x%08x -> 0x%08x\n", pair[0], pair[1], current, newEnd);
            }
            for (const uint32_t addr : kEndDataWords)
            {
                uint64_t off = 0;
                const bool found = image.offsetOf(addr, off);
                const uint32_t current = found ? le32(image.data, off) : 0;
                if (!found || current != oldEnd)
                    throw Fail(found ? format("the sbrk break at 0x%08x holds 0x%08x, expected 0x%08x", addr, current, oldEnd)
                                     : format("the sbrk break at 0x%08x holds nothing, expected 0x%08x", addr, oldEnd));
                put32(image.data, off, newEnd);
                log += format("heap bottom: _end at 0x%08x/0x%08x 0x%08x -> 0x%08x\n", addr, addr, current, newEnd);
            }
        }

        std::vector<uint8_t> buildOutput(const Elf &main, const std::vector<uint8_t> &module, uint32_t base,
                                         uint32_t moduleSize)
        {
            if (main.shentsize != 40 || main.phentsize != 32)
                throw Fail("unexpected ELF header entry sizes");
            const uint64_t tailStart = static_cast<uint64_t>(main.shstrOff) + main.shstrSize;
            if (tailStart > main.data.size())
                throw Fail("section-name table past the end of the ELF");
            std::vector<uint8_t> out(main.data.begin(), main.data.begin() + static_cast<ptrdiff_t>(tailStart));
            static const char kName[] = ".netgame";
            out.insert(out.end(), kName, kName + sizeof kName); // with its terminator
            const uint32_t newShstrSize = main.shstrSize + static_cast<uint32_t>(sizeof kName);
            while (out.size() % 4)
                out.push_back(0);
            const uint32_t newShoff = static_cast<uint32_t>(out.size());

            std::vector<Section> entries = main.sections;
            entries[main.shstrndx].w[5] = newShstrSize;
            entries.push_back(Section{{main.shstrSize, 1, 0x7, base, 0, moduleSize, 0, 0, 0x80, 0}});
            for (const Section &e : entries)
                for (uint32_t v : e.w)
                    append32(out, v);

            while (out.size() % 0x80)
                out.push_back(0);
            const uint32_t moduleOff = static_cast<uint32_t>(out.size());
            out.insert(out.end(), module.begin(), module.end());

            const uint64_t ph = static_cast<uint64_t>(main.phoff) + main.phentsize;
            const uint32_t segment[8] = {1, moduleOff, base, base, moduleSize, moduleSize, 0x7, 0x80};
            for (int i = 0; i < 8; ++i)
                put32(out, ph + 4 * i, segment[i]);

            put32(out, 0x20, newShoff);
            put16(out, 0x30, static_cast<uint16_t>(main.shnum + 1));
            put16(out, 0x2C, static_cast<uint16_t>(main.phnum + 1));
            put32(out, static_cast<uint64_t>(newShoff) + static_cast<uint64_t>(main.shnum) * main.shentsize + 16,
                  moduleOff);
            return out;
        }

        using Key = std::pair<uint16_t, std::string>;
    }

    NetgameLinkResult linkNetgame(const std::vector<uint8_t> &elfBytes, const std::vector<uint8_t> &rel, uint32_t base)
    {
        NetgameLinkResult result;
        try
        {
            if (base & 0xFFFF)
                throw Fail("the module base must be 64 KB aligned (low 16 bits zero)");
            const std::string actual = sha256Hex(rel.data(), rel.size());
            if (actual != kNetgameRelSha256)
                throw Fail(format("NETGAME.REL has SHA-256 %s, expected %s (USA disc)", actual.c_str(),
                                  kNetgameRelSha256));

            uint32_t sndAddr = 0, sndOff = 0, sndSize = 0;
            if (elfBytes.size() < 0x34 || std::memcmp(elfBytes.data(), "\x7f" "ELF", 4) != 0 || elfBytes[4] != 1 ||
                elfBytes[5] != 1)
                throw Fail("expected a 32-bit little-endian ELF");
            if (!findSection(elfBytes, ".sndata", sndAddr, sndOff, sndSize))
                throw Fail("main ELF has no .sndata section");
            if (static_cast<uint64_t>(sndOff) + sndSize > elfBytes.size())
                throw Fail(".sndata runs past the end of the ELF");
            const std::vector<uint8_t> sndata(elfBytes.begin() + sndOff, elfBytes.begin() + sndOff + sndSize);
            const Snr2 mainSnr2 = parseSnr2(sndata, sndAddr);

            const Snr2 module = parseSnr2(rel, 0);
            const uint32_t moduleSize = le32(rel, 0x2C);
            if (moduleSize != rel.size())
                throw Fail(format("module size field %#x != file size %#zx; bss handling not implemented", moduleSize,
                                  rel.size()));

            // resolve_module
            std::map<Key, uint32_t> mainExports;
            for (const Symbol &s : mainSnr2.symbols)
                if (s.type == kSymGlobal || s.type == kSymWeak || s.type == kSymAbsolute)
                    mainExports[{s.hash, s.name}] = s.value;
            std::vector<uint64_t> values(module.symbols.size(), 0);
            std::vector<std::string> stubbed, unresolved;
            for (const Symbol &s : module.symbols)
            {
                if (s.type == kSymImport)
                {
                    if (s.name.rfind("DNAS__", 0) == 0)
                    {
                        values[s.index] = 0;
                        stubbed.push_back(s.name);
                    }
                    else
                    {
                        const auto it = mainExports.find({s.hash, s.name});
                        if (it == mainExports.end())
                        {
                            values[s.index] = 0;
                            unresolved.push_back(s.name);
                        }
                        else
                            values[s.index] = it->second;
                    }
                }
                else if (s.type == kSymAbsolute)
                    values[s.index] = s.value;
                else
                    values[s.index] = (static_cast<uint64_t>(s.value) + base) & 0xFFFFFFFFull;
            }
            if (!unresolved.empty())
            {
                for (const std::string &name : unresolved)
                    result.log += "unresolved import: " + name + "\n";
                throw Fail(format("failed: %zu unresolved imports", unresolved.size()));
            }

            std::map<Key, uint64_t> moduleExports;
            for (const Symbol &s : module.symbols)
                if (s.type == kSymGlobal || s.type == kSymWeak)
                    moduleExports[{s.hash, s.name}] = values[s.index];

            std::vector<uint8_t> moduleImage = rel;
            for (const uint32_t field : kHeaderPointerFields)
            {
                const uint32_t v = le32(moduleImage, field);
                if (v)
                    put32(moduleImage, field, v + base);
            }

            std::map<int, int> counts = {{kR32, 0}, {kR26, 0}, {kHi16, 0}, {kLo16, 0}};
            int skipped = 0;
            for (const Reloc &r : module.relocs)
            {
                if (r.symbol >= values.size())
                    throw Fail("module relocation references a missing symbol");
                const uint64_t value = (values[r.symbol] + r.addend) & 0xFFFFFFFFull;
                if (applyReloc(moduleImage, r.site, r.reloc, value))
                    ++counts[r.reloc];
                else
                    ++skipped;
            }
            const std::vector<StreamReloc> stream = decodeByteStream(rel, base);
            for (const StreamReloc &r : stream)
            {
                if (applyReloc(moduleImage, r.site - base, r.type, r.value))
                    ++counts[r.type];
                else
                    ++skipped;
            }

            Elf mainImage(elfBytes);
            size_t patched = 0;
            std::vector<std::string> mainUnresolved;
            for (const Reloc &r : mainSnr2.relocs)
            {
                if (r.symbol >= mainSnr2.symbols.size())
                    throw Fail("main ELF relocation references a missing symbol");
                const Symbol &sym = mainSnr2.symbols[r.symbol];
                if (sym.type != kSymImport)
                    throw Fail(format("main ELF relocation %u references symbol %u (type %d), expected import", r.symbol,
                                      sym.index, sym.type));
                const auto it = moduleExports.find({sym.hash, sym.name});
                if (it == moduleExports.end())
                {
                    mainUnresolved.push_back(sym.name);
                    continue;
                }
                uint64_t off = 0;
                if (!mainImage.offsetOf(r.site, off))
                    throw Fail(format("main ELF relocation site 0x%08x is not in a loaded section", r.site));
                applyReloc(mainImage.data, off, r.reloc, it->second);
                ++patched;
            }
            if (!mainUnresolved.empty())
            {
                for (const std::string &name : mainUnresolved)
                    result.log += "main ELF site unresolved against module: " + name + "\n";
                throw Fail(format("failed: %zu main-ELF sites unresolved", mainUnresolved.size()));
            }

            const uint32_t oldEnd = mainImage.loadedEnd();
            const uint32_t newEnd = static_cast<uint32_t>((static_cast<uint64_t>(base) + moduleSize + 0x7F) & ~0x7Full);
            patchHeapBottom(mainImage, oldEnd, newEnd, result.log);

            result.elf = buildOutput(mainImage, moduleImage, base, moduleSize);

            int total = 0;
            for (const auto &[type, count] : counts)
                total += count;
            size_t imports = 0;
            for (const Symbol &s : module.symbols)
                imports += s.type == kSymImport;
            result.log += format("main ELF: %zu symbols, %zu relocation sites\n", mainSnr2.symbols.size(),
                                 mainSnr2.relocs.size());
            result.log += format("module: %zu symbols, %zu table relocations, %zu stream relocations\n",
                                 module.symbols.size(), module.relocs.size(), stream.size());
            result.log += format("imports resolved: %zu\n", imports - stubbed.size());
            std::string stubs;
            for (size_t i = 0; i < stubbed.size(); ++i)
                stubs += (i ? ", " : ": ") + stubbed[i];
            result.log += format("imports stubbed (DNAS.REL out of scope): %zu%s\n", stubbed.size(), stubs.c_str());
            result.log += "imports unresolved: 0\n";
            result.log += format("module relocations applied: R_MIPS_32=%d, R_MIPS_26=%d, R_MIPS_HI16=%d, "
                                 "R_MIPS_LO16=%d (total %d)\n",
                                 counts[kR32], counts[kR26], counts[kHi16], counts[kLo16], total);
            if (skipped)
                result.log += format("module relocation sites skipped (break placeholder): %d\n", skipped);
            result.log += format("main ELF sites patched: %zu/%zu\n", patched, mainSnr2.relocs.size());
            result.log += format("constructors: init=0x%08x fini=0x%08x\n", base + le32(rel, 0x18),
                                 base + le32(rel, 0x1C));
            result.ok = true;
        }
        catch (const std::exception &e)
        {
            result.ok = false;
            result.elf.clear();
            result.error = e.what();
        }
        return result;
    }
}
