#!/usr/bin/env python3
"""Read an R0 scene capture (coldwinter --capture-scene, src/host/scene_capture.cpp).

    python -I tools/render/scene_dump.py CAPTURE [--frame N] [--geometries]

Without options: a summary (records, camera updates, atomics and sectors per frame, distinct
geometries, texture names, sanity checks). --frame N lists that game frame's cameras, atomics
and sectors. --geometries lists every geometry record.
"""
import struct
import sys
from collections import Counter, defaultdict


def records(path):
    with open(path, "rb") as f:
        data = f.read()
    magic, version = struct.unpack_from("<II", data, 0)
    if magic != 0x43535743:
        raise SystemExit("not a CWSC capture")
    if version not in (1, 2, 3, 4):
        raise SystemExit(f"capture version {version}, this tool reads 1 to 4")
    at = 8
    while at + 8 <= len(data):
        kind, size = struct.unpack_from("<II", data, at)
        at += 8
        if at + size > len(data):
            break  # cut short (the run was stopped while writing)
        yield kind, data[at:at + size]
        at += size


def parse(kind, p):
    if kind == 1:
        frame, camera, raster, w, h = struct.unpack_from("<QIIii", p, 0)
        view = struct.unpack_from("<16f", p, 24)
        ltm = struct.unpack_from("<16f", p, 88)
        window = struct.unpack_from("<2f", p, 152)
        offset = struct.unpack_from("<2f", p, 160)
        near, far, fog = struct.unpack_from("<3f", p, 168)
        return dict(frame=frame, camera=camera, raster=raster, size=(w, h), view=view, ltm=ltm,
                    window=window, offset=offset, near=near, far=far, fog=fog)
    if kind == 2:
        frame, camera = struct.unpack_from("<QI", p, 0)
        return dict(frame=frame, camera=camera)
    if kind == 3:
        atomic, geometry, frame, clump, pipeline, callback = struct.unpack_from("<6I", p, 0)
        ltm = struct.unpack_from("<16f", p, 24)
        sphere = struct.unpack_from("<4f", p, 88)
        r = dict(atomic=atomic, geometry=geometry, frame=frame, clump=clump, pipeline=pipeline,
                 callback=callback, ltm=ltm, sphere=sphere)
        if len(p) >= 104 + 32 + 64:  # version 2
            st = struct.unpack_from("<8I", p, 104)
            r["states"] = dict(zip(("ztest", "zwrite", "src", "dst", "valpha", "fog", "fogcol", "cull"), st))
            r["plugin"] = struct.unpack_from("<16I", p, 136)
        return r
    if kind == 4:
        sector, mesh, pipeline, verts, polys = struct.unpack_from("<5I", p, 0)
        bbox = struct.unpack_from("<6f", p, 20)
        return dict(sector=sector, mesh=mesh, pipeline=pipeline, vertices=verts, polygons=polys, bbox=bbox)
    if kind == 5:
        geometry, flags, tris, verts, morphs, sets, mesh, n = struct.unpack_from("<8I", p, 0)
        mats = []
        at = 32
        for _ in range(n):
            material, texture, colour, raster, w, h, depth = struct.unpack_from("<4I3i", p, at)
            rtype, rformat = p[at + 28], p[at + 29]
            name = p[at + 32:at + 64].split(b"\0", 1)[0].decode("latin-1")
            mats.append(dict(material=material, texture=texture, colour=colour, raster=raster,
                             size=(w, h), depth=depth, type=rtype, format=rformat, name=name))
            at += 64
        return dict(geometry=geometry, flags=flags, triangles=tris, vertices=verts, morphs=morphs,
                    texsets=sets, mesh=mesh, materials=mats)
    if kind == 6:
        atomic, ra = struct.unpack_from("<II", p, 0)
        return dict(atomic=atomic, ra=ra)
    if kind == 8:
        frame, cam, prim, count, nidx, raster = struct.unpack_from("<QIIIII", p, 0)
        st = struct.unpack_from("<8I", p, 28)
        verts = [struct.unpack_from("<16f", p, 60 + 64 * i) for i in range(count)]
        idx = list(struct.unpack_from(f"<{nidx}H", p, 60 + 64 * count)) if nidx else []
        return dict(frame=frame, camera=cam, prim=prim, count=count, raster=raster,
                    states=dict(zip(("ztest", "zwrite", "src", "dst", "valpha", "fog", "fogcol", "cull"), st)),
                    vertices=verts, indices=idx)
    if kind == 9:
        raster = struct.unpack_from("<I", p, 0)[0]
        return dict(raster=raster, raw=p[4:])
    if kind == 7:
        frame, hier, flags, nodes, parent = struct.unpack_from("<QIIII", p, 0)
        parent_ltm = struct.unpack_from("<16f", p, 24)
        mats = [struct.unpack_from("<16f", p, 88 + 64 * i) for i in range(nodes)]
        return dict(frame=frame, hierarchy=hier, flags=flags, nodes=nodes, parent=parent,
                    parent_ltm=parent_ltm, matrices=mats)
    if kind == 13:
        return dict(path=p[4:].split(bytes(1), 1)[0].decode("latin-1"))
    if kind == 11:
        frame, world, count = struct.unpack_from("<QII", p, 0)
        lights = []
        for i in range(count):
            e = 16 + 96 * i
            light, = struct.unpack_from("<I", p, e)
            ltype, flags = p[e + 4], p[e + 5]
            radius, r, g, b, a, mcos = struct.unpack_from("<6f", p, e + 8)
            ltm = struct.unpack_from("<16f", p, e + 32)
            lights.append(dict(light=light, type=ltype, flags=flags, radius=radius, colour=(r, g, b, a),
                               minus_cos=mcos, at=ltm[8:11], pos=ltm[12:15]))
        return dict(frame=frame, world=world, lights=lights)
    if kind == 12:
        frame, atomic, maxp, active, structure = struct.unpack_from("<QIIII", p, 0)
        d = 24
        flags, src, dst, valpha = struct.unpack_from("<4I", p, d + 0x58)
        centre = struct.unpack_from("<2f", p, d + 0x68)
        size = struct.unpack_from("<2f", p, d + 0x70)
        rotate, = struct.unpack_from("<f", p, d + 0x78)
        colour = tuple(p[d + 0x7C:d + 0x80])
        uv = struct.unpack_from("<8f", p, d + 0x90)
        clusters = {}
        c = d + 0xF0
        while c + 8 <= len(p):
            index, nbytes = struct.unpack_from("<II", p, c)
            c += 8
            clusters[index] = p[c:c + nbytes * active]
            c += nbytes * active
        return dict(frame=frame, atomic=atomic, max=maxp, active=active, structure=structure, flags=flags,
                    src=src, dst=dst, valpha=valpha, centre=centre, size=size, rotate=rotate, colour=colour,
                    uv=uv, clusters=clusters)
    return dict(raw=p)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    path = sys.argv[1]
    want_frame = None
    if "--frame" in sys.argv:
        want_frame = int(sys.argv[sys.argv.index("--frame") + 1])
    list_geoms = "--geometries" in sys.argv

    kinds = Counter()
    per_frame = defaultdict(lambda: Counter())
    frame = None
    geoms, callers, textures = {}, [], Counter()
    bad_ltm = 0
    for kind, p in records(path):
        kinds[kind] += 1
        r = parse(kind, p)
        if kind == 1:
            frame = r["frame"]
            per_frame[frame]["cameras"] += 1
        elif kind == 3:
            per_frame[frame]["atomics"] += 1
            ltm = r["ltm"]
            # RwMatrix: right, up, at as rows 0..2 (w lanes are flags/pad), pos in row 3.
            if any(abs(v) > 1e7 for v in (ltm[12], ltm[13], ltm[14])):
                bad_ltm += 1
        elif kind == 4:
            per_frame[frame]["sectors"] += 1
        elif kind == 5:
            geoms[r["geometry"]] = r
            for m in r["materials"]:
                if m["name"]:
                    textures[m["name"]] += 1
        elif kind == 6:
            callers.append(r)
        if want_frame is not None and frame == want_frame and kind in (1, 2, 3, 4):
            short = {k: (round(v, 3) if isinstance(v, float) else v) for k, v in r.items()
                     if k not in ("view", "ltm")}
            if "ltm" in r:
                short["pos"] = tuple(round(v, 2) for v in r["ltm"][12:15])
            print(kind, short)

    frames = sorted(per_frame)
    print(f"records: {dict(kinds)}")
    print(f"frames: {len(frames)} ({frames[0] if frames else '-'} .. {frames[-1] if frames else '-'})")
    if frames:
        a = [per_frame[f]["atomics"] for f in frames]
        s = [per_frame[f]["sectors"] for f in frames]
        c = [per_frame[f]["cameras"] for f in frames]
        print(f"per frame: cameras {min(c)}-{max(c)}, atomics {min(a)}-{max(a)} (mean {sum(a)/len(a):.1f}), "
              f"sectors {min(s)}-{max(s)} (mean {sum(s)/len(s):.1f})")
    print(f"distinct geometries: {len(geoms)}, triangles in them: {sum(g['triangles'] for g in geoms.values())}")
    print(f"texture names: {len(textures)}; most used: {textures.most_common(8)}")
    print(f"atomic positions out of range: {bad_ltm}")
    print(f"atomic render callers: {[hex(c['ra']) for c in callers]}")
    if list_geoms:
        for g in geoms.values():
            print(hex(g["geometry"]), g["triangles"], g["vertices"], g["morphs"], hex(g["flags"]),
                  [m["name"] for m in g["materials"]])
    return 0


if __name__ == "__main__":
    sys.exit(main())
