// Cold Winter's assets for the native renderer (docs/NATIVE_PORT.md, lane R): the C++ form of
// tools/render/rwps2.py and tools/render/scene_dump.py.
//
//  * Level files: RenderWare Studio streams of named assets (chunk 0x716).
//  * Clumps: plain (non-native) RenderWare geometry: positions, UVs, triangles, materials.
//  * Texture dictionaries: PS2 native rasters, swizzled PSMT8/PSMT4 with CSM1 palettes.
//  * Scene captures (CWSC versions 1 to 4, src/host/scene_capture.cpp).
//
// Everything here reads the player's own disc data; nothing is written back.

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace cw::asset
{
    struct Geometry
    {
        std::string asset;           // the clump asset it came from
        uint32_t flags = 0;
        uint32_t numTriangles = 0, numVertices = 0;
        std::vector<std::string> materials; // texture name per material ("" for none)
        // Per material: the MatFX dual pass texture (rooms: a lightmap multiplied over the base,
        // srcBlend DESTCOLOR, dstBlend ZERO, on the second UV set), or "".
        std::vector<std::string> lightmaps;
        // Per material: an additive MatFX dual pass (srcBlend and dstBlend rwBLENDONE) as its
        // texture name, or "". CAR3's DustSphere (effect 6, the dual pass after a UV transform)
        // adds its AmbientDust this way; the effect-4 room lightmaps above are not in it.
        std::vector<std::string> additiveDuals;
        // Per material: the MatFX environment map texture ("" for none) and its coefficient
        // (Kim's suit in PRBR: Km_EM1 at 0.5).
        std::vector<std::string> envMaps;
        std::vector<float> envCoefficients;
        std::vector<uint32_t> colours;      // per material RGBA (RwRGBA as little-endian u32)
        std::vector<float> surface;         // per material: ambient, specular, diffuse
        std::vector<uint32_t> prelit;       // per vertex RGBA (prelit geometry), or empty
        std::vector<float> positions;       // 3 per vertex
        std::vector<float> uvs;             // 2 per vertex (first set), or empty
        std::vector<float> uvs2;            // 2 per vertex (second set), or empty
        std::vector<float> normals;         // 3 per vertex, or empty
        // Skinning (Skin PLG 0x116), empty for rigid geometry: per vertex 4 bone indices and 4
        // weights; per bone the inverse bind matrix (RwMatrix, 16 floats).
        uint32_t numBones = 0;
        std::vector<uint8_t> boneIndices;
        std::vector<float> boneWeights;
        std::vector<float> inverseBind;
        struct Triangle
        {
            uint16_t v[3];
            uint16_t material;
        };
        std::vector<Triangle> triangles;
    };

    struct Texture
    {
        std::string name;
        int width = 0, height = 0, depth = 0;
        std::vector<uint8_t> rgba; // width * height * 4, level 0
    };

    struct Level
    {
        std::vector<Geometry> geometries;   // every plain geometry of every clump-like asset
        std::map<std::string, Texture> textures; // by lower-case name
    };

    // Reads a level file's bytes (for example LEVELS/PS2/PRBR.DFF).
    Level loadLevel(const std::vector<uint8_t> &file);

    // ---- scene capture

    struct CaptureCamera
    {
        uint64_t frame = 0;
        uint32_t camera = 0;
        int width = 0, height = 0;
        float view[16] = {}, ltm[16] = {};
        float window[2] = {}, offset[2] = {};
        float nearPlane = 0, farPlane = 0, fogPlane = 0;
        uint32_t projection = 1; // version 4: 1 perspective, 2 parallel (menus)
        uint32_t clear = 0;      // record 16: RwCameraClear modes since the last pass (1 image, 2 depth)
    };

    struct CaptureAtomic
    {
        uint32_t atomic = 0, geometry = 0, frame = 0, clump = 0, pipeline = 0, callback = 0;
        float ltm[16] = {};
        float sphere[4] = {};
        // Version 2: render states as the game last set them (z test, z write, src blend,
        // dest blend, vertex alpha, fog enable, fog colour, cull) and 16 plugin words (+0x70).
        uint32_t states[8] = {};
        uint32_t plugin[16] = {};
        std::vector<uint32_t> materialColours; // version 4: each material's colour this frame
        std::vector<uint32_t> materialRasters; // version 4: each material's texture raster this frame
        bool hasStates = false;
        // The camera update it was drawn in (index into CaptureFrame::cameras): the game draws
        // passes with their own near and far planes (world 10, first-person 0.1, ...).
        uint32_t cameraIndex = 0;
        int lightSet = -1; // version 4: index into CaptureFrame::lightSets, -1 without
        int ptank = -1;    // version 4: index into CaptureFrame::ptanks for a PTank atomic
        int vuLights = -1; // record 19: index into CaptureFrame::vuLights, -1 without
        // Record 20: each material's RpMatFX base UV transform this frame, six floats a material
        // (u' = a u + c v + e, v' = b u + d v + f: right.x, right.y, up.x, up.y, pos.x, pos.y),
        // and whether the material has one. Empty when no material has one.
        std::vector<float> uvTransforms;
        std::vector<uint8_t> uvTransformOn;
        // Record 23: the RpDMorph weights this frame, one per target of the geometry's
        // Capture::morphs entry. Empty for an atomic that does not morph.
        std::vector<float> morphWeights;
    };

    // Record 22: a geometry's RpDMorph delta targets (faces: lips and expressions). A vertex moves
    // by the sum over targets of weight x delta.
    struct CaptureMorph
    {
        uint32_t numVertices = 0;
        struct Target
        {
            uint32_t flags = 0;              // 2 positions, 0x10 normals, 8 prelit, 4 texture coordinates
            std::vector<uint32_t> vertices;  // the geometry vertex of each delta
            std::vector<float> positions;    // 3 per delta, or empty
            std::vector<float> normals;      // 3 per delta, or empty
            std::vector<float> uvs;          // 2 per delta, or empty
        };
        std::vector<Target> targets;
    };

    // Version 4: a light of the world (RpLight). Types: 1 directional, 2 ambient, 0x80 point,
    // 0x81 spot, 0x82 soft spot. Flags: 1 lights atomics, 2 lights the world.
    struct CaptureLight
    {
        uint32_t light = 0;
        uint8_t type = 0, flags = 0;
        float radius = 0, colour[4] = {}, minusCosAngle = 0;
        float ltm[16] = {}; // the light's frame: at (row 2) is a directional light's direction
    };

    // Version 4: an RpPTank atomic's particles as it was rendered. Per-particle arrays are empty
    // when the tank uses the constant instead.
    struct CapturePTank
    {
        uint32_t atomic = 0, maxCount = 0, active = 0, structure = 0, flags = 0;
        uint32_t srcBlend = 0, dstBlend = 0, vertexAlpha = 0;
        float centre[2] = {}, size[2] = {}, rotate = 0;
        uint8_t colour[4] = {}, vertexColours[16] = {};
        float uv[8] = {}; // constant UVs: two (top left, bottom right) or four
        float matrix[16] = {};
        std::vector<float> positions, sizes, rotations, uv2, uv4, matrices, normals;
        std::vector<uint8_t> colours, vertexColour;
    };

    // Version 2: a skinning hierarchy after RpHAnimHierarchyUpdateMatrices.
    struct CaptureHierarchy
    {
        uint32_t address = 0, flags = 0, parent = 0;
        float parentLtm[16] = {};
        std::vector<float> matrices; // 16 per node
    };

    struct CaptureGeometry
    {
        uint32_t address = 0, flags = 0, numTriangles = 0, numVertices = 0;
        std::vector<std::string> materials;
    };

    // Version 3: an RwIm2DRender(Indexed)Primitive call (HUD, menus, text, full-screen passes).
    struct CaptureIm2D
    {
        uint32_t cameraIndex = 0, primitive = 0, raster = 0;
        uint32_t states[8] = {};
        std::vector<float> vertices; // 16 per vertex (RwSky2DVertex)
        std::vector<uint16_t> indices;
        int filterBlend = -1; // version 4: CameraFilter's blend (3: subtractive), -1 for none
    };

    // Version 4: an RwIm3DRender(Indexed)Primitive call: the batch RwIm3DTransform set up, in
    // object space with its matrix.
    struct CaptureIm3D
    {
        uint32_t cameraIndex = 0, primitive = 0, flags = 0, raster = 0;
        uint32_t states[8] = {};
        float ltm[16] = {};
        std::vector<float> vertices; // 9 per vertex: x, y, z, r, g, b, a (0..255), u, v
        std::vector<uint16_t> indices;
        int handlerBlend = -1; // Im3DHandler's blend (3: subtractive), -1 if not recorded
    };

    struct CaptureFrame
    {
        uint64_t frame = 0;
        std::vector<CaptureCamera> cameras; // in order of camera updates
        std::vector<CaptureAtomic> atomics;
        std::map<uint32_t, CaptureHierarchy> hierarchies; // by guest address, the frame's last update
        std::vector<CaptureIm2D> im2d;                     // in draw order
        std::vector<std::vector<CaptureLight>> lightSets;  // version 4, as they changed
        // Record 19: VU1 data memory 0x3d6 to 0x3ef (26 qwords as floats; the counts at 0x3d6 are
        // integers, kept in counts) as each atomic's programs found it, as it changed.
        struct VuLights
        {
            uint32_t counts[4] = {};
            float q[26][4] = {};
        };
        std::vector<VuLights> vuLights;
        std::vector<CapturePTank> ptanks;                  // version 4
        std::vector<CaptureIm3D> im3d;                     // version 4, in draw order
        bool moviePlaying = false;                         // version 4: a Bink movie plays
        // Rasters drawn straight to the screen (RwRasterRenderScaled: loading and briefing
        // pictures, record 18), in draw order: the raster, its pixels' serial and the rectangle.
        struct RasterDraw
        {
            uint32_t raster = 0, serial = 0, cameraIndex = 0;
            int32_t x = 0, y = 0, w = 0, h = 0;
        };
        std::vector<RasterDraw> rasterDraws;
        // Record 21: the Bink frame on screen while a movie plays (the movie player writes it
        // straight into the frame buffer at x, y), RGBA, shared between copies of the frame.
        struct Movie
        {
            uint32_t width = 0, height = 0;
            int32_t x = 0, y = 0;
            std::shared_ptr<const std::vector<uint8_t>> rgba;
        };
        Movie movie;
    };

    struct Capture
    {
        std::vector<CaptureFrame> frames;              // in game-frame order
        std::map<uint32_t, CaptureGeometry> geometries; // by guest address
        // Record 22, by guest address without the load count (an atomic's geometry & 0x01FFFFFF);
        // written again when the address holds other targets.
        std::map<uint32_t, CaptureMorph> morphs;
        std::map<uint32_t, std::vector<uint8_t>> rasters; // version 3: 0x100 bytes from each raster
        std::map<uint32_t, std::string> rasterNames;       // version 3: raster -> texture name
        std::vector<std::string> files;                    // version 4: .DFF files the game opened
        // Pixels of rasters drawn straight to the screen (record 17), RGBA with alpha 0..255, by
        // (raster << 32 | serial): an address can hold another picture later.
        struct RasterPixels
        {
            uint32_t width = 0, height = 0;
            std::vector<uint8_t> rgba;
        };
        std::map<uint64_t, RasterPixels> rasterPixels;
    };

    // Reads a capture file; false if it is not a CWSC version 1 to 4 file.
    bool loadCapture(const std::string &path, Capture &out, std::string *error = nullptr);

    // Reads a capture file while the game is still writing it: each poll appends the complete
    // records written since the last one (the newest frame may still be growing).
    class CaptureReader
    {
    public:
        bool open(const std::string &path, std::string *error = nullptr);
        // Returns the number of frames that were started by the new records.
        size_t poll(Capture &out);
        // Parses whole records from memory (R5: the live ring's asset bytes and frames); the
        // bytes used go to *consumed. Returns the number of frames started.
        size_t feed(const uint8_t *bytes, size_t n, Capture &out, size_t *consumed = nullptr);

    private:
        std::string path_;
        uint64_t offset_ = 0;
        std::map<uint64_t, std::map<uint32_t, CaptureHierarchy>> pending_;
        int pendingPTank_ = -1; // a record 12 waiting for its atomic's record 3
        uint32_t pendingClear_ = 0; // record 16 modes waiting for the next camera
        // A geometry address written again holds another geometry (a level load reused it): its
        // key is the address with a load count above the 32 MB of RAM (bit 25 up), so atomics
        // after it link to the new one and those before keep the old.
        std::unordered_map<uint32_t, uint32_t> geometryKey_;
    };

    // The disc geometry a captured geometry is: same triangle and vertex counts and material
    // names. nullptr if none.
    const Geometry *match(const Level &level, const CaptureGeometry &g);
    // Every disc geometry with the same counts and material names. A level can hold copies of one
    // room section at different places (PRES: two corridor pieces of 200 triangles, 15,000 units
    // apart), told apart only by where the captured atomic is (the viewer's matchAny).
    std::vector<const Geometry *> matches(const Level &level, const CaptureGeometry &g);
    // The last resort, after match() failed in every file: the same triangle, vertex and material
    // counts whatever the names (the game renames textures at run time: menu panels' _ingameSOLID
    // and _highlight versions). The viewer then draws with the captured textures.
    const Geometry *matchByCounts(const Level &level, const CaptureGeometry &g);
}
