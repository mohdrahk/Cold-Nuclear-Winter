#!/usr/bin/env python3
"""R1 check (docs/NATIVE_PORT.md): draw one captured frame from disc geometry.

    python -I tools/render/r1_check.py LEVEL.DFF CAPTURE.cwsc FRAME OUT.png [--tex TXD_DIR]

For each atomic in the capture's frame, finds the disc geometry with the same triangle and
vertex counts and material names, places it with the captured LTM, projects it with the
captured camera (RenderWare's view window, 640x448), and fills triangles back to front with
flat lighting. A software picture to compare with the GS frame; the real renderer is R2.
"""
import math
import struct
import sys
from collections import defaultdict

sys.path.insert(0, __file__.rsplit("\\", 1)[0] if "\\" in __file__ else __file__.rsplit("/", 1)[0])
import rwps2  # noqa: E402
import scene_dump  # noqa: E402

from PIL import Image, ImageDraw  # noqa: E402

KINDS = ("rwID_CLUMP", "SimpleHead", "DestroyedClump", "TalkingHead", "ChumSet")


def disc_index(data):
    """(triangles, vertices, materials) -> plain geometry, over every clump-like asset."""
    index = {}
    for name, kind, s, e in rwps2.assets(data):
        if kind not in KINDS:
            continue
        try:
            geoms = rwps2.clump_geometries(data, s, e)
        except struct.error:
            continue
        for g in geoms:
            if g.flags & rwps2.NATIVE or not getattr(g, "positions", None):
                continue
            index.setdefault((g.num_tris, g.num_verts, tuple(g.materials)), (name, g))
    return index


def ltm_apply(m, p):
    # RwMatrix as 16 floats: right (0..2), up (4..6), at (8..10), pos (12..14); row vectors.
    x, y, z = p
    return (x * m[0] + y * m[4] + z * m[8] + m[12],
            x * m[1] + y * m[5] + z * m[9] + m[13],
            x * m[2] + y * m[6] + z * m[10] + m[14])


def main():
    if len(sys.argv) < 5:
        print(__doc__)
        return 2
    level, capture, want, out = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
    data = open(level, "rb").read()
    index = disc_index(data)

    camera, atomics, geoms = None, [], {}
    frame = None
    for kind, p in scene_dump.records(capture):
        r = scene_dump.parse(kind, p)
        if kind == 1:
            frame = r["frame"]
            # The main camera: the 640x448 one with near 10 (the world pass) seen first.
            if frame == want and camera is None and r["size"] == (640, 448):
                camera = r
        elif kind == 5:
            geoms[r["geometry"]] = r
        elif kind == 3 and frame == want:
            atomics.append(r)
    if camera is None:
        print(f"no camera in frame {want}")
        return 1

    cam = camera["ltm"]
    right, up, at, pos = cam[0:3], cam[4:7], cam[8:11], cam[12:15]
    vw = camera["window"]
    W, H = camera["size"]

    def project(p):
        d = (p[0] - pos[0], p[1] - pos[1], p[2] - pos[2])
        x = sum(d[i] * right[i] for i in range(3))
        y = sum(d[i] * up[i] for i in range(3))
        z = sum(d[i] * at[i] for i in range(3))
        if z < 1.0:
            return None
        # RenderWare: the camera's right vector points to screen left.
        sx = (0.5 - 0.5 * x / (z * vw[0])) * W
        sy = (0.5 - 0.5 * y / (z * vw[1])) * H
        return sx, sy, z

    import numpy as np
    textures = {}
    for name, kind, s, e in rwps2.assets(data):
        if kind == "rwID_TEXDICTIONARY":
            for t in rwps2.read_txd(data, s, e):
                if t.rgba:
                    textures.setdefault(t.name.lower(), np.frombuffer(t.rgba, np.uint8).reshape(t.h, t.w, 4))
    colour = np.zeros((H, W, 3), np.float32)
    colour[:] = (20, 20, 30)
    zbuf = np.full((H, W), np.inf, np.float32)

    def raster(s, uv, tex, light):
        """Fill one triangle: z-buffer on view depth, perspective-correct UVs, nearest texel."""
        xs = [p[0] for p in s]
        ys = [p[1] for p in s]
        x0, x1 = max(int(min(xs)), 0), min(int(max(xs)) + 1, W)
        y0, y1 = max(int(min(ys)), 0), min(int(max(ys)) + 1, H)
        if x0 >= x1 or y0 >= y1:
            return
        gx, gy = np.meshgrid(np.arange(x0, x1) + 0.5, np.arange(y0, y1) + 0.5)
        (ax, ay, az), (bx, by, bz), (cx, cy, cz) = s
        den = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
        if abs(den) < 1e-9:
            return
        w0 = ((by - cy) * (gx - cx) + (cx - bx) * (gy - cy)) / den
        w1 = ((cy - ay) * (gx - cx) + (ax - cx) * (gy - cy)) / den
        w2 = 1 - w0 - w1
        inside = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
        if not inside.any():
            return
        iz = w0 / az + w1 / bz + w2 / cz
        z = 1 / np.where(iz > 0, iz, 1e-9)
        sub = zbuf[y0:y1, x0:x1]
        hit = inside & (z < sub)
        if not hit.any():
            return
        sub[hit] = z[hit]
        if tex is not None and uv:
            u = (w0 * uv[0][0] / az + w1 * uv[1][0] / bz + w2 * uv[2][0] / cz) * z
            v = (w0 * uv[0][1] / az + w1 * uv[1][1] / bz + w2 * uv[2][1] / cz) * z
            th, tw = tex.shape[:2]
            tx = (np.floor(u * tw).astype(np.int64)) % tw
            ty = (np.floor(v * th).astype(np.int64)) % th
            rgb = tex[ty, tx, :3].astype(np.float32) * (0.35 + 0.65 * light)
        else:
            rgb = np.full(gx.shape + (3,), 60 + 160 * light, np.float32)
        colour[y0:y1, x0:x1][hit] = rgb[hit]

    tris = []
    found = missing = 0
    seen = set()
    for a in atomics:
        if a["atomic"] in seen:
            continue
        seen.add(a["atomic"])
        cg = geoms.get(a["geometry"])
        if not cg:
            missing += 1
            continue
        key = (cg["triangles"], cg["vertices"], tuple(m["name"] for m in cg["materials"]))
        hit = index.get(key)
        if not hit:
            missing += 1
            continue
        found += 1
        _, g = hit
        world = [ltm_apply(a["ltm"], p) for p in g.positions]
        scr = [project(p) for p in world]
        for v0, v1, v2, m in g.triangles:
            s0, s1, s2 = scr[v0], scr[v1], scr[v2]
            if not (s0 and s1 and s2):
                continue
            p0, p1, p2 = world[v0], world[v1], world[v2]
            u = [p1[i] - p0[i] for i in range(3)]
            v = [p2[i] - p0[i] for i in range(3)]
            n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
            ln = math.sqrt(sum(c * c for c in n)) or 1.0
            light = abs(n[0] * 0.3 + n[1] * 0.8 + n[2] * 0.5) / ln
            name = g.materials[m].lower() if m < len(g.materials) else ""
            uv = [g.uvs[v0], g.uvs[v1], g.uvs[v2]] if g.uvs else None
            raster((s0, s1, s2), uv, textures.get(name), light)
            tris.append(1)

    img = Image.fromarray(np.clip(colour, 0, 255).astype(np.uint8), "RGB")
    img.save(out)
    print(f"frame {want}: {len(seen)} atomics, {found} matched on the disc, {missing} not, "
          f"{len(tris)} triangles drawn -> {out}")
    print(f"camera pos {tuple(round(v, 1) for v in pos)} window {vw}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
