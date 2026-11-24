// See scene_capture.h. Struct offsets are RenderWare 3.5/3.6 PS2 (sky2) layouts from the SDK
// headers in refs/rwsdk-3.5-ps2/rwsdk/include/sky2 (32-bit pointers, RwMatrix 16-byte aligned):
//
//   RwFrame     +0x04 parent, +0x10 modelling matrix, +0x50 LTM (world) matrix
//   RwCamera    +0x04 frame, +0x20 view matrix, +0x60 frame buffer raster, +0x68 view window,
//               +0x78 view offset, +0x80 near, +0x84 far, +0x88 fog plane
//   RpAtomic    +0x04 frame, +0x18 geometry, +0x2C world bounding sphere, +0x3C clump,
//               +0x48 render callback, +0x6C pipeline
//   RpGeometry  +0x08 flags, +0x10 triangles, +0x14 vertices, +0x18 morph targets,
//               +0x1C texture coordinate sets, +0x20 materials, +0x24 material count, +0x54 mesh
//   RpMaterial  +0x00 texture, +0x04 colour, +0x08 pipeline
//   RwTexture   +0x00 raster, +0x10 name[32]
//   RwRaster    +0x0C width, +0x10 height, +0x14 depth, +0x20 type, +0x23 format
//   RpWorldSector +0x50 bounding box, +0x80 mesh, +0x84 pipeline, +0x8A vertices, +0x8C polygons
//
// Records:
//   1 camera begin: u64 frame, u32 camera, u32 raster, i32 raster w, h, f32 view[16], f32 ltm[16],
//                   f32 window[2], f32 offset[2], f32 near, far, fog, (version 4) u32 projection
//                   (RwCamera +0x14: 1 perspective, 2 parallel: the pause menu and front end)
//   2 camera end:   u64 frame, u32 camera
//   3 atomic:       u32 atomic, geometry, frame, clump, pipeline, render callback,
//                   f32 ltm[16], f32 sphere[4],
//                   (version 2) u32 render states [8]: z test, z write, src blend, dest blend,
//                   vertex alpha, fog enable, fog colour, cull mode (RwRenderState 6, 8, 10,
//                   11, 12, 14, 15, 20) as the game last set them,
//                   u32 plugin words [16]: the atomic's plugin data after the struct (+0x70),
//                   where RpSkin keeps the atomic's RpHAnimHierarchy pointer,
//                   (version 4) u32 n, then n material colours (RwRGBA) as they are now,
//                   then n texture rasters (0 without a texture)
//   4 sector:       u32 sector, mesh, pipeline, u32 vertices, polygons, f32 bbox[6]
//   5 geometry:     u32 geometry, flags, triangles, vertices, morph targets, texture sets, mesh,
//                   u32 materials n, then n x { u32 material, texture, colour, raster,
//                   i32 w, h, depth, u8 type, format, pad[2], char name[32] }
//   6 caller:       u32 address, u32 return address of an atomic render (first time each caller
//                   is seen), for finding atomics drawn outside the default callback
//   8 im2d:         (version 3) u64 frame, u32 camera update index, primitive type, vertices,
//                   indices, texture raster (render state 1), render states [8] as in 3,
//                   then RwIm2DVertex[vertices] (sky2: 64 bytes: x, y, z, camera z, u, v,
//                   recipZ, pad, colour r g b a as floats, normal, pad), then u16 indices,
//                   then (version 4) i32 CameraFilter blend (-1 outside a filter; 3 subtractive)
//                   (Im2DRenderTriangle: a triangle list of three indices, the loading bar)
//   9 raster:       (version 3) u32 raster, then 0x100 bytes from the raster (RwRaster and the
//                   sky2 extension after it), the first time a raster is seen in an im2d draw
//   10 texture:     (version 3) u32 texture, raster, char name[32]: each texture as
//                   RwTexDictionaryAddTexture adds it (written whether or not a frame is
//                   captured), so a raster in an im2d draw can be named
//   7 hierarchy:    (version 2) u64 frame, u32 hierarchy, flags, nodes, parent frame,
//                   f32 parent frame LTM[16], f32 node matrices[16 x nodes]: each
//                   RpHAnimHierarchyUpdateMatrices of a captured frame, after it ran
//                   (RpHAnimHierarchy: +0 flags, +4 numNodes, +8 pMatrixArray, +0x14 parentFrame)
//   11 lights:      (version 4) u64 frame, u32 world, u32 count, then count x { u32 light, u8 type,
//                   u8 flags, u16 pad, f32 radius, f32 colour rgba, f32 minus cos angle,
//                   f32 frame LTM[16] }: the world's lights (RpWorld +0x34 local and +0x3C
//                   directional lists, linked through RpLight +0x34), written before an atomic
//                   whenever they differ from the last record of the frame. RpLight: +0x01 type,
//                   +0x02 flags, +0x04 frame, +0x14 radius, +0x18 colour, +0x28 minusCosAngle.
//   14 im3d:        (version 4) u64 frame, u32 camera update index, primitive type, transform flags,
//                   vertices, indices, texture raster (render state 1), render states [8] as in 3,
//                   f32 matrix[16] (the RwIm3DTransform LTM, identity without one), then
//                   RwIm3DVertex[vertices] (sky2: 36 bytes: position, RwRGBA, normal, u, v), then
//                   u16 indices, then u32 Im3DHandler blend (0 opaque, 1 alpha, 2 additive,
//                   3 subtractive, 4 none): one per RwIm3DRender(Indexed)Primitive of a captured camera update
//                   (blood and bullet decals, lines, effects the game draws in immediate mode)
//   15 frame flags: (version 4) u64 frame, u32 flags (1: a Bink movie plays), at the frame's first
//                   captured camera update
//   13 file:        (version 4) u32 0, then the disc path of a .DFF the game opened (written
//                   whether or not a frame is captured): the live renderer loads it (R5)
//   12 ptank:       (version 4) u64 frame, u32 atomic, u32 max particles, active particles,
//                   structure form, then RpPTankData (0xF0 bytes: data, clusters[9] {data,
//                   stride}, user data, format {clusters, stride, flags}, src and dest blend,
//                   vertex alpha, constant centre, size, rotation, colour, vertex colours, UVs,
//                   matrix), then per cluster in use { u32 index, u32 element bytes, the
//                   elements of the active particles }. Written before the PTank atomic's record
//                   3. The extension pointer is at atomic + _rpPTankAtomicDataOffset ($gp + 0x21F0,
//                   from RpPTankAtomicLock 0x00459430); RpPTankData is at extension + 0x50.
//   16 clear:       (version 4) u64 frame, u32 camera, u32 mode (1 image, 2 depth): an
//                   RwCameraClear in a captured frame; it belongs to the next camera update
//   19 vu lights:   (version 4) u64 frame, u32 atomic, u32 first qword (0x3d6), u32 qwords (26),
//                   then the qwords: VU1 data memory 0x3d6 to 0x3ef as the atomic's VU1 programs
//                   find it, written after the atomic rendered when it differs from the last
//                   record of the frame. The rooms' program (custom A) lights from the game's
//                   own block there (FUN_003ec3b0, sent from PortalRender: counts at 0x3d6 (x all,
//                   y directional, z point lights), ambient at 0x3d7, then three qwords a light,
//                   point lights first: colour; world position or direction, w radius; the same
//                   in the room's space), but RenderWare's light block (0x3d0 on, from
//                   PS2AllNodeBody through openVU1SetupPktNew) overwrites part of it whenever an
//                   atomic between them is lit, so the record is a copy of VU1 memory kept by
//                   following both writers in DMA order, not the game's light list.

#include "scene_capture.h"

#include "movie_skip.h"
#include "recorder.h"

#include "../cwasset/scene_ring.h"

#include "ps2_runtime.h"
#include "runtime/frame_dump.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <chrono>
#include <vector>

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kRwCameraBeginUpdate = 0x00413990u;
        constexpr uint32_t kRwCameraEndUpdate = 0x004139b0u;
        constexpr uint32_t kAtomicDefaultRender = 0x004448c0u;
        constexpr uint32_t kRpWorldSectorRender = 0x0044cc80u;
        // The sky2 RwDevice (static, returned by _rwDeviceGetHandle 0x0042b8e0 as 0x00679da8)
        // has fpRenderStateSet at +0x10: RwRenderStateSet calls through it.
        constexpr uint32_t kSkyRenderStateSet = 0x00420d38u;
        constexpr uint32_t kRpHAnimHierarchyUpdateMatrices = 0x003fe360u;
        constexpr uint32_t kMaxNodes = 128u;
        constexpr int kStates[8] = {6, 8, 10, 11, 12, 14, 15, 20};
        // The sky2 Im2D functions, from the engine's open-device copy at 0x007b7f90 (RwGlobals at
        // 0x007b7f80, found at run time by scanning RAM for the render-state setter's address):
        // fpIm2DRenderPrimitive and fpIm2DRenderIndexedPrimitive.
        constexpr uint32_t kIm2DRenderPrimitive = 0x004371a8u;
        constexpr uint32_t kIm2DRenderIndexedPrimitive = 0x00437218u;
        // fpIm2DRenderTriangle (vertices, count, i1, i2, i3): one triangle of a vertex array. The
        // loading screen's progress bar (0x00304300) is drawn with it, two calls per quad, and
        // nothing else seen uses it. Written as a three-index triangle list (record 8).
        constexpr uint32_t kIm2DRenderTriangle = 0x00437148u;
        constexpr uint32_t kMaxIm2DVertices = 4096u;
        constexpr uint32_t kRwTexDictionaryAddTexture = 0x0041b0a0u;
        constexpr uint32_t kMaxMaterials = 64u;
        constexpr uint32_t kRpWorldAddLight = 0x0044f558u;
        constexpr uint32_t kRwIm3DTransform = 0x0043a538u;
        constexpr uint32_t kRwIm3DRenderIndexedPrimitive = 0x00439e60u;
        constexpr uint32_t kRwIm3DRenderPrimitive = 0x00439ff0u;
        constexpr uint32_t kMaxIm3DVertices = 8192u;
        constexpr uint32_t kIm3DHandlerBlend = 0x0072C22Cu;
        // CameraFilter's draw (called from CameraFilter::HandleEvents 0x002529b8): the same blend
        // switch as Im3DHandler, on its own field at +0x54; 3 is the frame minus the filter (GS
        // ALPHA 0xA1 set directly). BIO1's huts are darkened by a white grid at alpha 96 so.
        constexpr uint32_t kCameraFilterDraw = 0x00252b00u;
        constexpr uint32_t kMaxLights = 64u;
        // The VU1 light area (record 19). openVU1SetupPktNew(matrix, lights, qwords) copies
        // PS2AllNodeBody's light buffer (VIF codes: STCYCL, UNPACK V4-32 to 0x3d0 + n) into the
        // packet; FUN_003ec3b0(ambient, directional[8], point[8]) writes its own CNT packet
        // (UNPACK to 0x3d6) and leaves the DMA write pointer (0x00720188) after it.
        constexpr uint32_t kOpenVU1SetupPktNew = 0x00434508u;
        constexpr uint32_t kGameLightUpload = 0x003ec3b0u;
        constexpr uint32_t kDmaWritePointer = 0x00720188u;
        constexpr uint32_t kVuShadowFirst = 0x3c0u, kVuShadowQwords = 0x40u;
        constexpr uint32_t kVuLightsFirst = 0x3d6u, kVuLightsQwords = 0x3f0u - 0x3d6u;
        constexpr uint32_t kMaxParticles = 4096u;
        // RpPTankData cluster index -> data flag and element size (rpptank.h, RPPTANKSIZE*).
        constexpr uint32_t kPTankFlag[9] = {0x1, 0x8, 0x10, 0x4, 0x2, 0x40, 0x20, 0x80, 0x100};
        constexpr uint32_t kPTankBytes[9] = {12, 64, 12, 8, 4, 16, 4, 16, 32};

        PS2Runtime::RecompiledFunction g_begin = nullptr, g_end = nullptr, g_atomic = nullptr, g_sector = nullptr,
                                       g_state = nullptr, g_hanim = nullptr, g_im2d = nullptr,
                                       g_im2dIndexed = nullptr, g_im2dTriangle = nullptr, g_txdRead = nullptr, g_addLight = nullptr,
                                       g_im3dTransform = nullptr, g_im3dIndexed = nullptr, g_im3dPrimitive = nullptr;
        // The batch the last RwIm3DTransform set up, for the render calls that follow it.
        struct Im3DBatch
        {
            uint32_t vertices = 0, count = 0, flags = 0;
            float ltm[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            bool valid = false;
        } g_im3d3;
        uint64_t g_im3dDraws = 0;
        int32_t g_filterBlend = -1; // the CameraFilter blend while its draw runs, else -1
        PS2Runtime::RecompiledFunction g_filterDraw = nullptr;
        uint32_t g_world = 0;               // the RpWorld lights were last added to
        uint32_t g_ptankOffsetAddress = 0;  // $gp + 0x21F0: _rpPTankAtomicDataOffset
        std::vector<uint8_t> g_lastLights;  // the last record 11 body of this frame (without the frame)
        // VU1 data memory 0x3c0 to 0x3ff as the light writers left it, in DMA order (record 19).
        uint8_t g_vu[kVuShadowQwords * 16] = {};
        uint8_t g_lastVu[kVuLightsQwords * 16] = {};
        bool g_lastVuValid = false; // a record 19 was written this frame
        uint64_t g_vuWrites = 0, g_vuSkipped = 0;
        PS2Runtime::RecompiledFunction g_openSetup = nullptr, g_gameLights = nullptr;
        uint64_t g_ptanks = 0;
        uint32_t g_cameraUpdates = 0; // camera updates so far this frame
        std::unordered_set<uint32_t> g_rasters;
        uint32_t g_states[32] = {};
        std::mutex g_mutex;
        std::FILE *g_file = nullptr;
        // R5: the live ring (scene_ring.h): assets appended, each frame's records collected
        // and published when the next frame's first record arrives.
        cw::ring::Mapping g_ring;
        std::vector<uint8_t> g_frameRecords;
        uint64_t g_frameRecordsFrame = ~0ull;
        uint64_t g_ringSequence = 0, g_ringOversize = 0;
        void (*g_firstFrameHook)() = nullptr; // run once, after the first frame is published
        bool g_hooked = false;

        void publishFrame()
        {
            cw::ring::Header *h = g_ring.header();
            if (!h || g_frameRecords.empty())
                return;
            if (g_frameRecords.size() > h->slotBytes)
            {
                ++g_ringOversize;
                g_frameRecords.clear();
                return;
            }
            const uint64_t sequence = ++g_ringSequence;
            const uint32_t index = static_cast<uint32_t>(sequence % h->slots);
            cw::ring::Slot &slot = h->slot[index];
            slot.seq.store(2 * sequence + 1, std::memory_order_release);
            std::atomic_thread_fence(std::memory_order_release);
            std::memcpy(cw::ring::slotData(h, index), g_frameRecords.data(), g_frameRecords.size());
            slot.frame = g_frameRecordsFrame;
            slot.bytes = g_frameRecords.size();
            slot.publishedMicros = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
            slot.seq.store(2 * sequence + 2, std::memory_order_release);
            h->latest.store(sequence, std::memory_order_release);
            g_frameRecords.clear();
            if (sequence == 1 && g_firstFrameHook)
                g_firstFrameHook();
        }

        // One record to the ring. Called with g_mutex held.
        void ringRecord(uint32_t type, const uint8_t *payload, size_t size)
        {
            cw::ring::Header *h = g_ring.header();
            if (!h)
                return;
            const uint32_t head[2] = {type, static_cast<uint32_t>(size)};
            if (cw::ring::isAsset(type))
            {
                const uint64_t used = h->assetsUsed.load(std::memory_order_relaxed);
                if (used + 8 + size > h->assetBytes)
                {
                    h->assetsDropped.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                uint8_t *at = cw::ring::assets(h) + used;
                std::memcpy(at, head, 8);
                std::memcpy(at + 8, payload, size);
                h->assetsUsed.store(used + 8 + size, std::memory_order_release);
                return;
            }
            if (gameFrames() != g_frameRecordsFrame)
            {
                publishFrame();
                g_frameRecordsFrame = gameFrames();
            }
            const auto *b = reinterpret_cast<const uint8_t *>(head);
            g_frameRecords.insert(g_frameRecords.end(), b, b + 8);
            g_frameRecords.insert(g_frameRecords.end(), payload, payload + size);
        }
        unsigned g_every = 1;
        bool g_active = false; // inside a captured frame's camera update
        // Geometry addresses written, with a signature of what was there: a level load frees
        // geometries and puts others at the same addresses, so a changed signature writes the
        // record again (the reader then keys the new one apart, cwasset.cpp).
        std::unordered_map<uint32_t, uint64_t> g_geometries;
        std::unordered_set<uint32_t> g_callers;
        std::unordered_set<uint32_t> g_frameHierarchies; // written at render time this frame
        void writeHierarchy(const uint8_t *rdram, uint32_t hierarchy);
        uint64_t g_atomics = 0, g_sectors = 0, g_cameras = 0;

        uint32_t rd32(const uint8_t *rdram, uint32_t address)
        {
            const uint8_t *p = getConstMemPtr(const_cast<uint8_t *>(rdram), address);
            uint32_t v = 0;
            if (p && address != 0u)
                std::memcpy(&v, p, 4);
            return v;
        }

        void rdBytes(const uint8_t *rdram, uint32_t address, void *out, size_t n)
        {
            const uint8_t *p = getConstMemPtr(const_cast<uint8_t *>(rdram), address);
            if (p && address != 0u)
                std::memcpy(out, p, n);
            else
                std::memset(out, 0, n);
        }

        struct Writer
        {
            std::vector<uint8_t> bytes;
            void u32(uint32_t v) { put(&v, 4); }
            void u64(uint64_t v) { put(&v, 8); }
            void put(const void *p, size_t n)
            {
                const auto *b = static_cast<const uint8_t *>(p);
                bytes.insert(bytes.end(), b, b + n);
            }
            void mem(const uint8_t *rdram, uint32_t address, size_t n)
            {
                const size_t at = bytes.size();
                bytes.resize(at + n);
                rdBytes(rdram, address, bytes.data() + at, n);
            }
            void emit(uint32_t type)
            {
                if (g_ring.isOpen())
                    ringRecord(type, bytes.data(), bytes.size());
                if (!g_file)
                    return;
                const uint32_t head[2] = {type, static_cast<uint32_t>(bytes.size())};
                std::fwrite(head, 4, 2, g_file);
                std::fwrite(bytes.data(), 1, bytes.size(), g_file);
            }
        };

        bool capturing()
        {
            return (g_file || g_ring.isOpen()) && g_every != 0u && gameFrames() % g_every == 0u;
        }

        void writeGeometry(const uint8_t *rdram, uint32_t geometry)
        {
            if (geometry == 0u)
                return;
            uint64_t signature = 1469598103934665603ull;
            auto mix = [&signature](uint32_t v) { signature = (signature ^ v) * 1099511628211ull; };
            for (uint32_t o : {0x08u, 0x10u, 0x14u, 0x20u, 0x24u})
                mix(rd32(rdram, geometry + o));
            {
                const uint32_t materials = rd32(rdram, geometry + 0x20u);
                const uint32_t n = std::min(rd32(rdram, geometry + 0x24u), kMaxMaterials);
                for (uint32_t i = 0; i < n; ++i)
                {
                    const uint32_t material = rd32(rdram, materials + i * 4u);
                    mix(material);
                    mix(material ? rd32(rdram, material) : 0u); // its texture
                }
            }
            if (const auto it = g_geometries.find(geometry); it != g_geometries.end() && it->second == signature)
                return;
            g_geometries[geometry] = signature;
            Writer w;
            w.u32(geometry);
            w.mem(rdram, geometry + 0x08u, 4);  // flags
            w.mem(rdram, geometry + 0x10u, 16); // triangles, vertices, morph targets, texture sets
            w.u32(rd32(rdram, geometry + 0x54u));
            const uint32_t list = rd32(rdram, geometry + 0x20u);
            uint32_t count = rd32(rdram, geometry + 0x24u);
            if (count > kMaxMaterials)
                count = kMaxMaterials;
            w.u32(count);
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t material = rd32(rdram, list + i * 4u);
                const uint32_t texture = rd32(rdram, material);
                const uint32_t raster = texture ? rd32(rdram, texture) : 0u;
                w.u32(material);
                w.u32(texture);
                w.u32(rd32(rdram, material + 0x04u));
                w.u32(raster);
                w.mem(rdram, raster + 0x0Cu, 12); // width, height, depth
                uint8_t typeFormat[4] = {};
                if (raster)
                {
                    rdBytes(rdram, raster + 0x20u, &typeFormat[0], 1);
                    rdBytes(rdram, raster + 0x23u, &typeFormat[1], 1);
                }
                w.put(typeFormat, 4);
                char name[32] = {};
                if (texture)
                    rdBytes(rdram, texture + 0x10u, name, sizeof name);
                name[31] = '\0';
                w.put(name, sizeof name);
            }
            w.emit(5);
        }

        void im2dWrite(const uint8_t *rdram, uint32_t prim, uint32_t vertices, uint32_t count, uint32_t indices,
                       uint32_t numIndices, const uint16_t *hostIndices = nullptr)
        {
            if (!capturing() || count == 0u || count > kMaxIm2DVertices || numIndices > 3u * kMaxIm2DVertices)
                return;
            const uint32_t raster = g_states[1];
            if (raster && g_rasters.insert(raster).second)
            {
                Writer r;
                r.u32(raster);
                r.mem(rdram, raster, 0x100);
                r.emit(9);
            }
            Writer w;
            w.u64(gameFrames());
            w.u32(g_cameraUpdates ? g_cameraUpdates - 1u : 0u);
            w.u32(prim);
            w.u32(count);
            w.u32(numIndices);
            w.u32(raster);
            for (int st : kStates)
                w.u32(g_states[st]);
            w.mem(rdram, vertices, 64u * count);
            if (hostIndices)
                w.put(hostIndices, 2u * numIndices);
            else if (numIndices)
                w.mem(rdram, indices, 2u * numIndices);
            w.u32(static_cast<uint32_t>(g_filterBlend)); // version 4: CameraFilter blend, or -1
            w.emit(8);
        }

        // RwIm3DTransform(vertices, count, ltm, flags): remembers the batch (the vertices stay the
        // game's until RwIm3DEnd).
        void im3dTransformHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_im3d3.vertices = getRegU32(ctx, 4);
                g_im3d3.count = getRegU32(ctx, 5);
                const uint32_t ltm = getRegU32(ctx, 6);
                g_im3d3.flags = getRegU32(ctx, 7);
                static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
                if (ltm)
                    rdBytes(rdram, ltm, g_im3d3.ltm, 64);
                else
                    std::memcpy(g_im3d3.ltm, identity, 64);
                g_im3d3.valid = g_im3d3.count > 0u && g_im3d3.count <= kMaxIm3DVertices;
            }
            g_im3dTransform(rdram, ctx, runtime);
        }

        void im3dWrite(const uint8_t *rdram, uint32_t prim, uint32_t indices, uint32_t numIndices)
        {
            if (!g_active || !g_im3d3.valid || numIndices > 3u * kMaxIm3DVertices)
                return;
            ++g_im3dDraws;
            Writer w;
            w.u64(gameFrames());
            w.u32(g_cameraUpdates ? g_cameraUpdates - 1u : 0u);
            w.u32(prim);
            w.u32(g_im3d3.flags);
            w.u32(g_im3d3.count);
            w.u32(numIndices);
            w.u32(g_states[1]);
            for (int st : kStates)
                w.u32(g_states[st]);
            w.put(g_im3d3.ltm, 64);
            w.mem(rdram, g_im3d3.vertices, 36u * g_im3d3.count);
            if (numIndices)
                w.mem(rdram, indices, 2u * numIndices);
            // Im3DHandler's blend (HandleEvents 0x00247b40 switches on the u32 at 0x0072C22C): 0
            // ONE/ZERO, 1 alpha, 2 additive, 3 subtractive (GS ALPHA 0xA1 set directly, FIX 0x80:
            // the frame minus the decal, BIO1's cyan blood textures), 4 ZERO/ONE.
            w.u32(rd32(rdram, kIm3DHandlerBlend));
            w.emit(14);
        }

        void im3dIndexedHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                im3dWrite(rdram, getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6));
            }
            g_im3dIndexed(rdram, ctx, runtime);
        }

        void im3dPrimitiveHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                im3dWrite(rdram, getRegU32(ctx, 4), 0u, 0u);
            }
            g_im3dPrimitive(rdram, ctx, runtime);
        }

        // Record 16: RwCameraClear(camera, colour, mode) in a captured frame. The HUD's weapon and gas
        // mask passes (CHUDWeapon, CHUDGasMask, CHUDScope) clear the depth buffer (mode 2) before
        // they draw, so their models are not hidden by the world: BIO2's hazmat visor and scope.
        constexpr uint32_t kRwCameraClear = 0x004139d0u;
        // RwRasterRenderScaled (raster, rect): a raster drawn straight to the screen, not through
        // Im2D. The level loading and briefing pictures are six such tiles (32-bit texture rasters
        // with no dictionary name), so their pixels are captured: record 17 (an asset) when a
        // raster's pixels are new or changed, record 18 for each draw in a captured frame. The
        // raster's pixel pointer (+0x04) leads straight to its RGBA rows (stride +0x18), alpha 0x80
        // for opaque, with the GIF upload header in the 0x100 bytes before them.
        // CW_LOG_RASTER_RENDER=1 also logs the calls.
        constexpr uint32_t kRwRasterRenderScaled = 0x00417d90u;
        PS2Runtime::RecompiledFunction g_rasterRenderScaled = nullptr;
        struct RasterSeen
        {
            uint64_t signature = 0;
            uint32_t serial = 0;
        };
        std::unordered_map<uint32_t, RasterSeen> g_rasterSeen;
        // The game draws a picture on two frames (once into each display buffer) and leaves it on
        // screen while it loads or waits for a button, so the last frame's picture draws are kept
        // and written again into each captured frame until an atomic renders.
        struct PictureDraw
        {
            uint32_t raster, serial;
            uint32_t rect[4];
        };
        std::vector<PictureDraw> g_pictures;
        uint64_t g_pictureFrame = ~0ull;
        uint64_t g_atomicRenders = 0, g_rendersAtPictures = 0;

        void writePicture(const PictureDraw &d)
        {
            Writer w;
            w.u64(gameFrames());
            w.u32(d.raster);
            w.u32(d.serial);
            for (uint32_t v : d.rect)
                w.u32(v);
            w.emit(18);
        }

        void rasterRenderScaledHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t raster = getRegU32(ctx, 4), rect = getRegU32(ctx, 5);
            if (raster && rect)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                const uint32_t w = rd32(rdram, raster + 0x0Cu), h = rd32(rdram, raster + 0x10u);
                const uint32_t stride = rd32(rdram, raster + 0x18u), pixels = rd32(rdram, raster + 0x04u);
                const uint8_t *fmt = getConstMemPtr(rdram, raster + 0x23u);
                const uint8_t format = fmt ? *fmt : 0u;
                if ((g_file || g_ring.isOpen()) && (format == 0x05u || format == 0x06u) && pixels && w && h &&
                    w <= 1024u && h <= 1024u && stride >= 4u * w)
                {
                    uint64_t signature = 1469598103934665603ull;
                    auto mix = [&signature](uint32_t v) { signature = (signature ^ v) * 1099511628211ull; };
                    mix(w);
                    mix(h);
                    mix(pixels);
                    for (uint32_t i = 0; i < w * h; i += 61u)
                        mix(rd32(rdram, pixels + (i / w) * stride + (i % w) * 4u));
                    RasterSeen &seen = g_rasterSeen[raster];
                    if (seen.signature != signature)
                    {
                        seen.signature = signature;
                        ++seen.serial;
                        Writer px;
                        px.u32(raster);
                        px.u32(w);
                        px.u32(h);
                        px.u32(seen.serial);
                        for (uint32_t y = 0; y < h; ++y)
                            px.mem(rdram, pixels + y * stride, 4u * w);
                        px.emit(17);
                    }
                    PictureDraw d{raster, seen.serial, {rd32(rdram, rect), rd32(rdram, rect + 4u), rd32(rdram, rect + 8u), rd32(rdram, rect + 12u)}};
                    if (gameFrames() != g_pictureFrame)
                    {
                        g_pictures.clear();
                        g_pictureFrame = gameFrames();
                        g_rendersAtPictures = g_atomicRenders;
                    }
                    g_pictures.push_back(d);
                    if (capturing())
                        writePicture(d);
                }
                static const bool log = std::getenv("CW_LOG_RASTER_RENDER") != nullptr;
                static uint32_t lastRaster = 0;
                if (log && raster != lastRaster)
                {
                    lastRaster = raster;
                    std::fprintf(stderr, "[raster-render] frame %llu raster 0x%08x %ux%u format 0x%02x rect %d,%d %dx%d\n",
                                 static_cast<unsigned long long>(gameFrames()), raster, w, h, format,
                                 static_cast<int32_t>(rd32(rdram, rect)), static_cast<int32_t>(rd32(rdram, rect + 4u)),
                                 static_cast<int32_t>(rd32(rdram, rect + 8u)), static_cast<int32_t>(rd32(rdram, rect + 12u)));
                }
            }
            g_rasterRenderScaled(rdram, ctx, runtime);
        }
        PS2Runtime::RecompiledFunction g_cameraClear = nullptr;
        void cameraClearHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                if (capturing())
                {
                    Writer w;
                    w.u64(gameFrames());
                    w.u32(getRegU32(ctx, 4));
                    w.u32(getRegU32(ctx, 6));
                    w.emit(16);
                }
            }
            g_cameraClear(rdram, ctx, runtime);
        }

        void filterDrawHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t filter = getRegU32(ctx, 4);
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_filterBlend = filter ? static_cast<int32_t>(rd32(rdram, filter + 0x54u)) : -1;
            }
            g_filterDraw(rdram, ctx, runtime);
            std::lock_guard<std::mutex> lock(g_mutex);
            g_filterBlend = -1;
        }

        void im2dHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                im2dWrite(rdram, getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6), 0u, 0u);
            }
            g_im2d(rdram, ctx, runtime);
        }

        void im2dIndexedHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                im2dWrite(rdram, getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6), getRegU32(ctx, 7),
                          getRegU32(ctx, 8));
            }
            g_im2dIndexed(rdram, ctx, runtime);
        }

        void im2dTriangleHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                const uint16_t tri[3] = {static_cast<uint16_t>(getRegU32(ctx, 6)), static_cast<uint16_t>(getRegU32(ctx, 7)),
                                         static_cast<uint16_t>(getRegU32(ctx, 8))};
                im2dWrite(rdram, 3u, getRegU32(ctx, 4), getRegU32(ctx, 5), 0u, 3u, tri);
            }
            g_im2dTriangle(rdram, ctx, runtime);
        }

        // RwTexDictionaryAddTexture(dict, texture): each texture as it joins a dictionary, with
        // its name (+0x10) and raster (+0) set. RwTexDictionaryStreamRead is not how Cold Winter
        // loads them (no call seen on boot).
        void txdAddHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t texture = getRegU32(ctx, 5);
            g_txdRead(rdram, ctx, runtime);
            if (texture == 0u)
                return;
            std::lock_guard<std::mutex> lock(g_mutex);
            Writer w;
            w.u32(texture);
            w.u32(rd32(rdram, texture));
            w.mem(rdram, texture + 0x10u, 32);
            w.emit(10);
        }

        void beginHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t camera = getRegU32(ctx, 4);
            g_begin(rdram, ctx, runtime);
            std::lock_guard<std::mutex> lock(g_mutex);
            static uint64_t lastFrame = ~0ull;
            if (gameFrames() != lastFrame)
            {
                lastFrame = gameFrames();
                g_frameHierarchies.clear();
                g_lastLights.clear();
                g_lastVuValid = false;
                g_cameraUpdates = 0;
            }
            ++g_cameraUpdates;
            g_active = capturing();
            if (!g_active)
                return;
            // R7: with PS2X_DUMP_FRAMES_DIR set, the GS picture of each captured frame is saved as
            // g<frame>_0.png, so a native render pairs with the game's own picture of the same
            // frame. The first upload after the frame's first camera update is that frame's
            // picture (BIO1, 2026-11-20: k = 0 matched best of 0 to 2).
            if (g_cameraUpdates == 1u)
            {
                static const bool dumps = std::getenv("PS2X_DUMP_FRAMES_DIR") != nullptr;
                if (dumps)
                    ps2x::frame_dump::request(gameFrames(), 1u);
                // Record 15: what the game shows besides the scene (a Bink movie plays: in the
                // game the native picture steps aside, so R7's scoring leaves the frame out).
                Writer flags;
                flags.u64(gameFrames());
                flags.u32(moviePlaying() ? 1u : 0u);
                flags.emit(15);
            }
            ++g_cameras;
            const uint32_t frame = rd32(rdram, camera + 0x04u);
            const uint32_t raster = rd32(rdram, camera + 0x60u);
            Writer w;
            w.u64(gameFrames());
            w.u32(camera);
            w.u32(raster);
            w.mem(rdram, raster + 0x0Cu, 8);
            w.mem(rdram, camera + 0x20u, 64);
            w.mem(rdram, frame + 0x50u, 64);
            w.mem(rdram, camera + 0x68u, 8);
            w.mem(rdram, camera + 0x78u, 8);
            w.mem(rdram, camera + 0x80u, 12);
            w.u32(rd32(rdram, camera + 0x14u)); // projection: 1 perspective, 2 parallel (menus)
            w.emit(1);
            // A picture drawn on an earlier frame and still on screen (see g_pictures).
            if (g_cameraUpdates == 1u && !g_pictures.empty() && g_pictureFrame != gameFrames() &&
                g_atomicRenders == g_rendersAtPictures)
                for (const PictureDraw &d : g_pictures)
                    writePicture(d);
        }

        void endHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t camera = getRegU32(ctx, 4);
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                if (g_active)
                {
                    Writer w;
                    w.u64(gameFrames());
                    w.u32(camera);
                    w.emit(2);
                }
                g_active = false;
            }
            g_end(rdram, ctx, runtime);
        }

        // Record 11 when the world's lights differ from the last record of this frame.
        // Called with g_mutex held.
        void writeLights(const uint8_t *rdram)
        {
            if (g_world == 0u)
                return;
            uint32_t count = 0;
            Writer e;
            for (uint32_t list : {0x34u, 0x3Cu})
            {
                const uint32_t head = g_world + list;
                uint32_t link = rd32(rdram, head);
                for (uint32_t guard = 0; link != 0u && link != head && guard < kMaxLights; ++guard)
                {
                    const uint32_t light = link - 0x34u;
                    uint8_t typeFlags[4] = {};
                    rdBytes(rdram, light, typeFlags, 4);
                    e.u32(light);
                    const uint8_t tf[4] = {typeFlags[1], typeFlags[2], 0, 0};
                    e.put(tf, 4);
                    e.mem(rdram, light + 0x14u, 24); // radius, colour, minusCosAngle
                    e.mem(rdram, rd32(rdram, light + 0x04u) + 0x50u, 64);
                    ++count;
                    link = rd32(rdram, link);
                }
            }
            Writer body;
            body.u32(g_world);
            body.u32(count);
            body.put(e.bytes.data(), e.bytes.size());
            if (body.bytes == g_lastLights)
                return;
            g_lastLights = body.bytes;
            Writer w;
            w.u64(gameFrames());
            w.put(body.bytes.data(), body.bytes.size());
            w.emit(11);
        }

        // Record 12 for a PTank atomic. Called with g_mutex held.
        void writePTank(const uint8_t *rdram, uint32_t atomic)
        {
            if (g_ptankOffsetAddress == 0u)
                return;
            const uint32_t offset = rd32(rdram, g_ptankOffsetAddress);
            if (offset < 0x70u || offset > 0x400u)
                return;
            const uint32_t ext = rd32(rdram, atomic + offset);
            if (ext == 0u)
                return;
            const uint32_t maxCount = rd32(rdram, ext), active = rd32(rdram, ext + 4u);
            if (active == 0u || active > maxCount || active > kMaxParticles)
                return;
            const uint32_t pub = ext + 0x50u;
            const uint32_t flags = rd32(rdram, pub + 0x58u);
            ++g_ptanks;
            Writer w;
            w.u64(gameFrames());
            w.u32(atomic);
            w.u32(maxCount);
            w.u32(active);
            w.u32(rd32(rdram, ext + 8u));
            w.mem(rdram, pub, 0xF0);
            for (uint32_t i = 0; i < 9; ++i)
            {
                const uint32_t data = rd32(rdram, pub + 4u + 8u * i);
                uint32_t stride = rd32(rdram, pub + 8u + 8u * i);
                if (!(flags & kPTankFlag[i]) || data == 0u)
                    continue;
                if (stride == 0u)
                    stride = kPTankBytes[i];
                w.u32(i);
                w.u32(kPTankBytes[i]);
                for (uint32_t k = 0; k < active; ++k)
                    w.mem(rdram, data + k * stride, kPTankBytes[i]);
            }
            w.emit(12);
        }

        // RpWorldAddLight(world, light): remembers the world whose lights to record.
        void addLightHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_world = getRegU32(ctx, 4);
            }
            g_addLight(rdram, ctx, runtime);
        }

        // Record 3 (and what goes before it) for an atomic about to render. Called with g_mutex
        // held, inside a captured camera update.
        void writeAtomic(uint8_t *rdram, R5900Context *ctx, uint32_t atomic, uint32_t ra)
        {
                {
                    ++g_atomics;
                    if (g_ptankOffsetAddress == 0u)
                        g_ptankOffsetAddress = getRegU32(ctx, 28) + 0x21F0u;
                    writeLights(rdram);
                    writePTank(rdram, atomic);
                    const uint32_t geometry = rd32(rdram, atomic + 0x18u);
                    const uint32_t frame = rd32(rdram, atomic + 0x04u);
                    writeGeometry(rdram, geometry);
                    if (g_callers.insert(ra).second)
                    {
                        Writer c;
                        c.u32(atomic);
                        c.u32(ra);
                        c.emit(6);
                    }
                    Writer w;
                    w.u32(atomic);
                    w.u32(geometry);
                    w.u32(frame);
                    w.u32(rd32(rdram, atomic + 0x3Cu));
                    w.u32(rd32(rdram, atomic + 0x6Cu));
                    w.u32(rd32(rdram, atomic + 0x48u));
                    w.mem(rdram, frame + 0x50u, 64);
                    w.mem(rdram, atomic + 0x2Cu, 16);
                    for (int st : kStates)
                        w.u32(g_states[st]);
                    w.mem(rdram, atomic + 0x70u, 64);
                    // Each material's colour now: the game animates them (BIO1's ambient dust
                    // sphere is drawn at colour 8, 8, 0 and alpha 1, not its disc colour).
                    {
                        const uint32_t list = rd32(rdram, geometry + 0x20u);
                        uint32_t count = rd32(rdram, geometry + 0x24u);
                        if (count > kMaxMaterials)
                            count = kMaxMaterials;
                        w.u32(count);
                        for (uint32_t i = 0; i < count; ++i)
                            w.u32(rd32(rdram, rd32(rdram, list + i * 4u) + 0x04u));
                        // And each material's texture raster now: the game swaps textures (menu
                        // panels get their _ingameSOLID and _highlight versions).
                        for (uint32_t i = 0; i < count; ++i)
                        {
                            const uint32_t texture = rd32(rdram, rd32(rdram, list + i * 4u));
                            w.u32(texture ? rd32(rdram, texture) : 0u);
                        }
                    }
                    w.emit(3);
                    // A skinned atomic's hierarchy (RpSkin's plugin pointer, atomic + 0x98) as the
                    // renderer sees it now: the matrices right after RpHAnimHierarchyUpdateMatrices
                    // carry no translations yet, so the render-time copy is the one to draw with.
                    // Written after the atomic; the reader keeps the last copy of each frame.
                    if (const uint32_t hierarchy = rd32(rdram, atomic + 0x98u))
                        if (g_frameHierarchies.insert(hierarchy).second)
                            writeHierarchy(rdram, hierarchy);
                }
        }

        // CW_SCENE_CLUMPS=1 (debugging R7): the first time a clump with more than 20 atomics is
        // seen, list each of its atomics: geometry triangles, RwObject flags (4 = render), render
        // callback and pipeline. RpClump +0x08 is its atomic list, linked through RpAtomic +0x40.
        void listClump(const uint8_t *rdram, uint32_t clump)
        {
            static std::unordered_set<uint32_t> listed;
            static const bool on = std::getenv("CW_SCENE_CLUMPS") != nullptr;
            if (!on || clump == 0u || !listed.insert(clump).second)
                return;
            const uint32_t head = clump + 0x08u;
            std::vector<uint32_t> atomics;
            for (uint32_t link = rd32(rdram, head); link && link != head && atomics.size() < 512; link = rd32(rdram, link))
                atomics.push_back(link - 0x40u);
            if (atomics.size() <= 20)
                return;
            for (uint32_t a : atomics)
            {
                const uint32_t g = rd32(rdram, a + 0x18u);
                std::fprintf(stderr, "[scene-clump] %08x atomic %08x tris %u flags %02x callback %08x pipeline %08x\n", clump, a,
                             g ? rd32(rdram, g + 0x10u) : 0u, (rd32(rdram, a) >> 16) & 0xFFu, rd32(rdram, a + 0x48u),
                             rd32(rdram, a + 0x6Cu));
            }
        }

        // Follows a VIF code stream into the VU1 shadow: UNPACK V4-32 with STCYCL CL = WL (the
        // light uploads) writes the shadow; other codes are stepped over by their size. Called
        // with g_mutex held. Stops at anything it can't size (and counts it).
        void applyVif(const uint8_t *rdram, uint32_t address, uint32_t words)
        {
            uint32_t cl = 1, wl = 1;
            for (uint32_t i = 0; i < words;)
            {
                const uint32_t code = rd32(rdram, address + 4u * i);
                const uint32_t cmd = (code >> 24) & 0x7Fu;
                ++i;
                if ((cmd & 0x60u) == 0x60u)
                {
                    const uint32_t vn = (cmd >> 2) & 3u, vl = cmd & 3u;
                    uint32_t num = (code >> 16) & 0xFFu;
                    if (num == 0u)
                        num = 256u;
                    const uint32_t bits = (32u >> vl) * (vn + 1u) * num;
                    const uint32_t dataWords = (bits + 31u) / 32u;
                    const uint32_t vuAddress = code & 0x3FFu;
                    if (vn == 3u && vl == 0u && cl == wl && !(code & 0x8000u))
                        for (uint32_t q = 0; q < num && i + 4u * q + 4u <= words; ++q)
                        {
                            const uint32_t at = vuAddress + q;
                            if (at >= kVuShadowFirst && at < kVuShadowFirst + kVuShadowQwords)
                            {
                                rdBytes(rdram, address + 4u * (i + 4u * q), g_vu + 16u * (at - kVuShadowFirst), 16);
                                ++g_vuWrites;
                            }
                        }
                    else if (vuAddress + num > kVuShadowFirst && vuAddress < kVuShadowFirst + kVuShadowQwords)
                        ++g_vuSkipped;
                    i += dataWords;
                    continue;
                }
                switch (cmd)
                {
                case 0x01: // STCYCL
                    cl = code & 0xFFu;
                    wl = (code >> 8) & 0xFFu;
                    break;
                case 0x20: // STMASK
                    i += 1u;
                    break;
                case 0x30: // STROW
                case 0x31: // STCOL
                    i += 4u;
                    break;
                case 0x4A: // MPG
                {
                    const uint32_t n = (code >> 16) & 0xFFu;
                    i += 2u * (n ? n : 256u);
                    break;
                }
                case 0x50: // DIRECT
                case 0x51: // DIRECTHL
                {
                    const uint32_t n = code & 0xFFFFu;
                    i += 4u * (n ? n : 65536u);
                    break;
                }
                default:
                    // NOP, OFFSET, BASE, ITOP, STMOD, MSKPATH3, MARK, FLUSHE, FLUSH, FLUSHA,
                    // MSCAL, MSCALF, MSCNT: one word. Anything else: stop.
                    if (!(cmd <= 0x07u || cmd == 0x10u || cmd == 0x11u || cmd == 0x13u || cmd == 0x14u ||
                          cmd == 0x15u || cmd == 0x17u))
                    {
                        ++g_vuSkipped;
                        return;
                    }
                    break;
                }
            }
        }

        // openVU1SetupPktNew(matrix, lights, qwords): the light buffer is copied into the packet.
        void openSetupHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t lights = getRegU32(ctx, 5), qwords = getRegU32(ctx, 6);
            if (lights != 0u && qwords != 0u && qwords < 0x40u)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                applyVif(rdram, lights, 4u * qwords);
            }
            g_openSetup(rdram, ctx, runtime);
        }

        // FUN_003ec3b0(ambient, directional[8], point[8]): its packet ends at the DMA write
        // pointer it leaves: a CNT tag, then 2 + 3 x lights qwords for 0x3d6.
        void gameLightsHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t directional = getRegU32(ctx, 5), point = getRegU32(ctx, 6);
            uint32_t lights = 0;
            for (uint32_t list : {directional, point})
                for (uint32_t i = 0; i < 8u; ++i)
                    if (rd32(rdram, list + 4u * i) != 0u)
                        ++lights;
            g_gameLights(rdram, ctx, runtime);
            const uint32_t qwc = 2u + 3u * lights;
            const uint32_t end = rd32(rdram, kDmaWritePointer);
            const uint32_t start = end - 16u * (qwc + 1u);
            std::lock_guard<std::mutex> lock(g_mutex);
            if ((rd32(rdram, start) & 0xFFFFu) == qwc && rd32(rdram, start + 12u) == (0x6C000000u | qwc << 16 | 0x3D6u))
                applyVif(rdram, start + 8u, 2u + 4u * qwc);
            else
            {
                static bool warned = false;
                if (!warned)
                    std::fprintf(stderr, "[scene] game light upload not found before 0x%08x (%u lights)\n", end, lights);
                warned = true;
                ++g_vuSkipped;
            }
        }

        // Record 19 after an atomic rendered, when VU1's light area changed. g_mutex held.
        void writeVuLights(uint32_t atomic)
        {
            const uint8_t *now = g_vu + 16u * (kVuLightsFirst - kVuShadowFirst);
            if (g_lastVuValid && std::memcmp(now, g_lastVu, sizeof g_lastVu) == 0)
                return;
            std::memcpy(g_lastVu, now, sizeof g_lastVu);
            g_lastVuValid = true;
            Writer w;
            w.u64(gameFrames());
            w.u32(atomic);
            w.u32(kVuLightsFirst);
            w.u32(kVuLightsQwords);
            w.put(now, sizeof g_lastVu);
            w.emit(19);
        }

        void atomicHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t atomic = getRegU32(ctx, 4);
            const uint32_t ra = getRegU32(ctx, 31);
            bool written = false;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                if (atomic != 0u)
                    ++g_atomicRenders;
                if (g_active && atomic != 0u)
                {
                    writeAtomic(rdram, ctx, atomic, ra);
                    listClump(rdram, rd32(rdram, atomic + 0x3Cu));
                    written = true;
                }
            }
            g_atomic(rdram, ctx, runtime);
            if (written)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                if (g_active)
                    writeVuLights(atomic);
            }
        }


        void sectorHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t sector = getRegU32(ctx, 4);
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                if (g_active && sector != 0u)
                {
                    ++g_sectors;
                    Writer w;
                    w.u32(sector);
                    w.u32(rd32(rdram, sector + 0x80u));
                    w.u32(rd32(rdram, sector + 0x84u));
                    uint16_t counts[2] = {};
                    rdBytes(rdram, sector + 0x8Au, counts, 4);
                    w.u32(counts[0]);
                    w.u32(counts[1]);
                    w.mem(rdram, sector + 0x50u, 24);
                    w.emit(4);
                }
            }
            g_sector(rdram, ctx, runtime);
        }

        void stateHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t state = getRegU32(ctx, 4), value = getRegU32(ctx, 5);
            if (state < 32u)
                g_states[state] = value;
            g_state(rdram, ctx, runtime);
        }

        // Records a hierarchy's node matrices (record 7). Called with g_mutex held.
        void writeHierarchy(const uint8_t *rdram, uint32_t hierarchy)
        {
            const uint32_t nodes = rd32(rdram, hierarchy + 0x04u);
            if (nodes == 0u || nodes > kMaxNodes)
                return;
            const uint32_t matrices = rd32(rdram, hierarchy + 0x08u);
            const uint32_t parent = rd32(rdram, hierarchy + 0x14u);
            Writer w;
            w.u64(gameFrames());
            w.u32(hierarchy);
            w.u32(rd32(rdram, hierarchy));
            w.u32(nodes);
            w.u32(parent);
            w.mem(rdram, parent + 0x50u, 64);
            w.mem(rdram, matrices, 64u * nodes);
            w.emit(7);
        }

        void hanimHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t hierarchy = getRegU32(ctx, 4);
            g_hanim(rdram, ctx, runtime);
            std::lock_guard<std::mutex> lock(g_mutex);
            if (capturing() && hierarchy != 0u)
                writeHierarchy(rdram, hierarchy);
        }

        bool wrap(PS2Runtime &runtime, uint32_t address, PS2Runtime::RecompiledFunction &original,
                  PS2Runtime::RecompiledFunction hook, const char *name)
        {
            original = runtime.lookupFunction(address);
            if (!original)
            {
                std::fprintf(stderr, "[scene] no function at 0x%08x (%s)\n", address, name);
                return false;
            }
            runtime.replaceFunction(address, hook);
            return true;
        }
    }

    namespace
    {
        bool installHooks(PS2Runtime &runtime)
        {
            if (g_hooked)
                return true;
            g_hooked = true;
            installFrameClock(runtime);
            const bool ok = wrap(runtime, kRwCameraBeginUpdate, g_begin, beginHook, "RwCameraBeginUpdate") &&
                        wrap(runtime, kRwCameraEndUpdate, g_end, endHook, "RwCameraEndUpdate") &&
                        wrap(runtime, kAtomicDefaultRender, g_atomic, atomicHook, "AtomicDefaultRenderCallBack") &&
                        wrap(runtime, kRpWorldSectorRender, g_sector, sectorHook, "RpWorldSectorRender") &&
                        wrap(runtime, kSkyRenderStateSet, g_state, stateHook, "SkyRenderStateSet") &&
                        wrap(runtime, kRpHAnimHierarchyUpdateMatrices, g_hanim, hanimHook,
                             "RpHAnimHierarchyUpdateMatrices") &&
                        wrap(runtime, kIm2DRenderPrimitive, g_im2d, im2dHook, "SkyIm2DRenderPrimitive") &&
                        wrap(runtime, kIm2DRenderTriangle, g_im2dTriangle, im2dTriangleHook, "SkyIm2DRenderTriangle") &&
                        wrap(runtime, kIm2DRenderIndexedPrimitive, g_im2dIndexed, im2dIndexedHook,
                             "SkyIm2DRenderIndexedPrimitive") &&
                        wrap(runtime, kRwTexDictionaryAddTexture, g_txdRead, txdAddHook,
                             "RwTexDictionaryAddTexture") &&
                        wrap(runtime, kRpWorldAddLight, g_addLight, addLightHook, "RpWorldAddLight") &&
                        wrap(runtime, kRwIm3DTransform, g_im3dTransform, im3dTransformHook, "RwIm3DTransform") &&
                        wrap(runtime, kRwIm3DRenderIndexedPrimitive, g_im3dIndexed, im3dIndexedHook,
                             "RwIm3DRenderIndexedPrimitive") &&
                        wrap(runtime, kRwIm3DRenderPrimitive, g_im3dPrimitive, im3dPrimitiveHook, "RwIm3DRenderPrimitive") &&
                        wrap(runtime, kCameraFilterDraw, g_filterDraw, filterDrawHook, "CameraFilter draw") &&
                        wrap(runtime, kRwCameraClear, g_cameraClear, cameraClearHook, "RwCameraClear") &&
                        wrap(runtime, kRwRasterRenderScaled, g_rasterRenderScaled, rasterRenderScaledHook,
                             "RwRasterRenderScaled") &&
                        wrap(runtime, kOpenVU1SetupPktNew, g_openSetup, openSetupHook, "openVU1SetupPktNew") &&
                        wrap(runtime, kGameLightUpload, g_gameLights, gameLightsHook, "game light upload");
            std::atexit([] { closeSceneCapture(); });
            if (!ok)
                std::fprintf(stderr, "[scene] some hooks missing\n");
            return ok;
        }
    }

    bool installSceneCapture(PS2Runtime &runtime, const std::string &path, unsigned every)
    {
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_file = std::fopen(path.c_str(), "wb");
            if (!g_file)
                return false;
            static char buffer[1 << 20];
            std::setvbuf(g_file, buffer, _IOFBF, sizeof buffer);
            if (!g_ring.isOpen())
                g_every = every ? every : 1u;
            const uint32_t header[2] = {0x43535743u /* "CWSC" */, 4u};
            std::fwrite(header, 4, 2, g_file);
        }
        const bool ok = installHooks(runtime);
        std::fprintf(stderr, "[scene] capturing to %s, every %u frame(s)\n", path.c_str(), g_every);
        return ok;
    }

    bool installSceneRing(PS2Runtime &runtime, const std::string &name)
    {
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (!g_ring.create(name))
            {
                std::fprintf(stderr, "[scene] can't create the shared memory ring %s\n", name.c_str());
                return false;
            }
            g_ring.header()->captureVersion = 4u;
            g_every = 1u; // the live renderer wants every frame
        }
        const bool ok = installHooks(runtime);
        std::fprintf(stderr, "[scene] live ring %s: %llu MB of assets, %u slots of %llu MB\n", name.c_str(),
                     static_cast<unsigned long long>(cw::ring::kAssetBytes >> 20), cw::ring::kSlots,
                     static_cast<unsigned long long>(cw::ring::kSlotBytes >> 20));
        return ok;
    }

    void setSceneFirstFrameHook(void (*hook)())
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_firstFrameHook = hook;
    }

    void noteSceneFile(const std::string &path)
    {
        std::string upper = path;
        for (char &c : upper)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (upper.find(".DFF") == std::string::npos)
            return;
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_file && !g_ring.isOpen())
            return;
        Writer w;
        w.u32(0);
        w.put(path.c_str(), path.size() + 1);
        w.emit(13);
    }

    void closeSceneCapture()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_ring.isOpen())
        {
            publishFrame();
            std::fprintf(stderr, "[scene] ring: %llu frames published, %llu too large, %llu KB of assets, %llu dropped\n",
                         static_cast<unsigned long long>(g_ringSequence),
                         static_cast<unsigned long long>(g_ringOversize),
                         static_cast<unsigned long long>(g_ring.header()->assetsUsed.load() >> 10),
                         static_cast<unsigned long long>(g_ring.header()->assetsDropped.load()));
            g_ring.close();
        }
        if (!g_file)
            return;
        std::fclose(g_file);
        g_file = nullptr;
        std::fprintf(stderr,
                     "[scene] %llu camera updates, %llu atomics, %llu sectors, %zu geometries, %llu ptanks, "
                     "world 0x%08x\n",
                     static_cast<unsigned long long>(g_cameras), static_cast<unsigned long long>(g_atomics),
                     static_cast<unsigned long long>(g_sectors), g_geometries.size(),
                     static_cast<unsigned long long>(g_ptanks), g_world);
        std::fprintf(stderr, "[scene] %llu im3d draws\n", static_cast<unsigned long long>(g_im3dDraws));
        std::fprintf(stderr, "[scene] VU1 light area: %llu qwords followed, %llu uploads not followed\n",
                     static_cast<unsigned long long>(g_vuWrites), static_cast<unsigned long long>(g_vuSkipped));
    }
}
