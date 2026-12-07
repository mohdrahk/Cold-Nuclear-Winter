// See cwasset.h. Layouts are documented in tools/render/rwps2.py and docs/NATIVE_PORT.md (R1).

#include "cwasset.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <optional>

namespace cw::asset
{
    namespace
    {
        constexpr uint32_t kStruct = 0x01, kString = 0x02, kExtension = 0x03, kTexture = 0x06,
                           kMaterial = 0x07, kMatList = 0x08, kGeometry = 0x0F, kClump = 0x10,
                           kRaster = 0x15, kTexDictionary = 0x16, kGeometryList = 0x1A, kRwsAsset = 0x716;
        constexpr uint32_t kPrelit = 0x08, kTextured = 0x04, kTextured2 = 0x80, kNative = 0x01000000;

        struct Bytes
        {
            const uint8_t *p;
            size_t n;
            uint32_t u32(size_t at) const
            {
                uint32_t v = 0;
                if (at + 4 <= n)
                    std::memcpy(&v, p + at, 4);
                return v;
            }
            float f32(size_t at) const
            {
                float v = 0;
                if (at + 4 <= n)
                    std::memcpy(&v, p + at, 4);
                return v;
            }
            uint64_t u64(size_t at) const
            {
                uint64_t v = 0;
                if (at + 8 <= n)
                    std::memcpy(&v, p + at, 8);
                return v;
            }
        };

        struct Chunk
        {
            uint32_t id;
            size_t body, end;
        };

        std::vector<Chunk> chunks(const Bytes &b, size_t start, size_t end)
        {
            std::vector<Chunk> out;
            size_t at = start;
            while (at + 12 <= end)
            {
                const uint32_t id = b.u32(at), size = b.u32(at + 4);
                const size_t body = at + 12;
                if (body + size > end)
                    break;
                out.push_back({id, body, body + size});
                at = body + size;
            }
            return out;
        }

        std::optional<Chunk> child(const Bytes &b, size_t start, size_t end, uint32_t id)
        {
            for (const Chunk &c : chunks(b, start, end))
                if (c.id == id)
                    return c;
            return std::nullopt;
        }

        std::string cstr(const Bytes &b, size_t start, size_t end)
        {
            std::string s;
            for (size_t i = start; i < end && i < b.n && b.p[i]; ++i)
                s.push_back(static_cast<char>(b.p[i]));
            return s;
        }

        std::string lower(std::string s)
        {
            for (char &c : s)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }

        // ---- geometry

        bool readGeometry(const Bytes &b, const Chunk &geo, Geometry &g)
        {
            const auto st = child(b, geo.body, geo.end, kStruct);
            if (!st)
                return false;
            size_t at = st->body;
            g.flags = b.u32(at);
            g.numTriangles = b.u32(at + 4);
            g.numVertices = b.u32(at + 8);
            const uint32_t morphs = b.u32(at + 12);
            at += 16;
            if (g.flags & kNative)
                return false;
            const uint32_t n = g.numVertices;
            if (g.flags & kPrelit)
            {
                g.prelit.resize(n);
                for (uint32_t i = 0; i < n; ++i)
                    g.prelit[i] = b.u32(at + 4u * i);
                at += 4u * n;
            }
            uint32_t sets = (g.flags >> 16) & 0xFF;
            if (sets == 0)
                sets = (g.flags & kTextured2) ? 2u : (g.flags & kTextured) ? 1u : 0u;
            for (uint32_t s = 0; s < sets; ++s)
            {
                if (s < 2)
                {
                    auto &uv = s == 0 ? g.uvs : g.uvs2;
                    uv.resize(2u * n);
                    for (uint32_t i = 0; i < 2u * n; ++i)
                        uv[i] = b.f32(at + 4u * i);
                }
                at += 8u * n;
            }
            g.triangles.resize(g.numTriangles);
            for (auto &t : g.triangles)
            {
                const uint32_t a = b.u32(at), c = b.u32(at + 4);
                t.v[0] = static_cast<uint16_t>(a >> 16);
                t.v[1] = static_cast<uint16_t>(a & 0xFFFF);
                t.v[2] = static_cast<uint16_t>(c >> 16);
                t.material = static_cast<uint16_t>(c & 0xFFFF);
                at += 8;
            }
            if (morphs == 0)
                return false;
            const uint32_t hasVertices = b.u32(at + 16), hasNormals = b.u32(at + 20);
            at += 24;
            if (!hasVertices)
                return false;
            g.positions.resize(3u * n);
            for (uint32_t i = 0; i < 3u * n; ++i)
                g.positions[i] = b.f32(at + 4u * i);
            if (hasNormals)
            {
                g.normals.resize(3u * n);
                for (uint32_t i = 0; i < 3u * n; ++i)
                    g.normals[i] = b.f32(at + 12u * n + 4u * i);
            }
            if (const auto ml = child(b, geo.body, geo.end, kMatList))
                for (const Chunk &m : chunks(b, ml->body, ml->end))
                {
                    if (m.id != kMaterial)
                        continue;
                    std::string name;
                    if (const auto tex = child(b, m.body, m.end, kTexture))
                        if (const auto s = child(b, tex->body, tex->end, kString))
                            name = cstr(b, s->body, s->end);
                    g.materials.push_back(name);
                    const auto mst = child(b, m.body, m.end, kStruct);
                    g.colours.push_back(mst ? b.u32(mst->body + 4) : 0xFFFFFFFFu);
                    // RpMaterial struct: flags, colour, unused, textured, then (3.x) the surface
                    // properties ambient, specular, diffuse.
                    const bool hasSurface = mst && mst->end - mst->body >= 28;
                    g.surface.push_back(hasSurface ? b.f32(mst->body + 16) : 1.f);
                    g.surface.push_back(hasSurface ? b.f32(mst->body + 20) : 1.f);
                    g.surface.push_back(hasSurface ? b.f32(mst->body + 24) : 1.f);
                    // MatFX (0x120): u32 effects; DUAL (4) is u32 4, srcBlend, dstBlend, hasTexture,
                    // then the texture chunk (librw matfx.cpp).
                    std::string dual;
                    if (const auto ext = child(b, m.body, m.end, kExtension))
                        if (const auto fx = child(b, ext->body, ext->end, 0x120))
                            if (b.u32(fx->body) == 4 && b.u32(fx->body + 4) == 4 && b.u32(fx->body + 16))
                                if (const auto tex = child(b, fx->body + 20, fx->end, kTexture))
                                    if (const auto s = child(b, tex->body, tex->end, kString))
                                        dual = cstr(b, s->body, s->end);
                    g.lightmaps.push_back(dual);
                    // DUALUVTRANSFORM (6): u32 6, then the UV transform (u32 5, no data) and the
                    // dual pass (u32 4, srcBlend, dstBlend, hasTexture, the texture chunk), in
                    // either order. Only the additive ones (rwBLENDONE to rwBLENDONE) are kept.
                    std::string additiveDual;
                    if (const auto ext = child(b, m.body, m.end, kExtension))
                        if (const auto fx = child(b, ext->body, ext->end, 0x120))
                            if (fx->end - fx->body >= 24 && b.u32(fx->body) == 6)
                            {
                                size_t at = fx->body + 4;
                                if (b.u32(at) == 5)
                                    at += 4;
                                if (at + 16 <= fx->end && b.u32(at) == 4 && b.u32(at + 4) == 2 && b.u32(at + 8) == 2 &&
                                    b.u32(at + 12))
                                    if (const auto tex = child(b, at + 16, fx->end, kTexture))
                                        if (const auto s = child(b, tex->body, tex->end, kString))
                                            additiveDual = cstr(b, s->body, s->end);
                            }
                    g.additiveDuals.push_back(additiveDual);
                    // ENVMAP (2): u32 2, f32 coefficient, u32 frame buffer alpha, u32 hasTexture,
                    // then the texture chunk, at the same offsets as the dual pass.
                    std::string env;
                    float coefficient = 0.f;
                    if (const auto ext = child(b, m.body, m.end, kExtension))
                        if (const auto fx = child(b, ext->body, ext->end, 0x120))
                            if (fx->end - fx->body >= 20 && b.u32(fx->body) == 2 && b.u32(fx->body + 4) == 2 &&
                                b.u32(fx->body + 16))
                                if (const auto tex = child(b, fx->body + 20, fx->end, kTexture))
                                    if (const auto s = child(b, tex->body, tex->end, kString))
                                    {
                                        env = cstr(b, s->body, s->end);
                                        coefficient = b.f32(fx->body + 8);
                                    }
                    g.envMaps.push_back(env);
                    g.envCoefficients.push_back(coefficient);
                }
            // Skin PLG (librw skin.cpp, readSkin): u8 numBones, numUsedBones, maxWeights, pad;
            // usedBones[numUsedBones]; indices[4 * n]; weights[4 * n] floats; then per bone an
            // inverse matrix of 16 floats (the old format puts a u32 before each; not this one).
            if (const auto ext = child(b, geo.body, geo.end, kExtension))
                if (const auto sk = child(b, ext->body, ext->end, 0x116))
                {
                    size_t s = sk->body;
                    const uint32_t bones = b.p[s], used = b.p[s + 1];
                    const bool oldFormat = used == 0; // before 3.4: no used-bone list, 0xdeaddead per matrix
                    s += 4 + used;
                    g.numBones = bones;
                    g.boneIndices.assign(b.p + s, b.p + s + 4u * n);
                    s += 4u * n;
                    g.boneWeights.resize(4u * n);
                    for (uint32_t i = 0; i < 4u * n; ++i)
                        g.boneWeights[i] = b.f32(s + 4u * i);
                    s += 16u * n;
                    g.inverseBind.resize(16u * bones);
                    for (uint32_t i = 0; i < bones; ++i)
                    {
                        if (oldFormat)
                            s += 4;
                        for (uint32_t k = 0; k < 16; ++k)
                            g.inverseBind[16u * i + k] = b.f32(s + 4u * k);
                        s += 64;
                    }
                }
            for (const auto &t : g.triangles)
                if (t.v[0] >= n || t.v[1] >= n || t.v[2] >= n)
                    return false;
            return true;
        }

        // ---- textures

        uint32_t swizzle(uint32_t x, uint32_t y, uint32_t logw)
        {
            auto X = [&](int i) { return (x >> i) & 1u; };
            auto Y = [&](int i) { return (y >> i) & 1u; };
            x ^= (Y(1) ^ Y(2)) << 2;
            const uint32_t nx = (x & 7u) | ((x >> 1) & ~7u);
            const uint32_t ny = (y & 1u) | ((y >> 1) & ~1u);
            const uint32_t nn = Y(1) | X(3) << 1;
            return nn | nx << 2 | ny << (logw - 1 + 2);
        }

        struct Upload
        {
            size_t data = 0;
            uint32_t rrw = 0, rrh = 0;
            bool found = false;
        };

        // A level's GIF upload header: GIFtag with 3 or 4 A+D registers, then the IMAGE tag.
        Upload gifImage(const Bytes &b, size_t at)
        {
            Upload u;
            const uint64_t tag = b.u64(at);
            const uint32_t nloop = static_cast<uint32_t>(tag & 0x7FFF);
            if ((nloop != 3 && nloop != 4) || ((tag >> 60) & 0xF) != 1)
                return u;
            for (uint32_t i = 0; i < nloop; ++i)
            {
                const uint64_t value = b.u64(at + 16 + 16 * i), reg = b.u64(at + 24 + 16 * i);
                if ((reg & 0xFF) == 0x52)
                {
                    u.rrw = static_cast<uint32_t>(value & 0xFFF);
                    u.rrh = static_cast<uint32_t>((value >> 32) & 0xFFF);
                    u.found = true;
                }
            }
            u.data = at + 16 + 16 * nloop + 16;
            return u;
        }

        void decodeTexture(Texture &t, const Bytes &pix, const Bytes &pal)
        {
            const int w = t.width, h = t.height;
            const size_t n = static_cast<size_t>(w) * h;
            const Upload up = gifImage(pix, 0);
            const size_t start = up.found ? up.data : 0;
            t.rgba.assign(n * 4, 0);
            if (t.depth == 4 || t.depth == 8)
            {
                std::vector<uint8_t> idx(n);
                for (size_t i = 0; i < n; ++i)
                {
                    const size_t byte = start + (t.depth == 8 ? i : i / 2);
                    const uint8_t v = byte < pix.n ? pix.p[byte] : 0;
                    idx[i] = t.depth == 8 ? v : (i & 1 ? v >> 4 : v & 0xF);
                }
                if (up.found && (up.rrw != static_cast<uint32_t>(w) || up.rrh != static_cast<uint32_t>(h)))
                {
                    uint32_t logw = 0;
                    while ((1 << logw) < w)
                        ++logw;
                    logw = std::max(logw, 1u);
                    const uint32_t mask = (1u << (logw + 2)) - 1;
                    std::vector<uint8_t> src = idx;
                    for (int y = 0; y < h; y += 4)
                    {
                        const size_t base = static_cast<size_t>(y) << logw;
                        for (int i = 0; i < 4 && y + i < h; ++i)
                            for (int x = 0; x < w; ++x)
                            {
                                const size_t s = base + (swizzle(x, y + i, logw) & mask);
                                idx[static_cast<size_t>(y + i) * w + x] = s < src.size() ? src[s] : 0;
                            }
                    }
                }
                const Upload pu = gifImage(pal, 0);
                const size_t pstart = pu.found ? pu.data : 0;
                const uint32_t count = t.depth == 8 ? 256 : 16;
                std::vector<uint8_t> palette(count * 4);
                for (uint32_t i = 0; i < count; ++i)
                {
                    uint32_t j = i;
                    if (t.depth == 8)
                        j = (i & ~0x18u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
                    for (int c = 0; c < 4; ++c)
                    {
                        const size_t o = pstart + 4 * j + c;
                        uint8_t v = o < pal.n ? pal.p[o] : 0;
                        if (c == 3)
                            v = static_cast<uint8_t>(std::min(255, v * 2));
                        palette[4 * i + c] = v;
                    }
                }
                for (size_t i = 0; i < n; ++i)
                    std::memcpy(&t.rgba[4 * i], &palette[4 * (idx[i] % count)], 4);
            }
            else if (t.depth == 32)
            {
                for (size_t i = 0; i < n * 4 && start + i < pix.n; ++i)
                    t.rgba[i] = (i % 4 == 3) ? static_cast<uint8_t>(std::min(255, pix.p[start + i] * 2)) : pix.p[start + i];
            }
            else if (t.depth == 16)
            {
                for (size_t i = 0; i < n && start + 2 * i + 1 < pix.n; ++i)
                {
                    const uint16_t v = static_cast<uint16_t>(pix.p[start + 2 * i] | pix.p[start + 2 * i + 1] << 8);
                    t.rgba[4 * i] = static_cast<uint8_t>((v & 31) << 3);
                    t.rgba[4 * i + 1] = static_cast<uint8_t>(((v >> 5) & 31) << 3);
                    t.rgba[4 * i + 2] = static_cast<uint8_t>(((v >> 10) & 31) << 3);
                    t.rgba[4 * i + 3] = (v & 0x8000) ? 255 : 0;
                }
            }
        }

        void readTexDictionary(const Bytes &b, size_t start, size_t end, Level &level)
        {
            const auto td = child(b, start, end, kTexDictionary);
            if (!td)
                return;
            for (const Chunk &r : chunks(b, td->body, td->end))
            {
                if (r.id != kRaster)
                    continue;
                const auto parts = chunks(b, r.body, r.end);
                if (parts.size() < 4 || std::memcmp(b.p + parts[0].body, "PS2\0", 4) != 0)
                    continue;
                const auto inner = chunks(b, parts[3].body, parts[3].end);
                if (inner.size() < 2)
                    continue;
                Texture t;
                t.name = cstr(b, parts[1].body, parts[1].end);
                const size_t h = inner[0].body;
                t.width = static_cast<int>(b.u32(h));
                t.height = static_cast<int>(b.u32(h + 4));
                t.depth = static_cast<int>(b.u32(h + 8));
                const uint32_t pixelSize = b.u32(h + 0x30), paletteSize = b.u32(h + 0x34);
                if (t.width <= 0 || t.height <= 0 || t.width > 4096 || t.height > 4096)
                    continue;
                const size_t body = inner[1].body;
                const Bytes pix{b.p + body, std::min<size_t>(pixelSize, inner[1].end - body)};
                const size_t palAt = body + pixelSize;
                const Bytes pal{b.p + std::min(palAt, inner[1].end),
                                palAt < inner[1].end ? std::min<size_t>(paletteSize, inner[1].end - palAt) : 0};
                decodeTexture(t, pix, pal);
                level.textures.emplace(lower(t.name), std::move(t));
            }
        }
    }

    Level loadLevel(const std::vector<uint8_t> &file)
    {
        Level level;
        const Bytes b{file.data(), file.size()};
        for (const Chunk &a : chunks(b, 0, b.n))
        {
            if (a.id != kRwsAsset)
                continue;
            // Asset header: u32 length (counting itself), name, GUID, type, source path; then
            // u32 0, u32 size, and the asset's RenderWare stream.
            const uint32_t header = b.u32(a.body);
            size_t q = a.body + 4;
            auto lstr = [&](size_t &at)
            {
                const uint32_t len = b.u32(at);
                std::string s = cstr(b, at + 4, at + 4 + len);
                at += 4 + len;
                return s;
            };
            const std::string name = lstr(q);
            q += 16;
            const std::string kind = lstr(q);
            const size_t start = a.body + header + 8;
            if (start >= a.end)
                continue;
            if (kind == "rwID_TEXDICTIONARY")
            {
                readTexDictionary(b, start, a.end, level);
                continue;
            }
            if (kind != "rwID_CLUMP" && kind != "SimpleHead" && kind != "DestroyedClump" && kind != "TalkingHead" &&
                kind != "ChumSet")
                continue;
            const auto clump = child(b, start, a.end, kClump);
            if (!clump)
                continue;
            const auto gl = child(b, clump->body, clump->end, kGeometryList);
            if (!gl)
                continue;
            for (const Chunk &g : chunks(b, gl->body, gl->end))
            {
                if (g.id != kGeometry)
                    continue;
                Geometry geo;
                geo.asset = name;
                if (readGeometry(b, g, geo))
                    level.geometries.push_back(std::move(geo));
            }
        }
        return level;
    }

    bool CaptureReader::open(const std::string &path, std::string *error)
    {
        path_ = path;
        offset_ = 0;
        pending_.clear();
        pendingPTank_ = -1;
        std::ifstream in(path, std::ios::binary);
        uint8_t header[8] = {};
        in.read(reinterpret_cast<char *>(header), 8);
        const Bytes b{header, static_cast<size_t>(in.gcount())};
        if (b.n < 8 || b.u32(0) != 0x43535743u || b.u32(4) < 1u || b.u32(4) > 4u)
        {
            if (error)
                *error = "not a CWSC version 1 to 4 capture";
            return false;
        }
        offset_ = 8;
        return true;
    }

    size_t CaptureReader::poll(Capture &out)
    {
        std::ifstream in(path_, std::ios::binary);
        in.seekg(0, std::ios::end);
        const uint64_t size = static_cast<uint64_t>(in.tellg());
        if (size <= offset_ + 8)
            return 0;
        in.seekg(static_cast<std::streamoff>(offset_));
        std::vector<uint8_t> data(static_cast<size_t>(size - offset_));
        in.read(reinterpret_cast<char *>(data.data()), static_cast<std::streamsize>(data.size()));
        data.resize(static_cast<size_t>(in.gcount()));
        size_t used = 0;
        const size_t frames = feed(data.data(), data.size(), out, &used);
        offset_ += used;
        return frames;
    }

    size_t CaptureReader::feed(const uint8_t *bytes, size_t n, Capture &out, size_t *consumed)
    {
        const Bytes b{bytes, n};
        const size_t framesBefore = out.frames.size();
        size_t at = 0;
        CaptureFrame *frame = out.frames.empty() ? nullptr : &out.frames.back();
        auto &pending = pending_;
        auto floats = [&](size_t from, float *dst, int count)
        {
            for (int i = 0; i < count; ++i)
                dst[i] = b.f32(from + 4 * i);
        };
        while (at + 8 <= b.n)
        {
            const uint32_t kind = b.u32(at), size = b.u32(at + 4);
            const size_t p = at + 8;
            if (p + size > b.n)
                break;
            at = p + size;
            if (kind == 1)
            {
                CaptureCamera c;
                c.frame = b.u64(p);
                c.camera = b.u32(p + 8);
                c.width = static_cast<int>(b.u32(p + 16));
                c.height = static_cast<int>(b.u32(p + 20));
                floats(p + 24, c.view, 16);
                floats(p + 88, c.ltm, 16);
                floats(p + 152, c.window, 2);
                floats(p + 160, c.offset, 2);
                c.nearPlane = b.f32(p + 168);
                c.farPlane = b.f32(p + 172);
                c.fogPlane = b.f32(p + 176);
                if (size >= 184)
                    c.projection = b.u32(p + 180);
                c.clear = pendingClear_;
                pendingClear_ = 0;
                if (!frame || frame->frame != c.frame)
                {
                    out.frames.push_back({});
                    frame = &out.frames.back();
                    frame->frame = c.frame;
                    if (auto it = pending.find(c.frame); it != pending.end())
                    {
                        frame->hierarchies = std::move(it->second);
                        pending.erase(it);
                    }
                }
                frame->cameras.push_back(c);
            }
            else if (kind == 3 && frame)
            {
                CaptureAtomic a;
                a.cameraIndex = frame->cameras.empty() ? 0u : static_cast<uint32_t>(frame->cameras.size() - 1);
                a.atomic = b.u32(p);
                a.geometry = b.u32(p + 4);
                if (const auto k = geometryKey_.find(a.geometry); k != geometryKey_.end())
                    a.geometry = k->second;
                a.frame = b.u32(p + 8);
                a.clump = b.u32(p + 12);
                a.pipeline = b.u32(p + 16);
                a.callback = b.u32(p + 20);
                floats(p + 24, a.ltm, 16);
                floats(p + 88, a.sphere, 4);
                if (size >= 104 + 32 + 64)
                {
                    for (int i = 0; i < 8; ++i)
                        a.states[i] = b.u32(p + 104 + 4 * i);
                    for (int i = 0; i < 16; ++i)
                        a.plugin[i] = b.u32(p + 136 + 4 * i);
                    a.hasStates = true;
                }
                if (size >= 200 + 4)
                {
                    const uint32_t n = b.u32(p + 200);
                    for (uint32_t i = 0; i < n && 204 + 4 * (i + 1) <= size; ++i)
                        a.materialColours.push_back(b.u32(p + 204 + 4 * i));
                    for (uint32_t i = 0; i < n && 204 + 4 * (n + i + 1) <= size; ++i)
                        a.materialRasters.push_back(b.u32(p + 204 + 4 * (n + i)));
                }
                if (!frame->lightSets.empty())
                    a.lightSet = static_cast<int>(frame->lightSets.size() - 1);
                if (pendingPTank_ >= 0 && static_cast<size_t>(pendingPTank_) < frame->ptanks.size() &&
                    frame->ptanks[static_cast<size_t>(pendingPTank_)].atomic == a.atomic)
                    a.ptank = pendingPTank_;
                pendingPTank_ = -1;
                if (!frame->vuLights.empty())
                    a.vuLights = static_cast<int>(frame->vuLights.size() - 1);
                frame->atomics.push_back(a);
            }
            else if (kind == 8 && frame && b.u64(p) == frame->frame)
            {
                CaptureIm2D d;
                d.cameraIndex = b.u32(p + 8);
                d.primitive = b.u32(p + 12);
                const uint32_t count = b.u32(p + 16), numIndices = b.u32(p + 20);
                d.raster = b.u32(p + 24);
                for (int i = 0; i < 8; ++i)
                    d.states[i] = b.u32(p + 28 + 4 * i);
                d.vertices.resize(16u * count);
                for (uint32_t i = 0; i < 16u * count; ++i)
                    d.vertices[i] = b.f32(p + 60 + 4 * i);
                d.indices.resize(numIndices);
                for (uint32_t i = 0; i < numIndices; ++i)
                {
                    const size_t o = p + 60 + 64u * count + 2u * i;
                    d.indices[i] = static_cast<uint16_t>(o + 1 < b.n ? b.p[o] | b.p[o + 1] << 8 : 0);
                }
                if (const size_t after = p + 60 + 64u * count + 2u * numIndices; after + 4 <= p + size)
                    d.filterBlend = static_cast<int32_t>(b.u32(after));
                frame->im2d.push_back(std::move(d));
            }
            else if (kind == 11 && frame && b.u64(p) == frame->frame)
            {
                const uint32_t count = b.u32(p + 12);
                std::vector<CaptureLight> set;
                for (uint32_t i = 0; i < count && p + 16 + 96u * (i + 1) <= p + size; ++i)
                {
                    const size_t e = p + 16 + 96u * i;
                    CaptureLight l;
                    l.light = b.u32(e);
                    l.type = b.p[e + 4];
                    l.flags = b.p[e + 5];
                    l.radius = b.f32(e + 8);
                    floats(e + 12, l.colour, 4);
                    l.minusCosAngle = b.f32(e + 28);
                    floats(e + 32, l.ltm, 16);
                    set.push_back(l);
                }
                frame->lightSets.push_back(std::move(set));
            }
            else if (kind == 12 && frame && b.u64(p) == frame->frame && size >= 28 + 0xF0)
            {
                CapturePTank t;
                t.atomic = b.u32(p + 8);
                t.maxCount = b.u32(p + 12);
                t.active = b.u32(p + 16);
                t.structure = b.u32(p + 20);
                const size_t d = p + 24; // RpPTankData
                t.flags = b.u32(d + 0x58);
                t.srcBlend = b.u32(d + 0x5C);
                t.dstBlend = b.u32(d + 0x60);
                t.vertexAlpha = b.u32(d + 0x64);
                floats(d + 0x68, t.centre, 2);
                floats(d + 0x70, t.size, 2);
                t.rotate = b.f32(d + 0x78);
                std::memcpy(t.colour, b.p + d + 0x7C, 4);
                std::memcpy(t.vertexColours, b.p + d + 0x80, 16);
                floats(d + 0x90, t.uv, 8);
                floats(d + 0xB0, t.matrix, 16);
                size_t c = d + 0xF0;
                while (c + 8 <= p + size)
                {
                    const uint32_t index = b.u32(c), bytes = b.u32(c + 4);
                    c += 8;
                    const size_t total = static_cast<size_t>(bytes) * t.active;
                    if (c + total > p + size)
                        break;
                    auto copyFloats = [&](std::vector<float> &v)
                    {
                        v.resize(total / 4);
                        for (size_t i = 0; i < v.size(); ++i)
                            v[i] = b.f32(c + 4 * i);
                    };
                    switch (index)
                    {
                    case 0: copyFloats(t.positions); break;
                    case 1: copyFloats(t.matrices); break;
                    case 2: copyFloats(t.normals); break;
                    case 3: copyFloats(t.sizes); break;
                    case 4: t.colours.assign(b.p + c, b.p + c + total); break;
                    case 5: t.vertexColour.assign(b.p + c, b.p + c + total); break;
                    case 6: copyFloats(t.rotations); break;
                    case 7: copyFloats(t.uv2); break;
                    case 8: copyFloats(t.uv4); break;
                    default: break;
                    }
                    c += total;
                }
                pendingPTank_ = static_cast<int>(frame->ptanks.size());
                frame->ptanks.push_back(std::move(t));
            }
            else if (kind == 9)
                out.rasters[b.u32(p)] = std::vector<uint8_t>(b.p + p + 4, b.p + p + size);
            else if (kind == 14 && frame && b.u64(p) == frame->frame && size >= 132)
            {
                CaptureIm3D d;
                d.cameraIndex = b.u32(p + 8);
                d.primitive = b.u32(p + 12);
                d.flags = b.u32(p + 16);
                const uint32_t count = b.u32(p + 20), numIndices = b.u32(p + 24);
                d.raster = b.u32(p + 28);
                for (int i = 0; i < 8; ++i)
                    d.states[i] = b.u32(p + 32 + 4 * i);
                floats(p + 64, d.ltm, 16);
                const size_t v = p + 128;
                if (v + 36u * count + 2u * numIndices <= p + size)
                {
                    d.vertices.resize(9u * count);
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const size_t e = v + 36u * i;
                        d.vertices[9u * i + 0] = b.f32(e);
                        d.vertices[9u * i + 1] = b.f32(e + 4);
                        d.vertices[9u * i + 2] = b.f32(e + 8);
                        for (int k = 0; k < 4; ++k)
                            d.vertices[9u * i + 3 + k] = b.p[e + 12 + k];
                        d.vertices[9u * i + 7] = b.f32(e + 28);
                        d.vertices[9u * i + 8] = b.f32(e + 32);
                    }
                    d.indices.resize(numIndices);
                    for (uint32_t i = 0; i < numIndices; ++i)
                    {
                        const size_t o = v + 36u * count + 2u * i;
                        d.indices[i] = static_cast<uint16_t>(b.p[o] | b.p[o + 1] << 8);
                    }
                    const size_t after = v + 36u * count + 2u * numIndices;
                    if (after + 4 <= p + size)
                        d.handlerBlend = static_cast<int>(b.u32(after));
                    frame->im3d.push_back(std::move(d));
                }
            }
            else if (kind == 15 && frame && b.u64(p) == frame->frame && size >= 12)
                frame->moviePlaying = (b.u32(p + 8) & 1u) != 0;
            else if (kind == 13)
                out.files.push_back(cstr(b, p + 4, p + size));
            else if (kind == 19 && frame && b.u64(p) == frame->frame && size >= 20 + 26 * 16)
            {
                // After the atomic rendered: its own uploads are in, so it is that atomic's.
                CaptureFrame::VuLights v;
                for (int c = 0; c < 4; ++c)
                    v.counts[c] = b.u32(p + 20 + 4 * c);
                for (int q = 0; q < 26; ++q)
                    floats(p + 20 + 16 * q, v.q[q], 4);
                frame->vuLights.push_back(v);
                if (!frame->atomics.empty() && frame->atomics.back().atomic == b.u32(p + 8))
                    frame->atomics.back().vuLights = static_cast<int>(frame->vuLights.size() - 1);
            }
            else if (kind == 20 && frame && size >= 8 && !frame->atomics.empty() &&
                     frame->atomics.back().atomic == b.u32(p))
            {
                // Right after the atomic's record 3: its materials' MatFX base UV transforms.
                CaptureAtomic &a = frame->atomics.back();
                const uint32_t n = b.u32(p + 4);
                for (uint32_t i = 0; i < n && 8 + 68 * (i + 1) <= size; ++i)
                {
                    const size_t at = p + 8 + 68 * i;
                    float m[16];
                    floats(at + 4, m, 16);
                    a.uvTransformOn.push_back(b.u32(at) != 0u ? 1u : 0u);
                    for (const int k : {0, 1, 4, 5, 12, 13})
                        a.uvTransforms.push_back(m[k]);
                }
            }
            else if (kind == 23 && frame && size >= 8 && !frame->atomics.empty() &&
                     frame->atomics.back().atomic == b.u32(p))
            {
                // Right after the atomic's record 3: its morph weights.
                CaptureAtomic &a = frame->atomics.back();
                const uint32_t n = b.u32(p + 4);
                for (uint32_t i = 0; i < n && 8 + 4 * (i + 1) <= size; ++i)
                    a.morphWeights.push_back(b.f32(p + 8 + 4 * i));
            }
            else if (kind == 22 && size >= 12)
            {
                // By the plain guest address: the geometry's record 5 is rewritten (and re-keyed)
                // as the game switches a face's lighting between passes, the targets are not.
                const uint32_t key = b.u32(p);
                CaptureMorph m;
                m.numVertices = b.u32(p + 4);
                const uint32_t n = b.u32(p + 8);
                size_t q = p + 12;
                const size_t end = p + size;
                bool ok = true;
                for (uint32_t t = 0; t < n && ok; ++t)
                {
                    if (q + 12 > end)
                    {
                        ok = false;
                        break;
                    }
                    CaptureMorph::Target target;
                    target.flags = b.u32(q);
                    const uint32_t runBytes = b.u32(q + 4), deltas = b.u32(q + 8);
                    q += 12;
                    const size_t runsAt = q;
                    q += (runBytes + 3u) & ~3u;
                    size_t need = 0;
                    for (const uint32_t bit : {0x02u, 0x10u, 0x08u, 0x04u})
                        if (target.flags & bit)
                            need += static_cast<size_t>(deltas) * (bit == 0x08u ? 4u : bit == 0x04u ? 8u : 12u);
                    if (q + need > end)
                    {
                        ok = false;
                        break;
                    }
                    uint32_t vertex = 0;
                    for (uint32_t r = 0; r < runBytes; ++r)
                    {
                        const uint8_t run = b.p[runsAt + r];
                        const uint32_t count = run & 0x7Fu;
                        if (run & 0x80u)
                            for (uint32_t i = 0; i < count; ++i)
                                target.vertices.push_back(vertex + i);
                        vertex += count;
                    }
                    if (target.vertices.size() != deltas)
                    {
                        ok = false;
                        break;
                    }
                    auto take = [&](std::vector<float> &dst, uint32_t per)
                    {
                        dst.resize(static_cast<size_t>(deltas) * per);
                        for (size_t i = 0; i < dst.size(); ++i)
                            dst[i] = b.f32(q + 4 * i);
                        q += 4 * dst.size();
                    };
                    if (target.flags & 0x02u)
                        take(target.positions, 3);
                    if (target.flags & 0x10u)
                        take(target.normals, 3);
                    if (target.flags & 0x08u)
                        q += 4ull * deltas; // prelit deltas: not applied
                    if (target.flags & 0x04u)
                        take(target.uvs, 2);
                    m.targets.push_back(std::move(target));
                }
                if (ok)
                    out.morphs[key] = std::move(m);
            }
            else if (kind == 21 && frame && size >= 24 && b.u64(p) == frame->frame)
            {
                const uint32_t w = b.u32(p + 8), h = b.u32(p + 12);
                if (w > 0 && h > 0 && w <= 1024 && h <= 1024 && 24ull + 4ull * w * h <= size)
                {
                    frame->movie.width = w;
                    frame->movie.height = h;
                    frame->movie.x = static_cast<int32_t>(b.u32(p + 16));
                    frame->movie.y = static_cast<int32_t>(b.u32(p + 20));
                    auto px = std::make_shared<std::vector<uint8_t>>(b.p + p + 24, b.p + p + 24 + 4ull * w * h);
                    for (size_t i = 3; i < px->size(); i += 4)
                        (*px)[i] = 255u;
                    frame->movie.rgba = std::move(px);
                }
            }
            else if (kind == 16 && size >= 16)
                pendingClear_ |= b.u32(p + 12);
            else if (kind == 17 && size >= 16)
            {
                // u32 raster, width, height, serial; then width x height RGBA, alpha 0..0x80.
                const uint32_t w = b.u32(p + 4), h = b.u32(p + 8);
                if (w > 0 && h > 0 && w <= 4096 && h <= 4096 && 16ull + 4ull * w * h <= size)
                {
                    Capture::RasterPixels px;
                    px.width = w;
                    px.height = h;
                    px.rgba.assign(b.p + p + 16, b.p + p + 16 + 4ull * w * h);
                    for (size_t i = 3; i < px.rgba.size(); i += 4)
                        px.rgba[i] = static_cast<uint8_t>(std::min(255u, px.rgba[i] * 255u / 128u));
                    out.rasterPixels[static_cast<uint64_t>(b.u32(p)) << 32 | b.u32(p + 12)] = std::move(px);
                }
            }
            else if (kind == 18 && frame && size >= 32 && b.u64(p) == frame->frame)
            {
                CaptureFrame::RasterDraw d;
                d.raster = b.u32(p + 8);
                d.serial = b.u32(p + 12);
                d.x = static_cast<int32_t>(b.u32(p + 16));
                d.y = static_cast<int32_t>(b.u32(p + 20));
                d.w = static_cast<int32_t>(b.u32(p + 24));
                d.h = static_cast<int32_t>(b.u32(p + 28));
                d.cameraIndex = frame->cameras.empty() ? 0u : static_cast<uint32_t>(frame->cameras.size() - 1);
                frame->rasterDraws.push_back(d);
            }
            else if (kind == 10)
                out.rasterNames[b.u32(p + 4)] = cstr(b, p + 8, p + 40);
            else if (kind == 7)
            {
                CaptureHierarchy h;
                const uint64_t when = b.u64(p);
                h.address = b.u32(p + 8);
                h.flags = b.u32(p + 12);
                const uint32_t nodes = b.u32(p + 16);
                h.parent = b.u32(p + 20);
                floats(p + 24, h.parentLtm, 16);
                h.matrices.resize(16u * nodes);
                for (uint32_t i = 0; i < 16u * nodes; ++i)
                    h.matrices[i] = b.f32(p + 88 + 4 * i);
                // A hierarchy may update after the camera opened the same frame.
                if (frame && frame->frame == when)
                    frame->hierarchies[h.address] = std::move(h);
                else
                    pending[when][h.address] = std::move(h);
            }
            else if (kind == 5)
            {
                CaptureGeometry g;
                g.address = b.u32(p);
                if (const auto k = geometryKey_.find(g.address); k != geometryKey_.end())
                {
                    const uint32_t load = std::min<uint32_t>((k->second >> 25) + 1u, 127u);
                    const uint32_t key = g.address | load << 25;
                    k->second = key;
                    g.address = key;
                }
                else
                    geometryKey_[g.address] = g.address;
                g.flags = b.u32(p + 4);
                g.numTriangles = b.u32(p + 8);
                g.numVertices = b.u32(p + 12);
                const uint32_t count = b.u32(p + 28);
                for (uint32_t i = 0; i < count; ++i)
                    g.materials.push_back(cstr(b, p + 32 + 64 * i + 32, p + 32 + 64 * i + 64));
                out.geometries[g.address] = std::move(g);
            }
        }
        if (consumed)
            *consumed = at;
        // Hierarchies of frames that never got a camera update (skipped live frames) are dropped.
        if (!out.frames.empty())
            pending.erase(pending.begin(), pending.lower_bound(out.frames.back().frame));
        return out.frames.size() - framesBefore;
    }

    bool loadCapture(const std::string &path, Capture &out, std::string *error)
    {
        CaptureReader reader;
        if (!reader.open(path, error))
            return false;
        reader.poll(out);
        return true;
    }

    const Geometry *match(const Level &level, const CaptureGeometry &g)
    {
        for (const Geometry &d : level.geometries)
            if (d.numTriangles == g.numTriangles && d.numVertices == g.numVertices && d.materials == g.materials)
                return &d;
        // Skinned characters: at run time their materials carry no texture names (the game sets
        // the rasters itself), so match the counts and the number of materials on a skinned
        // disc geometry.
        const bool unnamed = std::all_of(g.materials.begin(), g.materials.end(), [](const std::string &s) { return s.empty(); });
        if (unnamed && !g.materials.empty())
            for (const Geometry &d : level.geometries)
                if (d.numBones && d.numTriangles == g.numTriangles && d.numVertices == g.numVertices &&
                    d.materials.size() == g.materials.size())
                    return &d;
        // Props whose textures the game assigns itself (BIO1's souvenir truck, crates, chairs,
        // grunt heads, 2026-11-20) are unnamed too: the same counts and number of materials on any
        // disc geometry. Where several fit (three head variants differing only in the face
        // texture), the first is taken: a head with another face beats no head.
        if (unnamed && !g.materials.empty())
            for (const Geometry &d : level.geometries)
                if (d.numTriangles == g.numTriangles && d.numVertices == g.numVertices &&
                    d.materials.size() == g.materials.size())
                    return &d;
        return nullptr;
    }

    std::vector<const Geometry *> matches(const Level &level, const CaptureGeometry &g)
    {
        std::vector<const Geometry *> out;
        for (const Geometry &d : level.geometries)
            if (d.numTriangles == g.numTriangles && d.numVertices == g.numVertices && d.materials == g.materials)
                out.push_back(&d);
        return out;
    }

    const Geometry *matchByCounts(const Level &level, const CaptureGeometry &g)
    {
        for (const Geometry &d : level.geometries)
            if (d.numTriangles == g.numTriangles && d.numVertices == g.numVertices &&
                d.materials.size() == g.materials.size() && !g.materials.empty())
                return &d;
        return nullptr;
    }
}
