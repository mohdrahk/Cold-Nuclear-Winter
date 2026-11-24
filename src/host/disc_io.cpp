// cdrom0: file I/O on the disc layer.
//
// The game opens disc files on the EE through libkernl's sceOpen family
// (bound to the runtime's file system in config/coldwinter.toml) and loads
// IOP modules with sceSifLoadModule("cdrom0:\MODULES\X.IRX"). The runtime
// resolves both against a host folder only, so a mounted ISO would be
// invisible. These replacements serve cdrom0: paths from the disc layer
// (ISO or folder alike) and hand everything else to the original entry.
//
// The module search, stop and unload calls are served here too. Their
// libkernl code waits in _lf_bind for the IOP LOADFILE RPC server, which the
// runtime does not provide, so they would spin forever. They answer from the
// modules loaded above instead.

#include "disc_io.h"
#include "movies.h"
#include "recorder.h"
#include "scene_capture.h"
#include "rwa.h"

#include "ps2_runtime.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace cw::host
{
    namespace
    {
        // libkernl entry points (config/coldwinter.toml, "stubs").
        // Where a module image sits in EE memory while the runtime copies it to
        // the IOP: a moment, on the game thread. EE kernel space, above the
        // syscall table mirror (0x00011f80) and below the runtime's own RAM
        // (0x00080000). The runtime's heap is only 48 KB in this layout, and
        // MCMAN.IRX alone is 96 KB.
        constexpr uint32_t kModuleScratch = 0x00020000u;
        constexpr uint32_t kModuleScratchSize = 0x00060000u;
        constexpr uint32_t kSceOpen = 0x00534b98u;
        constexpr uint32_t kSceClose = 0x00534e28u;
        constexpr uint32_t kSceLseek = 0x00534fa0u;
        constexpr uint32_t kSceRead = 0x005351e0u;
        constexpr uint32_t kSceSifLoadModule = 0x00536548u;
        constexpr uint32_t kSceSifLoadModuleBuffer = 0x00536520u;
        constexpr uint32_t kSceSifStopModule = 0x00536158u;
        constexpr uint32_t kSceSifUnloadModule = 0x00536360u;
        constexpr uint32_t kSceSifSearchModuleByName = 0x005363f0u;
        constexpr uint32_t kSceSifSearchModuleByAddress = 0x00536490u;

        // Disc descriptors are numbered from here, well above the runtime's.
        constexpr int32_t kFirstDescriptor = 0x4000;
        constexpr int32_t kEnoent = -2;
        constexpr int32_t kEbadf = -9;
        constexpr int32_t kEinval = -22;
        constexpr int32_t kUnknownModule = -202;  // KE_UNKNOWN_MODULE

        struct OpenFile
        {
            disc::Entry entry;
            uint64_t position = 0;
        };

        struct State
        {
            const disc::Disc *disc = nullptr;
            DiscIoOptions options;
            PS2Runtime::RecompiledFunction open = nullptr, close = nullptr, lseek = nullptr, read = nullptr,
                                           loadModule = nullptr;
            std::mutex mutex;
            std::map<int32_t, OpenFile> files;
            int32_t next = kFirstDescriptor;
            std::map<int32_t, std::string> modules;  // IOP module id to the name in its .iopmod
        };

        State g_state;

        std::string guestString(const uint8_t *rdram, uint32_t address, size_t max = 512)
        {
            std::string s;
            for (size_t i = 0; i < max; ++i)
            {
                const uint8_t *p = getConstMemPtr(rdram, address + static_cast<uint32_t>(i));
                if (!p || *p == 0)
                    break;
                s.push_back(static_cast<char>(*p));
            }
            return s;
        }

        void returnToCaller(R5900Context *ctx) { ctx->pc = getRegU32(ctx, 31); }

        bool sameIgnoringCase(const std::string &a, const std::string &b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                    return false;
            return true;
        }

        // The module name from an IRX's .iopmod section (ELF section type
        // 0x70000080, name at offset 26), or the file name without its
        // extension if there is none.
        std::string irxName(const std::vector<uint8_t> &irx, const std::string &path)
        {
            auto u16 = [&](size_t at) { return at + 2 <= irx.size() ? uint32_t(irx[at] | irx[at + 1] << 8) : 0u; };
            auto u32 = [&](size_t at) { return at + 4 <= irx.size() ? u16(at) | u16(at + 2) << 16 : 0u; };
            if (irx.size() >= 0x34 && std::memcmp(irx.data(), "\x7f" "ELF", 4) == 0)
            {
                const uint32_t shoff = u32(0x20), shentsize = u16(0x2e), shnum = u16(0x30);
                for (uint32_t i = 0; i < shnum && shentsize >= 0x28; ++i)
                {
                    const size_t sh = size_t(shoff) + size_t(i) * shentsize;
                    if (u32(sh + 4) != 0x70000080u)
                        continue;
                    std::string name;
                    for (size_t at = size_t(u32(sh + 16)) + 26; at < irx.size() && irx[at]; ++at)
                        name.push_back(static_cast<char>(irx[at]));
                    if (!name.empty())
                        return name;
                }
            }
            std::string base = path.substr(path.find_last_of("\\/:") + 1);
            base = base.substr(0, base.find_first_of(".;"));
            return base;
        }

        void miss(PS2Runtime *runtime, const char *what, const std::string &path)
        {
            std::fprintf(stderr, "[disc] %s: %s not on the disc (%s)\n", what, path.c_str(),
                         g_state.disc->source().string().c_str());
            if (g_state.options.stopOnMiss && runtime)
            {
                std::fprintf(stderr, "[disc] stopping at the first missing disc file\n");
                runtime->requestStop();
            }
        }

        void discOpen(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const std::string path = guestString(rdram, getRegU32(ctx, 4));
            if (!disc::isDiscPath(path))
            {
                g_state.open(rdram, ctx, runtime);
                return;
            }
            returnToCaller(ctx);
            noteLevelOpen(path);
            noteSceneFile(path);
            // V0 record: level files (a .DFF directly in LEVELS\PS2) mark where a run is.
            {
                std::string upper = path;
                for (char &c : upper)
                    c = c == '/' ? '\\' : char(std::toupper(static_cast<unsigned char>(c)));
                const size_t at = upper.find("\\LEVELS\\PS2\\");
                if (at != std::string::npos && upper.find(".DFF") != std::string::npos &&
                    upper.find('\\', at + 12) == std::string::npos)
                    recordEvent("open " + upper.substr(at + 12));
            }
            const auto entry = g_state.disc->find(path);
            if (!entry || entry->directory)
            {
                miss(runtime, "sceOpen", path);
                setReturnS32(ctx, kEnoent);
                return;
            }
            std::lock_guard<std::mutex> lock(g_state.mutex);
            const int32_t fd = g_state.next++;
            g_state.files[fd] = OpenFile{*entry, 0};
            std::fprintf(stderr, "[disc] sceOpen %s -> %d (%llu bytes)\n", path.c_str(), fd,
                         static_cast<unsigned long long>(entry->size));
            setReturnS32(ctx, fd);
        }

        void discClose(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const int32_t fd = static_cast<int32_t>(getRegU32(ctx, 4));
            {
                std::lock_guard<std::mutex> lock(g_state.mutex);
                if (g_state.files.erase(fd))
                {
                    returnToCaller(ctx);
                    setReturnS32(ctx, 0);
                    return;
                }
            }
            g_state.close(rdram, ctx, runtime);
        }

        void discLseek(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const int32_t fd = static_cast<int32_t>(getRegU32(ctx, 4));
            std::unique_lock<std::mutex> lock(g_state.mutex);
            auto it = g_state.files.find(fd);
            if (it == g_state.files.end())
            {
                lock.unlock();
                g_state.lseek(rdram, ctx, runtime);
                return;
            }
            returnToCaller(ctx);
            const int64_t offset = static_cast<int32_t>(getRegU32(ctx, 5));
            const uint32_t whence = getRegU32(ctx, 6);
            int64_t base = 0;
            if (whence == 1)
                base = static_cast<int64_t>(it->second.position);
            else if (whence == 2)
                base = static_cast<int64_t>(it->second.entry.size);
            else if (whence != 0)
            {
                setReturnS32(ctx, kEinval);
                return;
            }
            const int64_t position = base + offset;
            if (position < 0)
            {
                setReturnS32(ctx, kEinval);
                return;
            }
            it->second.position = static_cast<uint64_t>(position);
            setReturnS32(ctx, static_cast<int32_t>(position));
        }

        void discRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const int32_t fd = static_cast<int32_t>(getRegU32(ctx, 4));
            OpenFile file;
            bool ours = false;
            {
                std::lock_guard<std::mutex> lock(g_state.mutex);
                if (auto it = g_state.files.find(fd); it != g_state.files.end())
                {
                    file = it->second;
                    ours = true;
                }
            }
            if (!ours && fd < kFirstDescriptor)
            {
                g_state.read(rdram, ctx, runtime);
                return;
            }
            returnToCaller(ctx);
            if (!ours)
            {
                setReturnS32(ctx, kEbadf);
                return;
            }
            const uint32_t buffer = getRegU32(ctx, 5);
            const uint32_t size = getRegU32(ctx, 6);
            // Guest memory is contiguous within RDRAM, so check both ends.
            uint8_t *dst = getMemPtr(rdram, buffer);
            if (size && (!dst || getMemPtr(rdram, buffer + size - 1) != dst + size - 1))
            {
                setReturnS32(ctx, kEinval);
                return;
            }
            const int64_t got = size ? g_state.disc->read(file.entry, file.position, dst, size) : 0;
            if (got < 0)
            {
                std::fprintf(stderr, "[disc] read failed: fd %d (%s) at %llu\n", fd, file.entry.name.c_str(),
                             static_cast<unsigned long long>(file.position));
                setReturnS32(ctx, -5); // EIO
                return;
            }
            std::lock_guard<std::mutex> lock(g_state.mutex);
            if (auto it = g_state.files.find(fd); it != g_state.files.end())
                it->second.position += static_cast<uint64_t>(got);
            setReturnS32(ctx, static_cast<int32_t>(got));
        }

        void discLoadModule(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const std::string path = guestString(rdram, getRegU32(ctx, 4));
            if (!disc::isDiscPath(path))
            {
                g_state.loadModule(rdram, ctx, runtime);
                return;
            }
            returnToCaller(ctx);
            if (g_state.options.skipRwa && path.find(kRwaModuleFile) != std::string::npos)
            {
                // A module id the IOP never hands out; the game only keeps it.
                constexpr int32_t kRwaStandInId = 0x100;
                {
                    std::lock_guard<std::mutex> lock(g_state.mutex);
                    g_state.modules[kRwaStandInId] = kRwaModuleName;
                }
                std::fprintf(stderr, "[disc] sceSifLoadModule %s -> id %d, not loaded: the host stands in for it\n",
                             path.c_str(), kRwaStandInId);
                setReturnS32(ctx, kRwaStandInId);
                return;
            }
            const auto data = disc::readFile(*g_state.disc, path);
            if (!data || data->empty())
            {
                miss(runtime, "sceSifLoadModule", path);
                setReturnS32(ctx, -1);
                return;
            }
            const uint32_t argumentSize = getRegU32(ctx, 5);
            const uint32_t argumentAddress = getRegU32(ctx, 6);
            const uint8_t *arguments = argumentSize ? getConstMemPtr(rdram, argumentAddress) : nullptr;
            const uint32_t buffer = data->size() <= kModuleScratchSize ? kModuleScratch : 0u;
            uint8_t *dst = buffer ? getMemPtr(rdram, buffer) : nullptr;
            if (!dst)
            {
                std::fprintf(stderr, "[disc] no room in EE memory for %s\n", path.c_str());
                setReturnS32(ctx, -1);
                return;
            }
            std::memcpy(dst, data->data(), data->size());
            const auto loaded = runtime->loadIopModuleBuffer(buffer, arguments, arguments ? argumentSize : 0u);
            const std::string name = irxName(*data, path);
            std::fprintf(stderr, "[disc] sceSifLoadModule %s (%zu bytes, \"%s\") -> id %d, start %d\n", path.c_str(),
                         data->size(), name.c_str(), loaded.moduleId, loaded.startResult);
            if (loaded.handled && loaded.moduleId > 0)
            {
                std::lock_guard<std::mutex> lock(g_state.mutex);
                g_state.modules[loaded.moduleId] = name;
            }
            setReturnS32(ctx, loaded.handled && loaded.moduleId > 0 ? loaded.moduleId : -1);
        }

        // sceSifLoadModuleBuffer(iopAddress, argLength, args). The module is
        // already in IOP memory: the game copies Bink's IOP side (RAD_IOP_SIDE,
        // embedded in .rodata) into a sceSifAllocIopHeap block first. The
        // runtime's handler reads the address as EE memory and fails, which
        // left the EE side of Bink waiting for its IOP module forever. The
        // module is copied out of IOP memory, sized from its ELF headers, and
        // loaded like a disc module.
        void loadModuleBuffer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            returnToCaller(ctx);
            const uint32_t iopAddress = getRegU32(ctx, 4);
            const uint32_t argumentSize = getRegU32(ctx, 5);
            const uint32_t argumentAddress = getRegU32(ctx, 6);
            uint8_t header[0x34] = {};
            if (!runtime->readIopMemory(iopAddress, header, sizeof header) || std::memcmp(header, "\x7f" "ELF", 4) != 0)
            {
                std::fprintf(stderr, "[module] sceSifLoadModuleBuffer 0x%08x: no ELF in IOP memory there\n", iopAddress);
                setReturnS32(ctx, -1);
                return;
            }
            auto u16 = [&](size_t at) { return uint32_t(header[at] | header[at + 1] << 8); };
            auto u32 = [&](size_t at) { return u16(at) | u16(at + 2) << 16; };
            uint32_t size = std::max(u32(0x1c) + u16(0x2a) * u16(0x2c), u32(0x20) + u16(0x2e) * u16(0x30));
            std::vector<uint8_t> headers(size);
            if (!runtime->readIopMemory(iopAddress, headers.data(), size))
            {
                setReturnS32(ctx, -1);
                return;
            }
            for (uint32_t i = 0, ph = u32(0x1c); i < u16(0x2c); ++i, ph += u16(0x2a))
            {
                if (ph + 0x20 > size)
                    break;
                uint32_t offset = 0, length = 0;
                std::memcpy(&offset, headers.data() + ph + 4, 4);
                std::memcpy(&length, headers.data() + ph + 16, 4);
                size = std::max(size, offset + length);
            }
            std::vector<uint8_t> module(size);
            const uint32_t buffer = size <= kModuleScratchSize ? kModuleScratch : 0u;
            uint8_t *dst = buffer ? getMemPtr(rdram, buffer) : nullptr;
            if (!dst || !runtime->readIopMemory(iopAddress, module.data(), size))
            {
                setReturnS32(ctx, -1);
                return;
            }
            std::memcpy(dst, module.data(), size);
            const uint8_t *arguments = argumentSize ? getConstMemPtr(rdram, argumentAddress) : nullptr;
            const auto loaded = runtime->loadIopModuleBuffer(buffer, arguments, arguments ? argumentSize : 0u);
            const std::string name = irxName(module, "iop-buffer");
            std::fprintf(stderr, "[module] sceSifLoadModuleBuffer IOP 0x%08x (%u bytes, \"%s\") -> id %d, start %d\n", iopAddress,
                         size, name.c_str(), loaded.moduleId, loaded.startResult);
            if (loaded.handled && loaded.moduleId > 0)
            {
                std::lock_guard<std::mutex> lock(g_state.mutex);
                g_state.modules[loaded.moduleId] = name;
            }
            setReturnS32(ctx, loaded.handled && loaded.moduleId > 0 ? loaded.moduleId : -1);
        }

        // sceSifSearchModuleByName(name): the id of a loaded module, matched on
        // the name in its .iopmod (exactly, then ignoring case).
        void searchModuleByName(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            (void)runtime;
            returnToCaller(ctx);
            const std::string wanted = guestString(rdram, getRegU32(ctx, 4), 64);
            int32_t id = kUnknownModule;
            {
                std::lock_guard<std::mutex> lock(g_state.mutex);
                for (const auto &[moduleId, name] : g_state.modules)
                    if (name == wanted)
                        id = moduleId;
                if (id == kUnknownModule)
                    for (const auto &[moduleId, name] : g_state.modules)
                        if (sameIgnoringCase(name, wanted))
                            id = moduleId;
            }
            std::fprintf(stderr, "[module] sceSifSearchModuleByName \"%s\" -> %d\n", wanted.c_str(), id);
            setReturnS32(ctx, id);
        }

        // sceSifSearchModuleByAddress(address): IOP addresses of modules are not
        // tracked, so nothing is found.
        void searchModuleByAddress(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            (void)rdram;
            (void)runtime;
            returnToCaller(ctx);
            std::fprintf(stderr, "[module] sceSifSearchModuleByAddress 0x%08x -> %d\n", getRegU32(ctx, 4),
                         kUnknownModule);
            setReturnS32(ctx, kUnknownModule);
        }

        // sceSifStopModule(id, argLength, args, result): stops the module in
        // ps2xIOP and returns its id, with the module's own result in *result.
        void stopModule(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            returnToCaller(ctx);
            const int32_t id = static_cast<int32_t>(getRegU32(ctx, 4));
            const uint32_t resultAddress = getRegU32(ctx, 7);
            bool known = false;
            {
                std::lock_guard<std::mutex> lock(g_state.mutex);
                known = g_state.modules.count(id) != 0;
            }
            int32_t result = 0;
            const bool stopped = known && runtime->stopIopModule(id, &result);
            if (stopped && resultAddress)
                if (uint8_t *p = getMemPtr(rdram, resultAddress))
                    std::memcpy(p, &result, sizeof result);
            std::fprintf(stderr, "[module] sceSifStopModule %d -> %s, result %d\n", id,
                         stopped ? "stopped" : "unknown", result);
            setReturnS32(ctx, stopped ? id : kUnknownModule);
        }

        // sceSifUnloadModule(id): forgets the module and returns its id.
        void unloadModule(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            (void)rdram;
            (void)runtime;
            returnToCaller(ctx);
            const int32_t id = static_cast<int32_t>(getRegU32(ctx, 4));
            bool known = false;
            {
                std::lock_guard<std::mutex> lock(g_state.mutex);
                known = g_state.modules.erase(id) != 0;
            }
            std::fprintf(stderr, "[module] sceSifUnloadModule %d -> %s\n", id, known ? "unloaded" : "unknown");
            setReturnS32(ctx, known ? id : kUnknownModule);
        }
    }

    void installDiscIo(PS2Runtime &runtime, const disc::Disc &disc, const DiscIoOptions &options)
    {
        g_state.disc = &disc;
        g_state.options = options;
        g_state.open = runtime.lookupFunction(kSceOpen);
        g_state.close = runtime.lookupFunction(kSceClose);
        g_state.lseek = runtime.lookupFunction(kSceLseek);
        g_state.read = runtime.lookupFunction(kSceRead);
        g_state.loadModule = runtime.lookupFunction(kSceSifLoadModule);
        runtime.replaceFunction(kSceOpen, discOpen);
        runtime.replaceFunction(kSceClose, discClose);
        runtime.replaceFunction(kSceLseek, discLseek);
        runtime.replaceFunction(kSceRead, discRead);
        runtime.replaceFunction(kSceSifLoadModule, discLoadModule);
        runtime.replaceFunction(kSceSifLoadModuleBuffer, loadModuleBuffer);
        runtime.replaceFunction(kSceSifSearchModuleByName, searchModuleByName);
        runtime.replaceFunction(kSceSifSearchModuleByAddress, searchModuleByAddress);
        runtime.replaceFunction(kSceSifStopModule, stopModule);
        runtime.replaceFunction(kSceSifUnloadModule, unloadModule);
    }
}
