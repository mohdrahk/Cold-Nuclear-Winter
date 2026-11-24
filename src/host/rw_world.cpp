#include "rw_world.h"

#include "disc/disc.h"
#include "ps2_runtime.h"
#include "raylib.h"
#include "rlgl.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cw::host
{
    namespace
    {
        // ELF addresses in game/retail/SLUS_208.45 (config/coldwinter_functions.csv).
        constexpr uint32_t kAllAtomic = 0x004534a8u; // world/pipe/p2/sky2/ps2allatomic.c
        constexpr uint32_t kAllSector = 0x004560b8u; // world/pipe/p2/sky2/ps2allsector.c
        constexpr uint32_t kAllIm3d = 0x00454be0u;   // world/pipe/p2/sky2/ps2allim3d.c
        // world/pipe/p2/sky2/native.c: the other half of the sky2 world pipelines.
        constexpr uint32_t kNative[4] = {0x00450a50u, 0x00450e08u, 0x004510d8u, 0x00451498u};
        // The world entry's per-sector path (docs/M6.md): WorldSectorInstance at 0x3da670
        // calls RpWorldSectorRender at 0x3da6a0, which calls the sector's render function.
        constexpr uint32_t kWorldSectorInstance = 0x003da670u;
        constexpr uint32_t kWorldSectorRender = 0x003da6a0u;
        // RpWorldStreamRead returns the world; its callback pointers name the per-frame render
        // entry that the symbol map does not.
        constexpr uint32_t kWorldStreamRead = 0x00442bc8u;
        // RpWorldRender, matched exactly to the SDK 3.5 baworld.obj (rwsdk_match.py): the
        // per-frame world entry the symbol map misses.
        constexpr uint32_t kRpWorldRender = 0x0044e228u;
        // The rest of the frame path, matched to the same SDK library: the camera's world
        // begin callback, the sector iterator, and basector.obj's real RpWorldSectorRender.
        constexpr uint32_t kWorldCameraBegin = 0x004502c0u;
        constexpr uint32_t kForAllSectorsInFrustum = 0x0044f6e8u;
        constexpr uint32_t kRpWorldSectorRenderReal = 0x0044cc80u;
        constexpr uint32_t kSectorCallback = 0x0044e408u;
        constexpr uint32_t kWorldForAllSectors = 0x0044e188u;
        constexpr uint32_t kGameWorldHandler = 0x0053e560u;
        constexpr uint32_t kGetCamera = 0x00106230u;
        constexpr uint32_t kRpClumpRender = 0x00444ac8u;
        constexpr uint32_t kAtomicDefaultRender = 0x004448c0u;
        constexpr uint32_t kSceDmaSend = 0x004f8e70u;
        constexpr uint32_t kSceDmaSendN = 0x004f8ed8u;
        constexpr uint32_t kRwCameraBeginUpdate = 0x00413990u;
        constexpr uint32_t kLoadLevel = 0x001091c0u;
        constexpr uint32_t kLevelName = 0x007219b0u;
        constexpr uint32_t kRwFrameTranslate = 0x00414f88u;
        constexpr uint32_t kRwMatrixTranslate = 0x0040dd28u;
        constexpr uint32_t kRwFrameUpdateObjects = 0x00415638u;
        constexpr uint32_t kRwFrameGetLTM = 0x004155f8u;
        constexpr uint32_t kRwMatrixMultiply = 0x0040dfe8u;
        constexpr uint32_t kProbeAddresses[8] = {kWorldCameraBegin,
                                                 kRpClumpRender,
                                                 kAtomicDefaultRender,
                                                 0x0044f1e0u,
                                                 kRpWorldSectorRenderReal,
                                                 kSectorCallback,
                                                 kWorldForAllSectors,
                                                 kGameWorldHandler};
        constexpr const char *kProbeNames[8] = {"WorldCameraBeginUpdate",
                                                "RpClumpRender",
                                                "AtomicDefaultRenderCallBack",
                                                "RpWorldAddCamera",
                                                "RpWorldSectorRender",
                                                "WorldSectorRenderCallback",
                                                "RpWorldForAllWorldSectors",
                                                "GameWorldHandler"};

        PS2Runtime::RecompiledFunction g_originalAtomic = nullptr;
        PS2Runtime::RecompiledFunction g_originalSector = nullptr;
        PS2Runtime::RecompiledFunction g_originalIm3d = nullptr;
        PS2Runtime::RecompiledFunction g_originalNative[4] = {};
        PS2Runtime::RecompiledFunction g_originalWorldInstance = nullptr;
        PS2Runtime::RecompiledFunction g_originalWorldRender = nullptr;
        PS2Runtime::RecompiledFunction g_originalWorldStream = nullptr;
        PS2Runtime::RecompiledFunction g_originalWorldEntry = nullptr;
        PS2Runtime::RecompiledFunction g_originalProbe[8] = {};
        PS2Runtime::RecompiledFunction g_originalCamera = nullptr;
        PS2Runtime::RecompiledFunction g_originalRwCameraBegin = nullptr;
        PS2Runtime::RecompiledFunction g_originalLoadLevel = nullptr;
        PS2Runtime::RecompiledFunction g_originalFrameTranslate = nullptr;
        PS2Runtime::RecompiledFunction g_originalMatrixTranslate = nullptr;
        PS2Runtime::RecompiledFunction g_originalFrameUpdateObjects = nullptr;
        PS2Runtime::RecompiledFunction g_originalFrameGetLTM = nullptr;
        PS2Runtime::RecompiledFunction g_originalMatrixMultiply = nullptr;
        std::atomic<uint32_t> g_frameWorldLogs{0};
        std::atomic<uint32_t> g_eeMatrixLogs{0};
        std::atomic<uint32_t> g_frameTranslateLogs{0};
        std::atomic<uint32_t> g_matrixTranslateLogs{0};
        // The native room must not draw over the front end or the loading screen. It starts after
        // PRBR has been requested and its first atomic has rendered.
        std::atomic<bool> g_levelLoadSeen{false};
        std::atomic<bool> g_nativeLevelActive{false};
        PS2Runtime::RecompiledFunction g_originalDmaSend = nullptr;
        PS2Runtime::RecompiledFunction g_originalDmaSendN = nullptr;
        std::string g_dmaDumpDir;
        std::atomic<uint64_t> g_probeCount[8];
        std::atomic<uint64_t> g_probeReported[8];

        std::atomic<uint64_t> g_atomics{0};
        std::atomic<uint64_t> g_sectors{0};
        std::atomic<uint64_t> g_im3d{0};
        std::atomic<uint64_t> g_native{0};
        std::atomic<uint64_t> g_worldInstances{0};
        std::atomic<uint64_t> g_worldRenders{0};
        std::atomic<uint64_t> g_worldEntries{0};
        std::atomic<uint64_t> g_atomicsReported{0};
        std::atomic<uint64_t> g_sectorsReported{0};
        std::atomic<uint64_t> g_im3dReported{0};
        std::atomic<uint64_t> g_nativeReported{0};
        std::atomic<uint64_t> g_worldInstancesReported{0};
        std::atomic<uint64_t> g_worldRendersReported{0};
        std::atomic<uint64_t> g_worldEntriesReported{0};
        std::atomic<int> g_seconds{0};
        std::chrono::steady_clock::time_point g_last = std::chrono::steady_clock::now();

        // Set from RWS::MainLoop::Render::GetCamera. This is the camera the world is drawn with;
        // portal and shadow cameras go through RpWorldAddCamera as well but are not the view.
        std::atomic<uint32_t> g_mainCamera{0};
        // Native world draws the captured atomics with raylib. CW_NATIVE_SKIP_GS also drops the
        // game's atomic submissions so the GS frame keeps only sky, particles and HUD.
        bool g_nativeWorld = false;
        bool g_nativeSkipGs = false;
        float g_nativeScale = 0.001f;
        std::string g_nativeShot;

        uint32_t getWord(const uint8_t *rdram, uint32_t address)
        {
            if (address < 0x1000u || (address & 3u))
                return 0;
            uint32_t value = 0;
            std::memcpy(&value, rdram + (address & 0x01ffffffu), sizeof value);
            return value;
        }

        float readFloat(const uint8_t *rdram, uint32_t address)
        {
            const uint32_t bits = getWord(rdram, address);
            float value = 0.0f;
            std::memcpy(&value, &bits, sizeof value);
            return value;
        }

        // RwWorld offsets from the SDK 3.5 header (32-bit pointers, natural alignment).
        constexpr uint32_t kWorldRootSector = 0x1cu;
        constexpr uint32_t kWorldRenderCallBack = 0x68u;

        void dumpWorld(const uint8_t *rdram, uint32_t world, const char *why)
        {
            static uint32_t seen[4] = {};
            static int seenCount = 0;
            for (int i = 0; i < seenCount; ++i)
                if (seen[i] == world)
                    return;
            if (seenCount >= 4 || world == 0u)
                return;
            seen[seenCount++] = world;
            const uint32_t root = getWord(rdram, world + kWorldRootSector);
            std::fprintf(stderr, "[rw-world] %s world=%08x root=%08x callback=%08x\n", why, world, root,
                         getWord(rdram, world + kWorldRenderCallBack));
            std::fprintf(stderr, "[rw-world]   root+00 type=%u\n", getWord(rdram, root));
            for (uint32_t i = 0u; i < 12u; ++i)
                std::fprintf(stderr, "[rw-world]   root+%02x %08x\n", i * 4u, getWord(rdram, root + i * 4u));
        }

        // M6 native path. The level is drawn through RpClumpRender and the atomics'
        // AtomicDefaultRenderCallBack, not RpWorldRender (see docs/M6.md). Capture each atomic's
        // geometry once and its frame's world matrix on every call, then draw the current set with
        // raylib from the frame callback.
        struct MeshData
        {
            uint32_t geometry = 0;
            int numVertices = 0;
            int numTriangles = 0;
            std::vector<float> local; // object space, 3 per vertex
            std::vector<uint32_t> indices;
        };

        struct DrawItem
        {
            std::shared_ptr<const MeshData> mesh;
            uint32_t atomic = 0;
            float matrix[12] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
            double lastSeen = 0.0;
        };

        std::mutex g_nativeMutex;
        std::unordered_map<uint32_t, DrawItem> g_drawItems;
        std::unordered_map<uint32_t, std::shared_ptr<const MeshData>> g_meshCache;
        uint64_t g_captureCalls = 0;
        // Guest RAM is stable for the life of the runtime; the hooks are the only place it arrives.
        const uint8_t *g_rdram = nullptr;

        double nowSeconds()
        {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        std::shared_ptr<const MeshData> meshFor(const uint8_t *rdram, uint32_t geometry)
        {
            auto cached = g_meshCache.find(geometry);
            if (cached != g_meshCache.end())
                return cached->second;
            const int32_t numVertices = static_cast<int32_t>(getWord(rdram, geometry + 0x14u));
            const int32_t numTriangles = static_cast<int32_t>(getWord(rdram, geometry + 0x10u));
            if (numVertices <= 0 || numVertices > 200000 || numTriangles <= 0 || numTriangles > 200000)
                return nullptr;
            const uint32_t morphTarget = getWord(rdram, geometry + 0x5cu);
            const uint32_t vertices = getWord(rdram, morphTarget + 0x14u);
            const uint32_t triangles = getWord(rdram, geometry + 0x2cu);
            if (vertices == 0u || triangles == 0u)
                return nullptr;
            auto mesh = std::make_shared<MeshData>();
            mesh->geometry = geometry;
            mesh->numVertices = numVertices;
            mesh->numTriangles = numTriangles;
            mesh->local.resize(static_cast<size_t>(numVertices) * 3u);
            for (int v = 0; v < numVertices; ++v)
            {
                const uint32_t base = vertices + static_cast<uint32_t>(v) * 12u;
                mesh->local[static_cast<size_t>(v) * 3u + 0u] = readFloat(rdram, base);
                mesh->local[static_cast<size_t>(v) * 3u + 1u] = readFloat(rdram, base + 4u);
                mesh->local[static_cast<size_t>(v) * 3u + 2u] = readFloat(rdram, base + 8u);
            }
            mesh->indices.reserve(static_cast<size_t>(numTriangles) * 3u);
            for (int t = 0; t < numTriangles; ++t)
            {
                const uint32_t base = triangles + static_cast<uint32_t>(t) * 8u;
                const uint32_t i0 = getWord(rdram, base) & 0xffffu;
                const uint32_t i1 = getWord(rdram, base + 2u) & 0xffffu;
                const uint32_t i2 = getWord(rdram, base + 4u) & 0xffffu;
                if (i0 >= static_cast<uint32_t>(numVertices) || i1 >= static_cast<uint32_t>(numVertices) ||
                    i2 >= static_cast<uint32_t>(numVertices))
                    continue;
                mesh->indices.push_back(i0);
                mesh->indices.push_back(i1);
                mesh->indices.push_back(i2);
            }
            mesh->numTriangles = static_cast<int>(mesh->indices.size() / 3u);
            g_meshCache.emplace(geometry, mesh);
            return mesh;
        }

        void captureAtomic(const uint8_t *rdram, uint32_t atomic)
        {
            if (!g_nativeWorld || atomic == 0u)
                return;
            g_rdram = rdram;
            if (g_levelLoadSeen.load(std::memory_order_relaxed) &&
                !g_nativeLevelActive.load(std::memory_order_relaxed))
            {
                g_nativeLevelActive.store(true, std::memory_order_relaxed);
                std::fprintf(stderr, "[native] level active, native room on\n");
            }
            const uint32_t geometry = getWord(rdram, atomic + 0x18u);
            const uint32_t frame = getWord(rdram, atomic + 0x04u);
            if (geometry == 0u || frame == 0u)
                return;
            std::lock_guard<std::mutex> lock(g_nativeMutex);
            auto mesh = meshFor(rdram, geometry);
            if (!mesh || mesh->indices.empty())
                return;
            DrawItem &item = g_drawItems[atomic];
            item.atomic = atomic;
            item.mesh = mesh;
            // RwFrame::ltm starts at 0x50; this build's matrix rows are right/up/at/pos, 16 bytes
            // each (CameraBuildPerspViewMatrix reads +0x50, +0x60, +0x70, +0x80).
            for (int row = 0; row < 4; ++row)
                for (int i = 0; i < 3; ++i)
                    item.matrix[row * 3 + i] =
                        readFloat(rdram, frame + 0x50u + static_cast<uint32_t>(row) * 16u +
                                             static_cast<uint32_t>(i) * 4u);
            item.lastSeen = nowSeconds();
            // Drop atomics that have not been drawn for a while. The level creates and destroys
            // props as the player moves, so the set has to breathe.
            if ((++g_captureCalls & 0xfffu) == 0u)
            {
                const double cutoff = item.lastSeen - 10.0;
                for (auto it = g_drawItems.begin(); it != g_drawItems.end();)
                {
                    if (it->second.lastSeen < cutoff)
                        it = g_drawItems.erase(it);
                    else
                        ++it;
                }
                if (g_drawItems.empty())
                    g_meshCache.clear();
            }
        }

        void report()
        {
            const auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::seconds>(now - g_last).count() < 1)
                return;
            g_last = now;
            const int second = ++g_seconds;
            const uint64_t atomics = g_atomics.exchange(0);
            const uint64_t sectors = g_sectors.exchange(0);
            const uint64_t im3d = g_im3d.exchange(0);
            const uint64_t native = g_native.exchange(0);
            const uint64_t worldInstances = g_worldInstances.exchange(0);
            const uint64_t worldRenders = g_worldRenders.exchange(0);
            const uint64_t worldEntries = g_worldEntries.exchange(0);
            g_atomicsReported += atomics;
            g_sectorsReported += sectors;
            g_im3dReported += im3d;
            g_nativeReported += native;
            g_worldInstancesReported += worldInstances;
            g_worldRendersReported += worldRenders;
            g_worldEntriesReported += worldEntries;
            uint64_t probes[8] = {};
            for (int i = 0; i < 8; ++i)
            {
                probes[i] = g_probeCount[i].exchange(0);
                g_probeReported[i] += probes[i];
            }
            std::fprintf(stderr,
                         "[rw-world] %ds: %llu atomics, %llu sectors, %llu im3d, %llu native, %llu world-instances, "
                         "%llu world-renders, %llu world-entries, probes "
                         "%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu\n",
                         second, static_cast<unsigned long long>(atomics),
                         static_cast<unsigned long long>(sectors),
                         static_cast<unsigned long long>(im3d), static_cast<unsigned long long>(native),
                         static_cast<unsigned long long>(worldInstances),
                         static_cast<unsigned long long>(worldRenders),
                         static_cast<unsigned long long>(worldEntries),
                         static_cast<unsigned long long>(probes[0]),
                         static_cast<unsigned long long>(probes[1]),
                         static_cast<unsigned long long>(probes[2]),
                         static_cast<unsigned long long>(probes[3]),
                         static_cast<unsigned long long>(probes[4]),
                         static_cast<unsigned long long>(probes[5]),
                         static_cast<unsigned long long>(probes[6]),
                         static_cast<unsigned long long>(probes[7]));
        }

        void atomicHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            ++g_atomics;
            report();
            if (g_originalAtomic)
                g_originalAtomic(rdram, ctx, runtime);
        }

        void sectorHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            ++g_sectors;
            report();
            if (g_originalSector)
                g_originalSector(rdram, ctx, runtime);
        }

        void im3dHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            ++g_im3d;
            report();
            if (g_originalIm3d)
                g_originalIm3d(rdram, ctx, runtime);
        }

        void worldInstanceHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            ++g_worldInstances;
            report();
            if (g_originalWorldInstance)
                g_originalWorldInstance(rdram, ctx, runtime);
        }

        void worldRenderHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            ++g_worldRenders;
            static unsigned dumps = 0;
            if (dumps++ < 2u)
            {
                const uint32_t sector = getRegU32(ctx, 4);
                std::fprintf(stderr, "[rw-world] sector=%08x\n", sector);
                for (uint32_t i = 0u; i < 16u; ++i)
                    std::fprintf(stderr, "[rw-world]   sector+%02x %08x\n", i * 4u,
                                 getWord(rdram, sector + i * 4u));
            }
            report();
            if (g_originalWorldRender)
                g_originalWorldRender(rdram, ctx, runtime);
        }

        void worldStreamHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (g_originalWorldStream)
                g_originalWorldStream(rdram, ctx, runtime);
            static unsigned dumps = 0;
            if (dumps++ >= 2u)
                return;
            const uint32_t world = getRegU32(ctx, 2);
            std::fprintf(stderr, "[rw-world] world=%08x\n", world);
            for (uint32_t i = 0u; i < 24u; ++i)
            {
                const uint32_t value = getWord(rdram, world + i * 4u);
                std::fprintf(stderr, "[rw-world]   +%02x %08x\n", i * 4u, value);
            }
        }

        void worldEntryHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            ++g_worldEntries;
            static unsigned dumps = 0;
            if (dumps++ < 2u)
            {
                const uint32_t world = getRegU32(ctx, 4);
                std::fprintf(stderr, "[rw-world] entry world=%08x\n", world);
                for (uint32_t i = 0u; i < 24u; ++i)
                    std::fprintf(stderr, "[rw-world]   world+%02x %08x\n", i * 4u,
                                 getWord(rdram, world + i * 4u));
            }
            report();
            if (g_originalWorldEntry)
                g_originalWorldEntry(rdram, ctx, runtime);
        }

        template <int Index>
        void probeHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            ++g_probeCount[Index];
            if constexpr (Index == 2)
            {
                captureAtomic(rdram, getRegU32(ctx, 4));
                // The native path owns the atomic geometry. Leaving the original call in place
                // doubles the draw; CW_NATIVE_SKIP_GS removes the GS submission.
                if (g_nativeWorld && g_nativeSkipGs)
                    return;
            }
            static bool dumped = false;
            if (!dumped)
            {
                dumped = true;
                const uint32_t a0 = getRegU32(ctx, 4), a1 = getRegU32(ctx, 5), a2 = getRegU32(ctx, 6);
                std::fprintf(stderr, "[rw-world] probe %s a0=%08x a1=%08x a2=%08x\n", kProbeNames[Index], a0, a1,
                             a2);
                if constexpr (Index == 0)
                {
                    // world + plugin offset + 0x10 is the render callback the callback will call.
                    const uint32_t gp = getRegU32(ctx, 28);
                    const uint32_t offset = getWord(rdram, gp + 0x20F8u);
                    std::fprintf(stderr, "[rw-world]   gp=%08x offset=%08x world=%08x callback=%08x camera=%08x\n",
                                 gp, offset, a0, getWord(rdram, a0 + offset + 0x10u),
                                 getWord(rdram, a0 + offset + 0x0cu));
                }

                if constexpr (Index == 3)
                {
                    dumpWorld(rdram, a0, "AddCamera");
                }
                if constexpr (Index == 4)
                {
                    // RpWorldSector: type, polygons, vertices, normals, ...
                    std::fprintf(stderr,
                                 "[rw-world]   sector type=%u polygons=%08x vertices=%08x verts=%u polys=%u\n",
                                 getWord(rdram, a0), getWord(rdram, a0 + 0x04u), getWord(rdram, a0 + 0x08u),
                                 getWord(rdram, a0 + 0x8au) & 0xffffu,
                                 getWord(rdram, a0 + 0x8cu) & 0xffffu);
                }
                if constexpr (Index == 7)
                {
                    const uint32_t world = getWord(rdram, a0 + 0x48u);
                    const uint32_t camera = getRegU32(ctx, 5);
                    std::fprintf(stderr, "[rw-world]   game-world=%08x camera=%08x\n", world, camera);
                }
            }
            if constexpr (Index == 1)
            {
                // Enumerate each unique clump's atomics, to see which render callbacks they carry.
                // The room may be atomics with a custom callback that never reaches
                // AtomicDefaultRenderCallBack, which would explain why skip-gs does not remove it.
                static uint32_t seenClumps[512];
                static int seenCount = 0;
                const uint32_t clump = getRegU32(ctx, 4);
                bool known = false;
                for (int i = 0; i < seenCount && !known; ++i)
                    known = seenClumps[i] == clump;
                if (!known && seenCount < 512 && clump != 0u)
                {
                    seenClumps[seenCount++] = clump;
                    const uint32_t head = clump + 0x08u;
                    uint32_t link = getWord(rdram, head);
                    int n = 0;
                    std::fprintf(stderr, "[rw-world] clump=%08x atomics:", clump);
                    while (link != 0u && link != head && n < 64)
                    {
                        const uint32_t atomic = link - 0x40u;
                        const uint32_t cb = getWord(rdram, atomic + 0x48u);
                        const uint32_t geom = getWord(rdram, atomic + 0x18u);
                        std::fprintf(stderr, " %08x(cb=%08x geom=%08x)", atomic, cb, geom);
                        link = getWord(rdram, link);
                        ++n;
                    }
                    std::fprintf(stderr, "\n");
                }
            }
            report();
            if (g_originalProbe[Index])
                g_originalProbe[Index](rdram, ctx, runtime);
        }

        template <int Index>
        void nativeHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            ++g_native;
            report();
            if (g_originalNative[Index])
                g_originalNative[Index](rdram, ctx, runtime);
        }

        void frameTranslateHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t frame = getRegU32(ctx, 4);
            const uint32_t translation = getRegU32(ctx, 5);
            if (translation != 0u && g_frameTranslateLogs.load(std::memory_order_relaxed) < 64u)
            {
                const float x = readFloat(rdram, translation);
                const float y = readFloat(rdram, translation + 4u);
                const float z = readFloat(rdram, translation + 8u);
                if (std::fabs(x) + std::fabs(y) + std::fabs(z) > 100.0f)
                {
                    ++g_frameTranslateLogs;
                    std::fprintf(stderr, "[native] frame %08x translate %.1f %.1f %.1f\n", frame, x, y, z);
                }
            }
            if (g_originalFrameTranslate)
                g_originalFrameTranslate(rdram, ctx, runtime);
        }

        void matrixTranslateHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t matrix = getRegU32(ctx, 4);
            const uint32_t translation = getRegU32(ctx, 5);
            if (translation != 0u && g_matrixTranslateLogs.load(std::memory_order_relaxed) < 64u)
            {
                const float x = readFloat(rdram, translation);
                const float y = readFloat(rdram, translation + 4u);
                const float z = readFloat(rdram, translation + 8u);
                if (std::fabs(x) + std::fabs(y) + std::fabs(z) > 100.0f)
                {
                    ++g_matrixTranslateLogs;
                    std::fprintf(stderr, "[native] matrix %08x translate %.1f %.1f %.1f\n", matrix, x, y, z);
                }
            }
            if (g_originalMatrixTranslate)
                g_originalMatrixTranslate(rdram, ctx, runtime);
        }

        void frameUpdateObjectsHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (g_originalFrameUpdateObjects)
                g_originalFrameUpdateObjects(rdram, ctx, runtime);
            const uint32_t frame = getRegU32(ctx, 4);
            if (frame != 0u && g_frameWorldLogs.load(std::memory_order_relaxed) < 64u)
            {
                const float x = readFloat(rdram, frame + 0x80u);
                const float y = readFloat(rdram, frame + 0x84u);
                const float z = readFloat(rdram, frame + 0x88u);
                if (std::fabs(x) + std::fabs(y) + std::fabs(z) > 100.0f)
                {
                    ++g_frameWorldLogs;
                    std::fprintf(stderr, "[native] frame %08x world %.1f %.1f %.1f\n", frame, x, y, z);
                }
            }
        }

        void frameGetLTMHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (g_originalFrameGetLTM)
                g_originalFrameGetLTM(rdram, ctx, runtime);
            const uint32_t frame = getRegU32(ctx, 4);
            const uint32_t ret = getRegU32(ctx, 2);
            if (frame == 0u || ret == 0u || g_eeMatrixLogs.load(std::memory_order_relaxed) >= 16u)
                return;
            const float x = readFloat(rdram, ret + 0x30u);
            const float y = readFloat(rdram, ret + 0x34u);
            const float z = readFloat(rdram, ret + 0x38u);
            if (std::fabs(x) + std::fabs(y) + std::fabs(z) <= 5000.0f)
                return;
            static uint32_t logged[16] = {};
            static int loggedCount = 0;
            for (int i = 0; i < loggedCount; ++i)
                if (logged[i] == frame)
                    return;
            if (loggedCount < 16)
                logged[loggedCount++] = frame;
            ++g_eeMatrixLogs;
            std::fprintf(stderr, "[native] ltm frame %08x matrix %08x pos %.1f %.1f %.1f\n", frame, ret, x, y, z);
            for (int row = 0; row < 4; ++row)
                std::fprintf(stderr, "  row%d %.4f %.4f %.4f %.4f\n", row,
                             readFloat(rdram, ret + static_cast<uint32_t>(row) * 16u),
                             readFloat(rdram, ret + static_cast<uint32_t>(row) * 16u + 4u),
                             readFloat(rdram, ret + static_cast<uint32_t>(row) * 16u + 8u),
                             readFloat(rdram, ret + static_cast<uint32_t>(row) * 16u + 12u));
        }

        void matrixMultiplyHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (g_originalMatrixMultiply)
                g_originalMatrixMultiply(rdram, ctx, runtime);
            const uint32_t dest = getRegU32(ctx, 4);
            if (dest != 0u && g_eeMatrixLogs.load(std::memory_order_relaxed) < 32u)
            {
                const float x = readFloat(rdram, dest + 0x30u);
                const float y = readFloat(rdram, dest + 0x34u);
                const float z = readFloat(rdram, dest + 0x38u);
                if (std::fabs(x) + std::fabs(y) + std::fabs(z) > 5000.0f)
                {
                    ++g_eeMatrixLogs;
                    std::fprintf(stderr, "[native] matmul %08x pos %.1f %.1f %.1f\n", dest, x, y, z);
                }
            }
        }

        void loadLevelHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            // While a level loads, the front end and loading screen own the frame; keep the native
            // room off until the load returns and the level's first atomic has rendered.
            g_nativeLevelActive.store(false, std::memory_order_relaxed);
            g_levelLoadSeen.store(false, std::memory_order_relaxed);
            if (g_originalLoadLevel)
                g_originalLoadLevel(rdram, ctx, runtime);
            char name[8] = {};
            std::memcpy(name, rdram + (kLevelName & 0x01ffffffu), 4u);
            if (std::memcmp(name, "PRBR", 4u) == 0)
            {
                g_levelLoadSeen.store(true, std::memory_order_relaxed);
                std::fprintf(stderr, "[native] PRBR load seen, waiting for level atomics\n");
            }
        }

        void cameraHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            g_rdram = rdram;
            if (g_originalCamera)
                g_originalCamera(rdram, ctx, runtime);
            const uint32_t camera = getRegU32(ctx, 2);
            if (camera != 0u)
                g_mainCamera.store(camera, std::memory_order_relaxed);
        }

        bool g_parentChainLogged = false;
        PS2Runtime *g_runtime = nullptr;
        bool g_nativeVu1 = false;
        bool g_vu1Dumped = false;

        // RwCameraBeginUpdate builds the view matrix. Reading it later from the frame callback races
        // the game thread (menu cameras still hold 0xa5a5a5a5), so snapshot it after the original.
        struct CameraSnapshot
        {
            uint32_t camera = 0;
            float right[3] = {1.0f, 0.0f, 0.0f};
            float up[3] = {0.0f, 1.0f, 0.0f};
            float at[3] = {0.0f, 0.0f, 1.0f};
            float eye[3] = {0.0f, 0.0f, 0.0f};
            float viewWindow[2] = {0.7f, 0.5f};
            bool valid = false;
        };

        std::mutex g_cameraMutex;
        CameraSnapshot g_cameraSnapshot;

        void rwCameraBeginHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (g_originalRwCameraBegin)
                g_originalRwCameraBegin(rdram, ctx, runtime);
            const uint32_t camera = getRegU32(ctx, 4);
            if (camera == 0u)
                return;
            CameraSnapshot snapshot;
            snapshot.camera = camera;
            // RwFrame stores the local matrix (modelling) at +0x10 and the world matrix (ltm) at
            // +0x50, each with 16-byte rows. The camera view matrix is built from the ltm, so use
            // its rows: right +0x50, up +0x60, at +0x70, position +0x80.
            const uint32_t frame = getWord(rdram, camera + 0x04u);
            if (frame != 0u)
            {
                for (int i = 0; i < 3; ++i)
                {
                    snapshot.right[i] = readFloat(rdram, frame + 0x50u + static_cast<uint32_t>(i) * 4u);
                    snapshot.up[i] = readFloat(rdram, frame + 0x60u + static_cast<uint32_t>(i) * 4u);
                    snapshot.at[i] = readFloat(rdram, frame + 0x70u + static_cast<uint32_t>(i) * 4u);
                    snapshot.eye[i] = readFloat(rdram, frame + 0x80u + static_cast<uint32_t>(i) * 4u);
                }
                if (!g_parentChainLogged &&
                    std::fabs(snapshot.eye[0]) + std::fabs(snapshot.eye[1]) + std::fabs(snapshot.eye[2]) > 2000.0f)
                {
                    g_parentChainLogged = true;
                    uint32_t f = frame;
                    for (int d = 0; d < 6 && f != 0u; ++d)
                    {
                        const uint32_t root = getWord(rdram, f + 0xa0u);
                        std::fprintf(stderr,
                                     "[native] chain %d frame %08x ltm %.1f %.1f %.1f model %.1f %.1f %.1f root %08x\n",
                                     d, f, readFloat(rdram, f + 0x80u), readFloat(rdram, f + 0x84u),
                                     readFloat(rdram, f + 0x88u), readFloat(rdram, f + 0x40u),
                                     readFloat(rdram, f + 0x44u), readFloat(rdram, f + 0x48u), root);
                        if (root == f)
                            break;
                        f = root;
                    }
                }
            }
            snapshot.viewWindow[0] = readFloat(rdram, camera + 0x68u);
            snapshot.viewWindow[1] = readFloat(rdram, camera + 0x6cu);
            snapshot.valid = true;
            {
                std::lock_guard<std::mutex> lock(g_cameraMutex);
                g_cameraSnapshot = snapshot;
            }
            static int dumps = 0;
            static std::chrono::steady_clock::time_point lastDump{};
            const auto now = std::chrono::steady_clock::now();
            if (dumps < 20 && std::chrono::duration<double>(now - lastDump).count() > 2.0)
            {
                lastDump = now;
                ++dumps;
                std::fprintf(stderr, "[native] cam %08x basis %.2f %.2f %.2f | %.2f %.2f %.2f | %.2f %.2f %.2f\n",
                             camera, snapshot.right[0], snapshot.right[1], snapshot.right[2], snapshot.up[0],
                             snapshot.up[1], snapshot.up[2], snapshot.at[0], snapshot.at[1], snapshot.at[2]);
                std::fprintf(stderr, "[native] cam %08x eye %.1f %.1f %.1f window %.3f %.3f\n", camera,
                             snapshot.eye[0], snapshot.eye[1], snapshot.eye[2], snapshot.viewWindow[0],
                             snapshot.viewWindow[1]);
                const uint32_t frameForLog = getWord(rdram, camera + 0x04u);
                if (frameForLog != 0u)
                    std::fprintf(stderr, "[native] cam %08x frame-pos %.1f %.1f %.1f\n", camera,
                                 readFloat(rdram, frameForLog + 0x80u),
                                 readFloat(rdram, frameForLog + 0x84u),
                                 readFloat(rdram, frameForLog + 0x88u));
            }
        }

        struct DmaRecord
        {
            uint32_t chan = 0;
            uint32_t payload = 0;
            uint32_t size = 0;
            bool chain = false;
            uint64_t calls = 0;
        };

        std::vector<DmaRecord> g_dmaRecords;
        bool g_dmaScanDone = false;

        void recordDma(const uint8_t *rdram, uint32_t chan, uint32_t payload, uint32_t size, bool chain)
        {
            if (g_nativeVu1 && !g_dmaScanDone && chan == 1u && size >= 64u)
            {
                const uint32_t n = size < 0x2000u ? size : 0x2000u;
                const uint8_t *p = rdram + (payload & 0x01ffffffu);
                const float *f = reinterpret_cast<const float *>(p);
                for (uint32_t i = 0; i + 2u < n / 4u; ++i)
                {
                    const bool corridor = std::fabs(f[i] - 7654.0f) < 4.0f &&
                                          std::fabs(f[i + 1u] - 7014.0f) < 4.0f &&
                                          std::fabs(f[i + 2u] - 706.0f) < 4.0f;
                    const bool camera = std::fabs(f[i] + 2246.6f) < 4.0f &&
                                        std::fabs(f[i + 1u] - 7.8f) < 4.0f &&
                                        std::fabs(f[i + 2u] + 1302.8f) < 4.0f;
                    if (corridor || camera)
                    {
                        g_dmaScanDone = true;
                        std::fprintf(stderr, "[native] dma1 hit %s payload %08x size %u at %u\n",
                                     corridor ? "corridor" : "camera", payload, size, i * 4u);
                        for (uint32_t k = i > 48u ? i - 48u : 0u; k < i + 96u && k < n / 4u; ++k)
                            std::fprintf(stderr, "  %08x %.3f\n", payload + k * 4u, f[k]);
                        break;
                    }
                }
            }
            for (DmaRecord &record : g_dmaRecords)
            {
                if (record.chan == chan && record.payload == payload)
                {
                    ++record.calls;
                    return;
                }
            }
            if (g_dmaRecords.size() >= 64u)
                return;
            DmaRecord record;
            record.chan = chan;
            record.payload = payload;
            record.size = size;
            record.chain = chain;
            record.calls = 1;
            g_dmaRecords.push_back(record);
            std::fprintf(stderr, "[dma] #%d send chan=%08x payload=%08x size=%u chain=%d\n",
                         static_cast<int>(g_dmaRecords.size()), chan, payload, size, chain ? 1 : 0);
            if (g_dmaDumpDir.empty())
                return;
            // Chain transfers have no byte count; give the parser a generous window. Normal
            // transfers carry the byte count in a2.
            uint32_t bytes = size;
            if (chain || bytes < 0x1000u)
                bytes = 0x10000u;
            if (bytes > 0x40000u)
                bytes = 0x40000u;
            char path[512];
            std::snprintf(path, sizeof path, "%s\\dma_%08x_%08x_%06x.bin", g_dmaDumpDir.c_str(), chan, payload,
                          bytes);
            if (std::FILE *file = std::fopen(path, "wb"))
            {
                std::fwrite(rdram + (payload & 0x01ffffffu), 1, bytes, file);
                std::fclose(file);
                std::fprintf(stderr, "[dma] dumped %s (%u bytes)\n", path, bytes);
            }
        }

        void dmaSendHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            g_rdram = rdram;
            recordDma(rdram, getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6), true);
            if (g_originalDmaSend)
                g_originalDmaSend(rdram, ctx, runtime);
        }

        void dmaSendNHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            g_rdram = rdram;
            recordDma(rdram, getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6), false);
            if (g_originalDmaSendN)
                g_originalDmaSendN(rdram, ctx, runtime);
        }

        struct CameraView
        {
            float position[3] = {0.0f, 0.0f, 0.0f};
            float target[3] = {0.0f, 0.0f, 1.0f};
            float up[3] = {0.0f, 1.0f, 0.0f};
            float fovy = 60.0f;
            bool valid = false;
        };

        CameraView readCamera(const uint8_t *rdram, uint32_t camera)
        {
            CameraView view;
            if (camera == 0u)
                return view;
            // The view matrix rows are the camera's right/up/at in world space, but its pos row is
            // the inverse translation, not the eye point. The eye point is the camera frame's LTM.
            const uint32_t matrix = camera + 0x20u;
            float right[3], up[3], at[3], pos[3];
            for (int i = 0; i < 3; ++i)
            {
                right[i] = readFloat(rdram, matrix + static_cast<uint32_t>(i) * 4u);
                up[i] = readFloat(rdram, matrix + 0x0cu + static_cast<uint32_t>(i) * 4u);
                at[i] = readFloat(rdram, matrix + 0x18u + static_cast<uint32_t>(i) * 4u);
            }
            // The view matrix maps world to view: t = -R * cameraPos, so cameraPos = -R^T * t.
            float t[3];
            for (int i = 0; i < 3; ++i)
                t[i] = readFloat(rdram, matrix + 0x24u + static_cast<uint32_t>(i) * 4u);
            for (int i = 0; i < 3; ++i)
                pos[i] = -(right[i] * t[0] + up[i] * t[1] + at[i] * t[2]);
            const float windowY = readFloat(rdram, camera + 0x6cu);
            for (int i = 0; i < 3; ++i)
            {
                view.position[i] = pos[i] * g_nativeScale;
                view.target[i] = (pos[i] + at[i]) * g_nativeScale;
                view.up[i] = up[i];
            }
            if (windowY > 1e-4f && windowY < 20.0f)
                view.fovy = 2.0f * std::atan(windowY) * (180.0f / 3.14159265f);
            static int dumps = 0;
            static std::chrono::steady_clock::time_point lastDump{};
            const auto nowDump = std::chrono::steady_clock::now();
            if (dumps < 10 && std::chrono::duration<double>(nowDump - lastDump).count() > 3.0)
            {
                lastDump = nowDump;
                ++dumps;
                const uint32_t frame = getWord(rdram, camera + 0x04u);
                float framePos[3] = {0, 0, 0};
                if (frame != 0u)
                    for (int i = 0; i < 3; ++i)
                        framePos[i] = readFloat(rdram, frame + 0x50u + 0x30u + static_cast<uint32_t>(i) * 4u);
                std::fprintf(stderr,
                             "[native] camera=%08x frame=%08x right=(%.3f %.3f %.3f) up=(%.3f %.3f %.3f) "
                             "at=(%.3f %.3f %.3f) t=(%.3f %.3f %.3f) eye=(%.3f %.3f %.3f) framePos=(%.3f %.3f "
                             "%.3f) viewWindow=(%.3f %.3f)\n",
                             camera, frame, right[0], right[1], right[2], up[0], up[1], up[2], at[0], at[1],
                             at[2], t[0], t[1], t[2], pos[0], pos[1], pos[2], framePos[0], framePos[1],
                             framePos[2], readFloat(rdram, camera + 0x68u), windowY);
                std::fprintf(stderr, "[native] camera words:");
                for (uint32_t i = 0; i < 0x40u; i += 4u)
                    std::fprintf(stderr, " %08x", getWord(rdram, camera + i));
                std::fprintf(stderr, "\n[native] frame floats:");
                for (uint32_t i = 0; i < 0x40u; i += 4u)
                    std::fprintf(stderr, " %.3f", readFloat(rdram, frame + 0x50u + i));
                std::fprintf(stderr, "\n");
            }
            view.valid = true;
            return view;
        }

        // The level's static room is the Prison_Breakout.dff clump embedded in PRBR.DFF. It is a
        // RenderWare clump with 52 geometries; 44 of them use the layout below. The geometry data
        // order is texcoords, triangles (3 u16), a vertex-sized block, then world-space positions.
        struct LevelMesh
        {
            std::vector<float> positions; // world space
            std::vector<uint32_t> indices;
        };

        std::vector<LevelMesh> g_levelMeshes;
        std::vector<LevelMesh> g_collisionMeshes;
        bool g_levelLoaded = false;
        bool g_nativeCollision = false;
        // The DFF geometry is authored around its own origin; the game places the level in world
        // space. CW_NATIVE_OFFSET=x,y,z shifts the level into the game's world for experiments.
        float g_levelOffset[3] = {0.0f, 0.0f, 0.0f};
        // DFF axis order: 0 = xyz, 1 = xzy, 2 = yzx, 3 = zxy.
        int g_levelAxis = 0;
        // Some cameras store the backward vector in the frame's at row; CW_NATIVE_FLIP looks the
        // other way for those.
        bool g_nativeFlip = false;
        // Optional explicit 3x3 rotation (row major) and translation, 12 floats, for fitting the
        // DFF authoring space to the game world: world = R * p + T.
        bool g_nativeMatrixSet = false;
        float g_nativeMatrix[12] = {0.0f};
        bool g_nativeScan = false;
        bool g_scanDone = false;
        bool g_scanPatternSet = false;
        float g_scanPattern[3] = {0.0f, 0.0f, 0.0f};
        bool g_scanPtrSet = false;
        uint32_t g_scanPtr = 0;
        bool g_ptrScanDone = false;

        void mapAxis(int axis, const float in[3], float out[3])
        {
            switch (axis)
            {
            case 1:
                out[0] = in[0];
                out[1] = in[2];
                out[2] = in[1];
                break;
            case 2:
                out[0] = in[1];
                out[1] = in[2];
                out[2] = in[0];
                break;
            case 3:
                out[0] = in[2];
                out[1] = in[0];
                out[2] = in[1];
                break;
            default:
                out[0] = in[0];
                out[1] = in[1];
                out[2] = in[2];
                break;
            }
        }

        void scanCameraOnce(const uint8_t *rdram, const float eye[3])
        {
            if (!g_nativeScan || g_scanDone || rdram == nullptr)
                return;
            if (!g_scanPatternSet &&
                std::fabs(eye[0]) + std::fabs(eye[1]) + std::fabs(eye[2]) < 2000.0f)
                return;
            g_scanDone = true;
            const float *target = g_scanPatternSet ? g_scanPattern : eye;
            const float *f = reinterpret_cast<const float *>(rdram);
            const uint32_t words = 0x2000000u / 4u;
            int hits = 0;
            for (uint32_t i = 0; i + 2u < words; ++i)
            {
                const float x = f[i], y = f[i + 1u], z = f[i + 2u];
                if (std::fabs(x - target[0]) < 2.0f && std::fabs(y - target[1]) < 2.0f &&
                    std::fabs(z - target[2]) < 2.0f)
                {
                    const uint32_t addr = i * 4u;
                    std::fprintf(stderr, "[native] scan camera hit %08x\n", addr);
                    for (int k = -12; k <= 20; ++k)
                    {
                        const int64_t a = static_cast<int64_t>(addr) + static_cast<int64_t>(k) * 4;
                        if (a >= 0 && a + 4 <= 0x2000000)
                            std::fprintf(stderr, "  %08x %.3f\n", static_cast<uint32_t>(a),
                                         readFloat(rdram, static_cast<uint32_t>(a)));
                    }
                    if (++hits >= 6)
                        break;
                }
            }
            std::fprintf(stderr, "[native] scan done hits=%d\n", hits);
        }

        void scanPointerOnce(const uint8_t *rdram)
        {
            if (!g_scanPtrSet || g_ptrScanDone || rdram == nullptr)
                return;
            g_ptrScanDone = true;
            const uint32_t *w = reinterpret_cast<const uint32_t *>(rdram);
            const uint32_t words = 0x2000000u / 4u;
            int hits = 0;
            for (uint32_t i = 0; i + 1u < words; ++i)
            {
                if (w[i] == g_scanPtr)
                {
                    const uint32_t addr = i * 4u;
                    std::fprintf(stderr, "[native] ptr hit %08x\n", addr);
                    for (int k = -16; k <= 48; ++k)
                    {
                        const int64_t a = static_cast<int64_t>(addr) + static_cast<int64_t>(k) * 4;
                        if (a >= 0 && a + 4 <= 0x2000000)
                            std::fprintf(stderr, "  %08x %08x %.3f\n", static_cast<uint32_t>(a),
                                         w[static_cast<uint32_t>(a) / 4u],
                                         readFloat(rdram, static_cast<uint32_t>(a)));
                    }
                    if (++hits >= 8)
                        break;
                }
            }
            std::fprintf(stderr, "[native] ptr scan done hits=%d\n", hits);
        }

        void dumpVu1Once()
        {
            if (!g_nativeVu1 || g_vu1Dumped || g_runtime == nullptr)
                return;
            g_vu1Dumped = true;
            const uint8_t *raw = g_runtime->memory().getVU1Data();
            if (raw == nullptr)
                return;
            const float *f = reinterpret_cast<const float *>(raw);
            const uint32_t words = 0x4000u / 4u;
            for (uint32_t i = 0; i + 3u < 64u; i += 4u)
                std::fprintf(stderr, "[native] vu1 %04x %.3f %.3f %.3f %.3f\n", i * 4u, f[i], f[i + 1u],
                             f[i + 2u], f[i + 3u]);
            const float targets[2][3] = {{-2246.6f, 7.8f, -1302.8f}, {7654.0f, 7014.0f, 706.0f}};
            int hits = 0;
            for (uint32_t i = 0; i + 2u < words; ++i)
            {
                for (int t = 0; t < 2; ++t)
                {
                    if (std::fabs(f[i] - targets[t][0]) < 3.0f &&
                        std::fabs(f[i + 1u] - targets[t][1]) < 3.0f &&
                        std::fabs(f[i + 2u] - targets[t][2]) < 3.0f)
                    {
                        std::fprintf(stderr, "[native] vu1 hit %04x target %d\n", i * 4u, t);
                        for (int k = -16; k <= 32; ++k)
                        {
                            const int64_t j = static_cast<int64_t>(i) + k;
                            if (j >= 0 && j < static_cast<int64_t>(words))
                                std::fprintf(stderr, "  %04x %.3f\n", static_cast<uint32_t>(j) * 4u,
                                             f[j]);
                        }
                        if (++hits >= 6)
                            return;
                    }
                }
            }
            std::fprintf(stderr, "[native] vu1 dump done hits=%d\n", hits);
        }

        void applyLevelTransform(const float in[3], float out[3])
        {
            if (g_nativeMatrixSet)
            {
                for (int i = 0; i < 3; ++i)
                {
                    out[i] = (g_nativeMatrix[i * 3 + 0] * in[0] + g_nativeMatrix[i * 3 + 1] * in[1] +
                              g_nativeMatrix[i * 3 + 2] * in[2] + g_nativeMatrix[9 + i]) * g_nativeScale;
                }
                return;
            }
            float m[3];
            mapAxis(g_levelAxis, in, m);
            for (int i = 0; i < 3; ++i)
                out[i] = (m[i] + g_levelOffset[i]) * g_nativeScale;
        }

        uint32_t readU32(const std::vector<uint8_t> &data, size_t offset)
        {
            uint32_t value = 0;
            if (offset + sizeof value <= data.size())
                std::memcpy(&value, data.data() + offset, sizeof value);
            return value;
        }

        float readF32(const std::vector<uint8_t> &data, size_t offset)
        {
            float value = 0.0f;
            if (offset + sizeof value <= data.size())
                std::memcpy(&value, data.data() + offset, sizeof value);
            return value;
        }

        bool parseLevelGeometry(const std::vector<uint8_t> &data, size_t geom, size_t geomSize,
                                std::vector<LevelMesh> &out)
        {
            const size_t structChunk = geom + 12;
            if (readU32(data, structChunk) != 0x01u)
                return false;
            const size_t structSize = readU32(data, structChunk + 4);
            const size_t d = structChunk + 12;
            if (structSize < 16u || d + structSize > data.size())
                return false;
            const uint32_t fmt = readU32(data, d);
            const uint32_t ntri = readU32(data, d + 4);
            const uint32_t nvert = readU32(data, d + 8);
            const uint32_t nmorph = readU32(data, d + 12);
            if (ntri == 0u || nvert == 0u || nmorph == 0u || nvert > 100000u || ntri > 100000u)
                return false;
            // RpGeometryStreamWrite order: 16-byte header, prelit colours, texcoords, 8-byte
            // triangles (3 x u16 + material), a 24-byte morph-target header, positions, normals.
            const uint32_t texsets = (fmt >> 16) & 0xffu;
            const size_t prelit = (fmt & 8u) ? static_cast<size_t>(nvert) * 4u : 0u;
            const size_t texOff = d + 16u + prelit;
            const size_t triOff = texOff + static_cast<size_t>(nvert) * 8u * texsets;
            const size_t posOff = triOff + static_cast<size_t>(ntri) * 8u + 24u;
            const size_t structEnd = d + structSize;
            if (posOff + static_cast<size_t>(nvert) * 12u > structEnd)
                return false;
            for (int k = 0; k < 8; ++k)
            {
                const size_t v = static_cast<size_t>(k) * nvert / 8u;
                const float x = readF32(data, posOff + v * 12u);
                const float y = readF32(data, posOff + v * 12u + 4u);
                const float z = readF32(data, posOff + v * 12u + 8u);
                if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || std::fabs(x) > 1e6f ||
                    std::fabs(y) > 1e6f || std::fabs(z) > 1e6f)
                    return false;
            }
            LevelMesh mesh;
            mesh.positions.resize(static_cast<size_t>(nvert) * 3u);
            for (uint32_t v = 0; v < nvert; ++v)
            {
                mesh.positions[static_cast<size_t>(v) * 3u + 0u] = readF32(data, posOff + v * 12u);
                mesh.positions[static_cast<size_t>(v) * 3u + 1u] = readF32(data, posOff + v * 12u + 4u);
                mesh.positions[static_cast<size_t>(v) * 3u + 2u] = readF32(data, posOff + v * 12u + 8u);
            }
            mesh.indices.reserve(static_cast<size_t>(ntri) * 3u);
            for (uint32_t t = 0; t < ntri; ++t)
            {
                const size_t base = triOff + static_cast<size_t>(t) * 8u;
                const uint32_t word0 = readU32(data, base);
                const uint32_t word1 = readU32(data, base + 2u);
                const uint32_t word2 = readU32(data, base + 4u);
                const uint32_t i0 = word0 & 0xffffu;
                const uint32_t i1 = word1 & 0xffffu;
                const uint32_t i2 = word2 & 0xffffu;
                if (i0 < nvert && i1 < nvert && i2 < nvert)
                {
                    mesh.indices.push_back(i0);
                    mesh.indices.push_back(i1);
                    mesh.indices.push_back(i2);
                }
            }
            if (mesh.indices.empty())
                return false;
            out.push_back(std::move(mesh));
            return true;
        }

        void parseGeometryList(const std::vector<uint8_t> &data, size_t geomList, size_t geomListSize,
                               std::vector<LevelMesh> &out)
        {
            size_t p = geomList + 12u;
            const size_t pend = geomList + 12u + geomListSize;
            if (readU32(data, p) != 0x01u)
                return;
            p += 12u + readU32(data, p + 4u);
            while (p + 12u <= pend)
            {
                const uint32_t type = readU32(data, p);
                const uint32_t size = readU32(data, p + 4u);
                if (type == 0x0fu)
                    parseLevelGeometry(data, p, size, out);
                if (size == 0u)
                    break;
                p += 12u + size;
            }
        }

        size_t findClump(const std::vector<uint8_t> &data, size_t from)
        {
            for (size_t i = from; i + 12u <= data.size(); i += 4u)
            {
                if (readU32(data, i) == 0x10u && readU32(data, i + 8u) == 0x1803ffffu)
                {
                    const uint32_t size = readU32(data, i + 4u);
                    if (size > 0x100u && i + 12u + size <= data.size())
                        return i;
                }
            }
            return 0;
        }

        void loadLevelGeometry(const cw::disc::Disc *disc)
        {
            if (disc == nullptr || g_levelLoaded)
                return;
            g_levelLoaded = true;
            const auto data = cw::disc::readFile(*disc, "LEVELS/PS2/PRBR.DFF");
            if (!data)
            {
                std::fprintf(stderr, "[native] level file PRBR.DFF not on the disc\n");
                return;
            }
            size_t clump = 0, clumpSize = 0;
            for (size_t i = 0; i + 12u <= data->size(); i += 4u)
            {
                if (readU32(*data, i) == 0x10u && readU32(*data, i + 8u) == 0x1803ffffu)
                {
                    const uint32_t size = readU32(*data, i + 4u);
                    if (size > clumpSize && i + 12u + size <= data->size())
                    {
                        clumpSize = size;
                        clump = i;
                    }
                }
            }
            if (clump == 0u)
            {
                std::fprintf(stderr, "[native] no RenderWare clump in PRBR.DFF\n");
                return;
            }
            size_t geomList = 0, geomListSize = 0;
            for (size_t off = clump + 12u, end = clump + 12u + clumpSize; off + 12u <= end;)
            {
                const uint32_t type = readU32(*data, off);
                const uint32_t size = readU32(*data, off + 4u);
                if (type == 0x1au)
                {
                    geomList = off;
                    geomListSize = size;
                }
                if (size == 0u)
                    break;
                off += 12u + size;
            }
            if (geomList == 0u)
            {
                std::fprintf(stderr, "[native] clump has no geometry list\n");
                return;
            }
            const size_t before = g_levelMeshes.size();
            parseGeometryList(*data, geomList, geomListSize, g_levelMeshes);
            size_t triangles = 0;
            for (const LevelMesh &mesh : g_levelMeshes)
                triangles += mesh.indices.size() / 3u;
            std::fprintf(stderr, "[native] level clump %zu bytes, %zu geometries, %zu triangles\n", clumpSize,
                         g_levelMeshes.size() - before, triangles);

            // The collision clump is wall/room AABBs, not a floor plane: all 47 shapes are boxes
            // with y 0..900. Keep it as an opt-in overlay (CW_NATIVE_COLLISION=1) for comparison.
            static const char kCollisionName[] = "Prison_Breakout_collision";
            if (!g_nativeCollision)
                return;
            size_t namePos = data->size();
            for (size_t i = 0; i + sizeof(kCollisionName) - 1u <= data->size(); ++i)
            {
                if (std::memcmp(data->data() + i, kCollisionName, sizeof(kCollisionName) - 1u) == 0)
                {
                    namePos = i;
                    break;
                }
            }
            if (namePos < data->size())
            {
                const size_t colClump = findClump(*data, namePos);
                if (colClump != 0u)
                {
                    const size_t colSize = readU32(*data, colClump + 4u);
                    size_t colList = 0, colListSize = 0;
                    for (size_t off = colClump + 12u, end = colClump + 12u + colSize; off + 12u <= end;)
                    {
                        const uint32_t type = readU32(*data, off);
                        const uint32_t size = readU32(*data, off + 4u);
                        if (type == 0x1au)
                        {
                            colList = off;
                            colListSize = size;
                        }
                        if (size == 0u)
                            break;
                        off += 12u + size;
                    }
                    if (colList != 0u)
                    {
                        parseGeometryList(*data, colList, colListSize, g_collisionMeshes);
                        size_t colTris = 0;
                        for (const LevelMesh &mesh : g_collisionMeshes)
                            colTris += mesh.indices.size() / 3u;
                        std::fprintf(stderr, "[native] collision clump %zu bytes, %zu geometries, %zu triangles\n",
                                     colSize, g_collisionMeshes.size(), colTris);
                    }
                }
            }
        }

        uint64_t g_nativeFrames = 0;
        uint64_t g_nativeDraws = 0;
        uint64_t g_nativeTris = 0;
        uint64_t g_nativeShotIndex = 0;
        double g_nativeDrawSeconds = 0.0;
        std::chrono::steady_clock::time_point g_lastNativeLog = std::chrono::steady_clock::now();
        // Presented-frame counter for A/B: the overlay callback runs once per shown frame, native
        // on or off, so this is the host presentation rate for both settings.
        uint64_t g_hostFrames = 0;
        std::chrono::steady_clock::time_point g_lastHostLog = std::chrono::steady_clock::now();

        void drawNativeWorldImpl()
        {
            ++g_hostFrames;
            const auto hostNow = std::chrono::steady_clock::now();
            if (std::chrono::duration<double>(hostNow - g_lastHostLog).count() >= 2.0)
            {
                const double elapsed = std::chrono::duration<double>(hostNow - g_lastHostLog).count();
                std::fprintf(stderr, "[host-fps] %.1f fps (native=%d skip=%d)\n", g_hostFrames / elapsed,
                             g_nativeWorld ? 1 : 0, g_nativeSkipGs ? 1 : 0);
                g_lastHostLog = hostNow;
                g_hostFrames = 0;
            }
            if (!g_nativeWorld)
                return;
            if (!g_nativeLevelActive.load(std::memory_order_relaxed))
                return;
            std::vector<DrawItem> items;
            {
                std::lock_guard<std::mutex> lock(g_nativeMutex);
                items.reserve(g_drawItems.size());
                for (const auto &entry : g_drawItems)
                    items.push_back(entry.second);
            }
            if (items.empty() && g_levelMeshes.empty() && g_collisionMeshes.empty())
                return;
            CameraSnapshot snapshot;
            {
                std::lock_guard<std::mutex> lock(g_cameraMutex);
                snapshot = g_cameraSnapshot;
            }
            if (!snapshot.valid)
                return;
            // Front-end and loading cameras sit near the origin (0,0,0 or 0,0,1500); the PRBR cell
            // camera is at about (-2246, 7.8, -1302). Keep the native room off until the camera is
            // actually in the level so it cannot cover the loading screen.
            if (std::fabs(snapshot.eye[0]) + std::fabs(snapshot.eye[1]) + std::fabs(snapshot.eye[2]) < 2000.0f)
                return;
            scanCameraOnce(g_rdram, snapshot.eye);
            scanPointerOnce(g_rdram);
            dumpVu1Once();
            CameraView view;
            const float direction = g_nativeFlip ? -1.0f : 1.0f;
            for (int i = 0; i < 3; ++i)
            {
                view.position[i] = snapshot.eye[i] * g_nativeScale;
                view.target[i] = (snapshot.eye[i] + direction * snapshot.at[i]) * g_nativeScale;
                view.up[i] = snapshot.up[i];
            }
            if (snapshot.viewWindow[1] > 1e-4f && snapshot.viewWindow[1] < 20.0f)
                view.fovy = 2.0f * std::atan(snapshot.viewWindow[1]) * (180.0f / 3.14159265f);
            view.valid = true;

            const auto start = std::chrono::steady_clock::now();
            Camera3D cam = {};
            cam.position = Vector3{view.position[0], view.position[1], view.position[2]};
            cam.target = Vector3{view.target[0], view.target[1], view.target[2]};
            cam.up = Vector3{view.up[0], view.up[1], view.up[2]};
            cam.fovy = view.fovy;
            cam.projection = CAMERA_PERSPECTIVE;

            uint64_t triangles = 0;
            uint64_t levelTriangles = 0;
            auto emit = [&triangles](const float *a, const float *b, const float *c, unsigned char baseR,
                                     unsigned char baseG, unsigned char baseB)
            {
                const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
                const float vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
                float nx = uy * vz - uz * vy;
                float ny = uz * vx - ux * vz;
                float nz = ux * vy - uy * vx;
                const float length = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (length > 1e-12f)
                {
                    nx /= length;
                    ny /= length;
                    nz /= length;
                }
                const float light = 0.35f + 0.65f * std::fabs(ny);
                rlColor4ub(static_cast<unsigned char>(baseR * light),
                           static_cast<unsigned char>(baseG * light),
                           static_cast<unsigned char>(baseB * light), 255);
                rlVertex3f(a[0], a[1], a[2]);
                rlVertex3f(b[0], b[1], b[2]);
                rlVertex3f(c[0], c[1], c[2]);
                ++triangles;
            };
            BeginMode3D(cam);
            rlDisableBackfaceCulling();
            rlBegin(RL_TRIANGLES);
            // The level's static room, already in world space.
            for (const LevelMesh &mesh : g_levelMeshes)
            {
                for (size_t t = 0; t + 2u < mesh.indices.size(); t += 3u)
                {
                    float a[3], b[3], c[3];
                    const uint32_t ia = mesh.indices[t + 0u], ib = mesh.indices[t + 1u], ic = mesh.indices[t + 2u];
                    float pa[3], pb[3], pc[3];
                    for (int i = 0; i < 3; ++i)
                    {
                        pa[i] = mesh.positions[static_cast<size_t>(ia) * 3u + static_cast<size_t>(i)];
                        pb[i] = mesh.positions[static_cast<size_t>(ib) * 3u + static_cast<size_t>(i)];
                        pc[i] = mesh.positions[static_cast<size_t>(ic) * 3u + static_cast<size_t>(i)];
                    }
                    applyLevelTransform(pa, a);
                    applyLevelTransform(pb, b);
                    applyLevelTransform(pc, c);
                    emit(a, b, c, 150, 148, 140);
                    ++levelTriangles;
                }
            }
            uint64_t collisionTriangles = 0;
            for (const LevelMesh &mesh : g_collisionMeshes)
            {
                for (size_t t = 0; t + 2u < mesh.indices.size(); t += 3u)
                {
                    float a[3], b[3], c[3];
                    const uint32_t ia = mesh.indices[t + 0u], ib = mesh.indices[t + 1u], ic = mesh.indices[t + 2u];
                    float pa[3], pb[3], pc[3];
                    for (int i = 0; i < 3; ++i)
                    {
                        pa[i] = mesh.positions[static_cast<size_t>(ia) * 3u + static_cast<size_t>(i)];
                        pb[i] = mesh.positions[static_cast<size_t>(ib) * 3u + static_cast<size_t>(i)];
                        pc[i] = mesh.positions[static_cast<size_t>(ic) * 3u + static_cast<size_t>(i)];
                    }
                    applyLevelTransform(pa, a);
                    applyLevelTransform(pb, b);
                    applyLevelTransform(pc, c);
                    emit(a, b, c, 105, 96, 84);
                    ++collisionTriangles;
                }
            }
            for (const DrawItem &item : items)
            {
                if (!item.mesh || item.mesh->indices.empty())
                    continue;
                const MeshData &mesh = *item.mesh;
                const float *m = item.matrix;
                const size_t vertices = mesh.local.size() / 3u;
                std::vector<float> world(vertices * 3u);
                for (size_t v = 0; v < vertices; ++v)
                {
                    const float x = mesh.local[v * 3u + 0u];
                    const float y = mesh.local[v * 3u + 1u];
                    const float z = mesh.local[v * 3u + 2u];
                    for (int i = 0; i < 3; ++i)
                        world[v * 3u + static_cast<size_t>(i)] =
                            (m[i] * x + m[3 + i] * y + m[6 + i] * z + m[9 + i]) * g_nativeScale;
                }
                const unsigned char baseR = static_cast<unsigned char>(95 + (item.atomic * 37u) % 110u);
                const unsigned char baseG = static_cast<unsigned char>(105 + (item.atomic * 61u) % 100u);
                const unsigned char baseB = static_cast<unsigned char>(115 + (item.atomic * 23u) % 100u);
                const size_t count = mesh.indices.size() / 3u;
                for (size_t t = 0; t < count; ++t)
                {
                    const uint32_t i0 = mesh.indices[t * 3u + 0u];
                    const uint32_t i1 = mesh.indices[t * 3u + 1u];
                    const uint32_t i2 = mesh.indices[t * 3u + 2u];
                    emit(&world[i0 * 3u], &world[i1 * 3u], &world[i2 * 3u], baseR, baseG, baseB);
                }
            }
            rlEnd();
            rlEnableBackfaceCulling();
            EndMode3D();
            const auto end = std::chrono::steady_clock::now();
            const double seconds = std::chrono::duration<double>(end - start).count();
            g_nativeDrawSeconds += seconds;
            g_nativeTris += triangles;
            ++g_nativeFrames;
            ++g_nativeDraws;

            DrawText(TextFormat("native world: %d atomics, %llu level, %llu collision, %llu tris, %.2f ms",
                                static_cast<int>(items.size()),
                                static_cast<unsigned long long>(levelTriangles),
                                static_cast<unsigned long long>(collisionTriangles),
                                static_cast<unsigned long long>(triangles), seconds * 1000.0),
                     12, 12, 20, RAYWHITE);

            if (!g_nativeShot.empty() && (g_nativeDraws % 90u) == 0u)
            {
                char path[512];
                std::snprintf(path, sizeof path, "%s_%04llu.png", g_nativeShot.c_str(),
                              static_cast<unsigned long long>(g_nativeShotIndex++));
                TakeScreenshot(path);
                std::fprintf(stderr, "[native] screenshot %s\n", path);
            }

            const auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration<double>(now - g_lastNativeLog).count() >= 2.0)
            {
                const double elapsed = std::chrono::duration<double>(now - g_lastNativeLog).count();
                const uint64_t frames = std::max<uint64_t>(1ull, g_nativeFrames);
                std::fprintf(stderr,
                             "[native] frames=%llu fps=%.1f atomics=%d level-tris=%llu collision-tris=%llu "
                             "tris=%llu draw=%.2f ms/frame cam=(%.1f %.1f %.1f) fovy=%.1f skip=%d\n",
                             static_cast<unsigned long long>(g_nativeFrames), g_nativeFrames / elapsed,
                             static_cast<int>(items.size()),
                             static_cast<unsigned long long>(levelTriangles),
                             static_cast<unsigned long long>(collisionTriangles),
                             static_cast<unsigned long long>(g_nativeTris / frames),
                             g_nativeDrawSeconds * 1000.0 / static_cast<double>(frames),
                             view.position[0] / g_nativeScale, view.position[1] / g_nativeScale,
                             view.position[2] / g_nativeScale, view.fovy, g_nativeSkipGs ? 1 : 0);
                g_lastNativeLog = now;
                g_nativeFrames = 0;
                g_nativeTris = 0;
                g_nativeDrawSeconds = 0.0;
            }
        }
    }

    void drawNativeWorld()
    {
        drawNativeWorldImpl();
    }

    void installRwWorldWatch(PS2Runtime &runtime, const cw::disc::Disc *disc)
    {
        g_runtime = &runtime;
        const char *native = std::getenv("CW_NATIVE_WORLD");
        g_nativeWorld = native != nullptr && *native != '\0' && *native != '0';
        if (g_nativeWorld)
            loadLevelGeometry(disc);
        const char *skip = std::getenv("CW_NATIVE_SKIP_GS");
        g_nativeSkipGs = skip != nullptr && *skip != '\0' && *skip != '0';
        const char *scale = std::getenv("CW_NATIVE_SCALE");
        if (scale != nullptr && *scale != '\0')
        {
            const float value = static_cast<float>(std::atof(scale));
            if (value > 1e-6f)
                g_nativeScale = value;
        }
        const char *shot = std::getenv("CW_NATIVE_SHOT");
        if (shot != nullptr)
            g_nativeShot = shot;
        const char *axisEnv = std::getenv("CW_NATIVE_AXIS");
        if (axisEnv != nullptr)
            g_levelAxis = std::atoi(axisEnv) & 3;
        const char *flipEnv = std::getenv("CW_NATIVE_FLIP");
        g_nativeFlip = flipEnv != nullptr && *flipEnv != '\0' && *flipEnv != '0';
        const char *matrixEnv = std::getenv("CW_NATIVE_MATRIX");
        if (matrixEnv != nullptr)
        {
            const int n = std::sscanf(matrixEnv,
                                      "%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f",
                                      &g_nativeMatrix[0], &g_nativeMatrix[1], &g_nativeMatrix[2],
                                      &g_nativeMatrix[3], &g_nativeMatrix[4], &g_nativeMatrix[5],
                                      &g_nativeMatrix[6], &g_nativeMatrix[7], &g_nativeMatrix[8],
                                      &g_nativeMatrix[9], &g_nativeMatrix[10], &g_nativeMatrix[11]);
            g_nativeMatrixSet = n == 12;
        }
        const char *scanEnv = std::getenv("CW_NATIVE_SCAN");
        if (scanEnv != nullptr)
        {
            float sx = 0.0f, sy = 0.0f, sz = 0.0f;
            if (std::sscanf(scanEnv, "%f,%f,%f", &sx, &sy, &sz) == 3)
            {
                g_scanPattern[0] = sx;
                g_scanPattern[1] = sy;
                g_scanPattern[2] = sz;
                g_scanPatternSet = true;
                g_nativeScan = true;
            }
            else
            {
                g_nativeScan = *scanEnv != '\0' && *scanEnv != '0';
            }
        }
        const char *ptrEnv = std::getenv("CW_NATIVE_SCANPTR");
        if (ptrEnv != nullptr)
        {
            g_scanPtr = static_cast<uint32_t>(std::strtoul(ptrEnv, nullptr, 16));
            g_scanPtrSet = g_scanPtr != 0u;
        }
        const char *vu1Env = std::getenv("CW_NATIVE_VU1");
        g_nativeVu1 = vu1Env != nullptr && *vu1Env != '\0' && *vu1Env != '0';
        const char *offset = std::getenv("CW_NATIVE_OFFSET");
        if (offset != nullptr)
        {
            std::sscanf(offset, "%f,%f,%f", &g_levelOffset[0], &g_levelOffset[1], &g_levelOffset[2]);
        }
        else
        {
            // PRBR's room clump is authored around the cell origin; the game places it at this
            // world point (the camera position at the cell). A per-level lookup is the next step.
            g_levelOffset[0] = -2246.0f;
            g_levelOffset[1] = 0.0f;
            g_levelOffset[2] = -1302.0f;
        }
        std::fprintf(stderr, "[native] level offset %.1f %.1f %.1f\n", g_levelOffset[0], g_levelOffset[1],
                     g_levelOffset[2]);
        const char *dmaDir = std::getenv("CW_DMA_DUMP");
        if (dmaDir != nullptr)
            g_dmaDumpDir = dmaDir;
        const char *collision = std::getenv("CW_NATIVE_COLLISION");
        g_nativeCollision = collision != nullptr && *collision != '\0' && *collision != '0';
        std::fprintf(stderr, "[native] world draw %s (CW_NATIVE_WORLD), skip-gs=%d, scale=%.5f, dma-dump=%s\n",
                     g_nativeWorld ? "on" : "off", g_nativeSkipGs ? 1 : 0, g_nativeScale,
                     g_dmaDumpDir.empty() ? "(off)" : g_dmaDumpDir.c_str());
        g_originalAtomic = runtime.lookupFunction(kAllAtomic);
        g_originalSector = runtime.lookupFunction(kAllSector);
        g_originalIm3d = runtime.lookupFunction(kAllIm3d);
        if (g_originalAtomic)
            runtime.replaceFunction(kAllAtomic, atomicHook);
        if (g_originalSector)
            runtime.replaceFunction(kAllSector, sectorHook);
        if (g_originalIm3d)
            runtime.replaceFunction(kAllIm3d, im3dHook);
        for (int i = 0; i < 4; ++i)
            g_originalNative[i] = runtime.lookupFunction(kNative[i]);
        if (g_originalNative[0])
            runtime.replaceFunction(kNative[0], nativeHook<0>);
        if (g_originalNative[1])
            runtime.replaceFunction(kNative[1], nativeHook<1>);
        if (g_originalNative[2])
            runtime.replaceFunction(kNative[2], nativeHook<2>);
        if (g_originalNative[3])
            runtime.replaceFunction(kNative[3], nativeHook<3>);
        g_originalWorldInstance = runtime.lookupFunction(kWorldSectorInstance);
        g_originalWorldRender = runtime.lookupFunction(kWorldSectorRender);
        if (g_originalWorldInstance)
            runtime.replaceFunction(kWorldSectorInstance, worldInstanceHook);
        if (g_originalWorldRender)
            runtime.replaceFunction(kWorldSectorRender, worldRenderHook);
        g_originalWorldStream = runtime.lookupFunction(kWorldStreamRead);
        if (g_originalWorldStream)
            runtime.replaceFunction(kWorldStreamRead, worldStreamHook);
        g_originalWorldEntry = runtime.lookupFunction(kRpWorldRender);
        if (g_originalWorldEntry)
            runtime.replaceFunction(kRpWorldRender, worldEntryHook);
        for (int i = 0; i < 8; ++i)
            g_originalProbe[i] = runtime.lookupFunction(kProbeAddresses[i]);
        if (g_originalProbe[0])
            runtime.replaceFunction(kProbeAddresses[0], probeHook<0>);
        if (g_originalProbe[1])
            runtime.replaceFunction(kProbeAddresses[1], probeHook<1>);
        if (g_originalProbe[2])
            runtime.replaceFunction(kProbeAddresses[2], probeHook<2>);
        if (g_originalProbe[3])
            runtime.replaceFunction(kProbeAddresses[3], probeHook<3>);
        if (g_originalProbe[4])
            runtime.replaceFunction(kProbeAddresses[4], probeHook<4>);
        if (g_originalProbe[5])
            runtime.replaceFunction(kProbeAddresses[5], probeHook<5>);
        if (g_originalProbe[6])
            runtime.replaceFunction(kProbeAddresses[6], probeHook<6>);
        if (g_originalProbe[7])
            runtime.replaceFunction(kProbeAddresses[7], probeHook<7>);
        g_originalCamera = runtime.lookupFunction(kGetCamera);
        if (g_originalCamera)
            runtime.replaceFunction(kGetCamera, cameraHook);
        g_originalRwCameraBegin = runtime.lookupFunction(kRwCameraBeginUpdate);
        if (g_originalRwCameraBegin)
            runtime.replaceFunction(kRwCameraBeginUpdate, rwCameraBeginHook);
        g_originalLoadLevel = runtime.lookupFunction(kLoadLevel);
        if (g_originalLoadLevel)
            runtime.replaceFunction(kLoadLevel, loadLevelHook);
        g_originalFrameTranslate = runtime.lookupFunction(kRwFrameTranslate);
        if (g_originalFrameTranslate)
            runtime.replaceFunction(kRwFrameTranslate, frameTranslateHook);
        g_originalMatrixTranslate = runtime.lookupFunction(kRwMatrixTranslate);
        if (g_originalMatrixTranslate)
            runtime.replaceFunction(kRwMatrixTranslate, matrixTranslateHook);
        g_originalFrameUpdateObjects = runtime.lookupFunction(kRwFrameUpdateObjects);
        if (g_originalFrameUpdateObjects)
            runtime.replaceFunction(kRwFrameUpdateObjects, frameUpdateObjectsHook);
        g_originalFrameGetLTM = runtime.lookupFunction(kRwFrameGetLTM);
        if (g_originalFrameGetLTM)
            runtime.replaceFunction(kRwFrameGetLTM, frameGetLTMHook);
        g_originalMatrixMultiply = runtime.lookupFunction(kRwMatrixMultiply);
        if (g_originalMatrixMultiply)
            runtime.replaceFunction(kRwMatrixMultiply, matrixMultiplyHook);
        g_originalDmaSend = runtime.lookupFunction(kSceDmaSend);
        if (g_originalDmaSend)
            runtime.replaceFunction(kSceDmaSend, dmaSendHook);
        g_originalDmaSendN = runtime.lookupFunction(kSceDmaSendN);
        if (g_originalDmaSendN)
            runtime.replaceFunction(kSceDmaSendN, dmaSendNHook);
        std::fprintf(stderr,
                     "[rw-world] watching all-atomic=%d sector=%d im3d=%d native=%d world=%d world-stream=%d "
                     "world-entry=%d probes=%d/%d/%d/%d/%d/%d/%d/%d camera=%d dma=%d/%d\n",
                     g_originalAtomic != nullptr, g_originalSector != nullptr, g_originalIm3d != nullptr,
                     g_originalNative[0] != nullptr,
                     g_originalWorldInstance != nullptr && g_originalWorldRender != nullptr,
                     g_originalWorldStream != nullptr, g_originalWorldEntry != nullptr,
                     g_originalProbe[0] != nullptr, g_originalProbe[1] != nullptr, g_originalProbe[2] != nullptr,
                     g_originalProbe[3] != nullptr, g_originalProbe[4] != nullptr, g_originalProbe[5] != nullptr,
                     g_originalProbe[6] != nullptr, g_originalProbe[7] != nullptr, g_originalCamera != nullptr,
                     g_originalDmaSend != nullptr, g_originalDmaSendN != nullptr);
    }

    void writeRwWorldSummary(std::FILE *out)
    {
        for (const DmaRecord &record : g_dmaRecords)
        {
            std::fprintf(out, "[dma] total chan=%08x payload=%08x size=%u chain=%d calls=%llu\n", record.chan,
                         record.payload, record.size, record.chain ? 1 : 0,
                         static_cast<unsigned long long>(record.calls));
        }
        std::fprintf(out,
                     "[rw-world] total: %llu atomics, %llu sectors, %llu im3d, %llu native, %llu world-instances, "
                     "%llu world-renders, %llu world-entries, probes "
                     "%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu\n",
                     static_cast<unsigned long long>(g_atomicsReported.load()),
                     static_cast<unsigned long long>(g_sectorsReported.load()),
                     static_cast<unsigned long long>(g_im3dReported.load()),
                     static_cast<unsigned long long>(g_nativeReported.load()),
                     static_cast<unsigned long long>(g_worldInstancesReported.load()),
                     static_cast<unsigned long long>(g_worldRendersReported.load()),
                     static_cast<unsigned long long>(g_worldEntriesReported.load()),
                     static_cast<unsigned long long>(g_probeReported[0].load()),
                     static_cast<unsigned long long>(g_probeReported[1].load()),
                     static_cast<unsigned long long>(g_probeReported[2].load()),
                     static_cast<unsigned long long>(g_probeReported[3].load()),
                     static_cast<unsigned long long>(g_probeReported[4].load()),
                     static_cast<unsigned long long>(g_probeReported[5].load()),
                     static_cast<unsigned long long>(g_probeReported[6].load()),
                     static_cast<unsigned long long>(g_probeReported[7].load()));
    }

    bool nativeWorldEnabled()
    {
        return g_nativeWorld;
    }
}
