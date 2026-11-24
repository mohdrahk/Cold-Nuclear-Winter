#!/usr/bin/env python3
"""RenderWare PS2 asset reader for Cold Winter: R1 of docs/NATIVE_PORT.md.

Reads a level file (a RenderWare Studio stream of named assets), the RenderWare streams inside
(clumps, texture dictionaries), and decodes PS2 native geometry (the DMA/VIF packets of the
Native Data PLG, the format librw's src/ps2/ps2.cpp reads) into vertices and triangles.

    python -I tools/render/rwps2.py LEVEL.DFF assets            # list the assets
    python -I tools/render/rwps2.py LEVEL.DFF formats           # unpack formats per geometry
    python -I tools/render/rwps2.py LEVEL.DFF obj NAME OUT.obj  # one clump as Wavefront OBJ

Game data is read, never written into the repository: outputs go under build/.
"""
import struct
import sys
from collections import Counter

# RenderWare chunk ids (rwcore.h, rpworld.h, plugin ids from librw)
STRUCT, STRING, EXTENSION = 0x01, 0x02, 0x03
TEXTURE, MATERIAL, MATLIST = 0x06, 0x07, 0x08
FRAMELIST, GEOMETRY, CLUMP, ATOMIC = 0x0E, 0x0F, 0x10, 0x14
GEOMETRYLIST, TEXDICTIONARY, RASTER = 0x1A, 0x16, 0x15
BINMESH, NATIVEDATA, SKIN = 0x50E, 0x510, 0x116

RWS_ASSET = 0x716


def chunks(data, start, end):
    """(id, payload start, payload end, version) of each chunk in data[start:end]."""
    at = start
    while at + 12 <= end:
        cid, size, ver = struct.unpack_from("<III", data, at)
        body = at + 12
        if body + size > end:
            break
        yield cid, body, body + size, ver
        at = body + size


def child(data, start, end, cid):
    for c in chunks(data, start, end):
        if c[0] == cid:
            return c
    return None


def lstr(data, at):
    n = struct.unpack_from("<I", data, at)[0]
    return data[at + 4:at + 4 + n].split(b"\0")[0].decode("latin-1"), at + 4 + n


def assets(data):
    """RenderWare Studio assets: (name, type, stream start, stream end)."""
    out = []
    for cid, body, end, _ in chunks(data, 0, len(data)):
        if cid != RWS_ASSET:
            continue
        header = struct.unpack_from("<I", data, body)[0]
        q = body + 4
        name, q = lstr(data, q)
        q += 16  # GUID
        kind, q = lstr(data, q)
        # After the header (its u32 length counts itself) come u32 0 and u32 the stream's
        # size, then the asset's RenderWare stream.
        start = body + header + 8
        out.append((name, kind, start, end))
    return out


def string_child(data, start, end):
    c = child(data, start, end, STRING)
    return data[c[1]:c[2]].split(b"\0")[0].decode("latin-1") if c else ""


# ---------------------------------------------------------------- geometry

class Mesh:
    def __init__(self, num_indices, material):
        self.num_indices = num_indices
        self.material = material
        self.native = None  # bytes of the DMA packet


class Geometry:
    def __init__(self):
        self.flags = self.num_tris = self.num_verts = self.num_morphs = 0
        self.materials = []  # texture names
        self.strip = False
        self.meshes = []


PRELIT, NORMALS_FLAG, TEXTURED, TEXTURED2, NATIVE = 0x08, 0x10, 0x04, 0x80, 0x01000000


def read_plain(g, data, at):
    """The vertex arrays of a non-native geometry (librw geometry.cpp, streamRead, RW >= 3.4):
    colours, texture coordinates, triangles, then the morph targets' vertices and normals."""
    n = g.num_verts
    g.colours = g.uvs = g.positions = g.normals = None
    if g.flags & PRELIT:
        g.colours = [struct.unpack_from("<4B", data, at + 4 * i) for i in range(n)]
        at += 4 * n
    sets = (g.flags >> 16) & 0xFF or (2 if g.flags & TEXTURED2 else 1 if g.flags & TEXTURED else 0)
    for s in range(sets):
        uv = [struct.unpack_from("<2f", data, at + 8 * i) for i in range(n)]
        if s == 0:
            g.uvs = uv
        at += 8 * n
    g.triangles = []
    for i in range(g.num_tris):
        a, b = struct.unpack_from("<II", data, at)
        g.triangles.append((a >> 16, a & 0xFFFF, b >> 16, b & 0xFFFF))  # v0, v1, v2, material
        at += 8
    if g.num_morphs:
        g.sphere = struct.unpack_from("<4f", data, at)
        has_v, has_n = struct.unpack_from("<ii", data, at + 16)
        at += 24
        if has_v:
            g.positions = [struct.unpack_from("<3f", data, at + 12 * i) for i in range(n)]
            at += 12 * n
        if has_n:
            g.normals = [struct.unpack_from("<3f", data, at + 12 * i) for i in range(n)]
            at += 12 * n


def read_geometry(data, start, end):
    g = Geometry()
    st = child(data, start, end, STRUCT)
    g.flags, g.num_tris, g.num_verts, g.num_morphs = struct.unpack_from("<IIII", data, st[1])
    if not g.flags & NATIVE:
        read_plain(g, data, st[1] + 16)
    ml = child(data, start, end, MATLIST)
    if ml:
        for cid, b, e, _ in chunks(data, ml[1], ml[2]):
            if cid != MATERIAL:
                continue
            tex = child(data, b, e, TEXTURE)
            g.materials.append(string_child(data, tex[1], tex[2]) if tex else "")
    ext = child(data, start, end, EXTENSION)
    if not ext:
        return g
    bm = child(data, ext[1], ext[2], BINMESH)
    if bm:
        flags, n, _total = struct.unpack_from("<III", data, bm[1])
        g.strip = flags == 1
        at = bm[1] + 12
        native = g.flags & 0x01000000
        for _ in range(n):
            ni, mi = struct.unpack_from("<II", data, at)
            g.meshes.append(Mesh(ni, mi))
            at += 8 + (0 if native else ni * 4)
    nd = child(data, ext[1], ext[2], NATIVEDATA)
    if nd:
        st = child(data, nd[1], nd[2], STRUCT)
        platform = struct.unpack_from("<I", data, st[1])[0]
        if platform == 4:
            at = st[1] + 4
            for m in g.meshes:
                size, _no_pointers = struct.unpack_from("<II", data, at)
                m.native = data[at + 8:at + 8 + size]
                at += 8 + size
    return g


def clump_frames(data, start, end):
    """World matrices of the clump's frames: each is (rows right, up, at, pos) composed with
    its parents (RwFrameList stream: 3x3 rotation, position, parent index, flags)."""
    clump = child(data, start, end, CLUMP)
    fl = child(data, clump[1], clump[2], FRAMELIST) if clump else None
    if not fl:
        return []
    st = child(data, fl[1], fl[2], STRUCT)
    n = struct.unpack_from("<I", data, st[1])[0]
    local, parent = [], []
    for i in range(n):
        v = struct.unpack_from("<12fiI", data, st[1] + 4 + 56 * i)
        local.append((v[0:3], v[3:6], v[6:9], v[9:12]))
        parent.append(v[12])
    world = [None] * n

    def mul(m, p):  # m (child local) then p (parent world): row-vector convention
        rows = []
        for r in m[:3]:
            rows.append(tuple(r[0] * p[0][k] + r[1] * p[1][k] + r[2] * p[2][k] for k in range(3)))
        pos = tuple(m[3][0] * p[0][k] + m[3][1] * p[1][k] + m[3][2] * p[2][k] + p[3][k] for k in range(3))
        return (rows[0], rows[1], rows[2], pos)

    def get(i):
        if world[i] is None:
            world[i] = local[i] if parent[i] < 0 else mul(local[i], get(parent[i]))
        return world[i]

    return [get(i) for i in range(n)]


def clump_atomics(data, start, end):
    """(frame index, geometry index) of each atomic in the clump."""
    clump = child(data, start, end, CLUMP)
    if not clump:
        return []
    out = []
    for cid, b, e, _ in chunks(data, clump[1], clump[2]):
        if cid == ATOMIC:
            st = child(data, b, e, STRUCT)
            out.append(struct.unpack_from("<II", data, st[1]))
    return out


def transform(p, m):
    return tuple(p[0] * m[0][k] + p[1] * m[1][k] + p[2] * m[2][k] + m[3][k] for k in range(3))


def clump_geometries(data, start, end):
    """The geometries of the clump stream at data[start:end]."""
    clump = child(data, start, end, CLUMP)
    if not clump:
        return []
    gl = child(data, clump[1], clump[2], GEOMETRYLIST)
    if not gl:
        return []
    return [read_geometry(data, b, e) for cid, b, e, _ in chunks(data, gl[1], gl[2]) if cid == GEOMETRY]


# ---------------------------------------------------------------- textures

def _swizzle(x, y, logw):
    """librw ps2raster.cpp swizzle(): where pixel (x, y) of a PSMT8/PSMT4 raster sits in the
    data the game uploads as PSMCT32/PSMCT16 (four rows at a time)."""
    def X(n):
        return (x >> n) & 1

    def Y(n):
        return (y >> n) & 1
    x ^= (Y(1) ^ Y(2)) << 2
    nx = (x & 7) | ((x >> 1) & ~7)
    ny = (y & 1) | ((y >> 1) & ~1)
    n = Y(1) | X(3) << 1
    return n | nx << 2 | ny << (logw - 1 + 2)


def _gif_image(buf, at):
    """Skip a mip level's GIF upload header (GIFtag A+D x4: BITBLTBUF, TRXPOS, TRXREG, TRXDIR;
    then the IMAGE GIFtag). Returns (data start, transfer psm, rrw, rrh) or None if absent."""
    # Cold Winter's rasters (stream version 2) carry 3 A+D registers: TRXPOS, TRXREG, TRXDIR
    # (no BITBLTBUF), so the transfer format is told by TRXREG's size against the raster's.
    if at + 0x50 > len(buf):
        return None
    tag = struct.unpack_from("<Q", buf, at)[0]
    nloop = tag & 0x7FFF
    if nloop not in (3, 4) or (tag >> 60) & 0xF != 1:
        return None
    regs = {}
    for i in range(nloop):
        val, reg = struct.unpack_from("<QQ", buf, at + 16 + 16 * i)
        regs[reg & 0xFF] = val
    if 0x52 not in regs:
        return None
    dpsm = (regs[0x50] >> 56) & 0x3F if 0x50 in regs else None
    rrw, rrh = regs[0x52] & 0xFFF, (regs[0x52] >> 32) & 0xFFF
    return at + 16 + 16 * nloop + 16, dpsm, rrw, rrh


class Texture:
    def __init__(self, name, w, h, depth, fmt):
        self.name, self.w, self.h, self.depth, self.format = name, w, h, depth, fmt
        self.rgba = None  # bytes, w*h*4, level 0
        self.note = ""


def _decode_texture(t, pixels, palette):
    w, h, depth = t.w, t.h, t.depth
    hdr = _gif_image(pixels, 0)
    start, dpsm, rrw, rrh = hdr if hdr else (0, None, w, h)
    if depth in (4, 8):
        n = w * h
        raw = pixels[start:start + (n if depth == 8 else n // 2)]
        idx = list(raw) if depth == 8 else [v for b in raw for v in (b & 0xF, b >> 4)]
        # Swizzled: uploaded as PSMCT32 (8-bit) or PSMCT16 (4-bit) at half the width and height.
        if hdr is not None and dpsm in (None, 0x00, 0x02) and (rrw, rrh) != (w, h):
            logw = max(1, (w - 1).bit_length())
            mask = (1 << (logw + 2)) - 1
            src = idx
            idx = [0] * n
            for y in range(0, h, 4):
                base = y << logw
                for i in range(4):
                    if y + i >= h:
                        break
                    for x in range(w):
                        s = _swizzle(x, y + i, logw) & mask
                        if base + s < len(src):
                            idx[(y + i) * w + x] = src[base + s]
            t.note = "swizzled"
        ph = _gif_image(palette, 0)
        pstart = ph[0] if ph else 0
        count = 256 if depth == 8 else 16
        pal = []
        for i in range(count):
            j = i
            if depth == 8:  # CSM1: entries 8-15 and 16-23 of every 32 are swapped
                j = (i & ~0x18) | ((i & 0x08) << 1) | ((i & 0x10) >> 1)
            off = pstart + 4 * j
            r, g, b, a = struct.unpack_from("<4B", palette, off) if off + 4 <= len(palette) else (255, 0, 255, 128)
            pal.append(bytes((r, g, b, min(255, a * 2))))
        t.rgba = b"".join(pal[v] if v < len(pal) else b"\0\0\0\0" for v in idx[:n])
    elif depth == 32:
        raw = pixels[start:start + w * h * 4]
        out = bytearray(raw)
        for i in range(3, len(out), 4):
            out[i] = min(255, out[i] * 2)
        t.rgba = bytes(out)
    elif depth == 16:
        raw = pixels[start:start + w * h * 2]
        out = bytearray()
        for (v,) in struct.iter_unpack("<H", raw):
            out += bytes(((v & 31) << 3, ((v >> 5) & 31) << 3, ((v >> 10) & 31) << 3, 255 if v & 0x8000 else 0))
        t.rgba = bytes(out)


def read_txd(data, start, end):
    """Textures of a texture dictionary stream (librw ps2raster.cpp readNativeTexture)."""
    td = child(data, start, end, TEXDICTIONARY)
    out = []
    if not td:
        return out
    for cid, b, e, _ in chunks(data, td[1], td[2]):
        if cid != RASTER:
            continue
        parts = list(chunks(data, b, e))
        if len(parts) < 4 or data[parts[0][1]:parts[0][1] + 4] != b"PS2\0":
            continue
        name = data[parts[1][1]:parts[1][2]].split(b"\0")[0].decode("latin-1")
        inner = list(chunks(data, parts[3][1], parts[3][2]))
        if len(inner) < 2:
            continue
        w, h, depth, fmt = struct.unpack_from("<iiiH", data, inner[0][1])
        pixel_size, palette_size = struct.unpack_from("<II", data, inner[0][1] + 0x30)
        body = data[inner[1][1]:inner[1][2]]
        t = Texture(name, w, h, depth, fmt)
        try:
            _decode_texture(t, body[:pixel_size], body[pixel_size:pixel_size + palette_size])
        except (struct.error, IndexError) as err:
            t.note = f"failed: {err}"
        out.append(t)
    return out


# ---------------------------------------------------------------- DMA and VIF

def unpack_bytes(cmd, num):
    vn, vl = (cmd >> 2) & 3, cmd & 3
    bits = (32 >> vl) * (vn + 1) * num
    return ((bits + 31) // 32) * 4


FORMATS = {(0, 0): "S-32", (0, 1): "S-16", (0, 2): "S-8", (1, 0): "V2-32", (1, 1): "V2-16", (1, 2): "V2-8",
           (2, 0): "V3-32", (2, 1): "V3-16", (2, 2): "V3-8", (3, 0): "V4-32", (3, 1): "V4-16", (3, 2): "V4-8",
           (3, 3): "V4-5"}


class Unpack:
    def __init__(self, cmd, code, raw):
        self.fmt = FORMATS[((cmd >> 2) & 3, cmd & 3)]
        self.num = (code >> 16) & 0xFF or 256
        self.addr = code & 0x3FF
        self.unsigned = bool(code & 0x4000)
        self.raw = raw


def vif_words(stream):
    """Split one VIF stream (bytes) into batches of unpacks, cut at MSCAL/MSCALF/MSCNT."""
    batches, cur = [], []
    at = 0
    n = len(stream)
    while at + 4 <= n:
        code = struct.unpack_from("<I", stream, at)[0]
        cmd = (code >> 24) & 0x7F
        at += 4
        if cmd & 0x60 == 0x60:
            num = (code >> 16) & 0xFF or 256
            size = unpack_bytes(cmd, num)
            cur.append(Unpack(cmd, code, stream[at:at + size]))
            at += size
        elif cmd in (0x14, 0x15, 0x17):
            batches.append(cur)
            cur = []
        elif cmd == 0x20:
            at += 4
        elif cmd in (0x30, 0x31):
            at += 16
        elif cmd in (0x50, 0x51):
            imm = code & 0xFFFF or 0x10000
            at = ((at + 15) // 16) * 16 + imm * 16  # DIRECT data is qword aligned
        elif cmd == 0x4A:  # MPG: num instructions of 8 bytes
            num = (code >> 16) & 0xFF or 256
            at += num * 8
    if cur:
        batches.append(cur)
    return batches


def dma_stream(packet):
    """Follow the DMA tags of one native mesh packet; return the VIF bytes in order.
    Offsets in REF tags are relative to the packet start (the stream form)."""
    out = bytearray()
    at = 0
    seen = 0
    while at + 16 <= len(packet) and seen < 100000:
        seen += 1
        tag = struct.unpack_from("<Q", packet, at)[0]
        qwc, tid, addr = tag & 0xFFFF, (tag >> 28) & 7, (tag >> 32) & 0x7FFFFFFF
        vif = packet[at + 8:at + 16]
        if tid == 1:      # CNT: data follows the tag
            out += vif + packet[at + 16:at + 16 + qwc * 16]
            at += 16 + qwc * 16
        elif tid == 3:    # REF: data at addr, next tag follows this one
            out += vif + packet[addr:addr + qwc * 16]
            at += 16
        elif tid == 6:    # RET: data follows, then the end of this chain
            out += vif + packet[at + 16:at + 16 + qwc * 16]
            break
        else:             # END, REFE, NEXT, CALL: not expected in a mesh packet
            out += vif + packet[at + 16:at + 16 + qwc * 16]
            break
    return bytes(out)


def mesh_batches(mesh):
    return vif_words(dma_stream(mesh.native)) if mesh.native else []


# ---------------------------------------------------------------- vertices

def decode_attr(u):
    """Unpack data as a list of tuples (floats for -32, ints otherwise)."""
    comp = {"S": 1, "V2": 2, "V3": 3, "V4": 4}[u.fmt.split("-")[0]]
    bits = int(u.fmt.split("-")[1])
    if bits == 32:
        vals = struct.unpack_from(f"<{u.num * comp}f", u.raw)
    elif bits == 16:
        vals = struct.unpack_from(f"<{u.num * comp}{'H' if u.unsigned else 'h'}", u.raw)
    elif bits == 8:
        vals = struct.unpack_from(f"<{u.num * comp}{'B' if u.unsigned else 'b'}", u.raw)
    else:
        return []
    return [tuple(vals[i * comp:(i + 1) * comp]) for i in range(u.num)]


def mesh_vertices(mesh):
    """Per batch: positions (xyz, plus the ADC/w lane if any), uvs, colours, normals.
    Attributes are told apart by format, in the order G3 pipelines unpack them:
    the first V3-32/V4-32 is the position, V2-32/V2-16 is the UV, V4-8 unsigned the colour,
    V3-8/V4-8 signed the normal."""
    out = []
    for batch in mesh_batches(mesh):
        pos = uv = col = nrm = None
        for u in batch:
            if u.fmt in ("V3-32", "V4-32") and pos is None:
                pos = decode_attr(u)
            elif u.fmt in ("V2-32", "V2-16") and uv is None:
                uv = decode_attr(u)
            elif u.fmt == "V4-8" and u.unsigned and col is None:
                col = decode_attr(u)
            elif u.fmt in ("V3-8", "V4-8") and not u.unsigned and nrm is None:
                nrm = decode_attr(u)
        if pos:
            out.append((pos, uv, col, nrm))
    return out


def strip_triangles(n, adc=None):
    tris = []
    for i in range(2, n):
        if adc and adc[i]:
            continue
        a, b, c = (i - 2, i - 1, i) if i % 2 == 0 else (i - 1, i - 2, i)
        tris.append((a, b, c))
    return tris


# ---------------------------------------------------------------- commands

def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    data = open(sys.argv[1], "rb").read()
    what = sys.argv[2]
    found = assets(data)
    if what == "assets":
        for name, kind, s, e in found:
            print(f"{kind:24} {e - s:9}  {name}")
        return 0
    if what == "formats":
        total = Counter()
        for name, kind, s, e in found:
            if kind != "rwID_CLUMP":
                continue
            for gi, g in enumerate(clump_geometries(data, s, e)):
                per = Counter()
                nb = 0
                for m in g.meshes:
                    for batch in mesh_batches(m):
                        nb += 1
                        per[" ".join(f"{u.addr:03x}:{u.fmt}{'u' if u.unsigned else ''}" for u in batch)] += 1
                total.update(per)
                if gi == 0 or len(sys.argv) > 3:
                    print(f"{name[:40]:40} geo {gi} flags {g.flags:08x} tris {g.num_tris} verts {g.num_verts} "
                          f"meshes {len(g.meshes)} batches {nb} strip {g.strip} tex {g.materials[:3]}")
        print("\nbatch layouts (unpack VU address:format), most common:")
        for k, v in total.most_common(15):
            print(f"{v:6}  {k}")
        return 0
    if what == "textures":
        # textures OUT_DIR [NAME...]: decode every texture dictionary, write PNGs (all, or the named).
        from PIL import Image
        import os
        out_dir = sys.argv[3]
        names = set(sys.argv[4:])
        os.makedirs(out_dir, exist_ok=True)
        stats = Counter()
        for name, kind, s, e in found:
            if kind != "rwID_TEXDICTIONARY":
                continue
            for t in read_txd(data, s, e):
                stats[(t.depth, t.note or "linear", "ok" if t.rgba else "none")] += 1
                if t.rgba and (not names or t.name in names):
                    safe = "".join(c if c.isalnum() or c in "-_" else "_" for c in t.name)
                    Image.frombytes("RGBA", (t.w, t.h), t.rgba[:t.w * t.h * 4]).save(f"{out_dir}/{safe}.png")
        for k, v in sorted(stats.items()):
            print(v, k)
        return 0
    if what == "find":
        # Clumps whose geometry uses a texture name containing the argument.
        needle = sys.argv[3].lower()
        for name, kind, s, e in found:
            if kind not in ("rwID_CLUMP", "SimpleHead", "DestroyedClump", "TalkingHead", "ChumSet"):
                continue
            for gi, g in enumerate(clump_geometries(data, s, e)):
                if any(needle in t.lower() for t in g.materials):
                    print(f"{kind:14} {name[:44]:44} geo {gi} tris {g.num_tris} verts {g.num_verts} "
                          f"flags {g.flags:08x} tex {len(g.materials)}")
        return 0
    if what == "obj":
        want, out_path = sys.argv[3], sys.argv[4]
        hit = [a for a in found if a[0] == want]
        if not hit:
            print(f"no clump named {want!r}")
            return 1
        _, _, s, e = hit[0]
        lines, base, ntri = [], 1, 0
        frames = clump_frames(data, s, e)
        geo_frame = {gi: fi for fi, gi in clump_atomics(data, s, e)}
        for gi, g in enumerate(clump_geometries(data, s, e)):
            if not g.flags & NATIVE and g.positions:
                lines.append(f"g geo{gi}")
                m = frames[geo_frame[gi]] if gi in geo_frame and geo_frame[gi] < len(frames) else None
                for p in g.positions:
                    if m:
                        p = transform(p, m)
                    lines.append(f"v {p[0]:.4f} {p[1]:.4f} {p[2]:.4f}")
                for t in g.uvs or []:
                    lines.append(f"vt {t[0]:.5f} {1 - t[1]:.5f}")
                last = None
                for a, b, c, m in g.triangles:
                    if m != last:
                        lines.append(f"usemtl {g.materials[m] if m < len(g.materials) else m}")
                        last = m
                    if g.uvs:
                        lines.append(f"f {base+a}/{base+a} {base+b}/{base+b} {base+c}/{base+c}")
                    else:
                        lines.append(f"f {base+a} {base+b} {base+c}")
                    ntri += 1
                base += len(g.positions)
                continue
            for mi, m in enumerate(g.meshes):
                lines.append(f"g geo{gi}_mesh{mi}_{g.materials[m.material] if m.material < len(g.materials) else ''}")
                for pos, uv, col, nrm in mesh_vertices(m):
                    adc = [len(p) == 4 and (struct.unpack('<I', struct.pack('<f', p[3]))[0] & 0x8000) != 0
                           for p in pos]
                    for p in pos:
                        lines.append(f"v {p[0]:.4f} {p[1]:.4f} {p[2]:.4f}")
                    if uv:
                        for t in uv:
                            lines.append(f"vt {t[0]:.5f} {1 - t[1]:.5f}")
                    tris = strip_triangles(len(pos), adc) if g.strip else \
                        [(i, i + 1, i + 2) for i in range(0, len(pos) - 2, 3)]
                    for a, b, c in tris:
                        pa, pb, pc = pos[a][:3], pos[b][:3], pos[c][:3]
                        if pa == pb or pb == pc or pa == pc:
                            continue
                        if uv:
                            lines.append(f"f {base+a}/{base+a} {base+b}/{base+b} {base+c}/{base+c}")
                        else:
                            lines.append(f"f {base+a} {base+b} {base+c}")
                        ntri += 1
                    base += len(pos)
        with open(out_path, "w") as f:
            f.write("\n".join(lines) + "\n")
        print(f"wrote {out_path}: {base - 1} vertices, {ntri} triangles")
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
