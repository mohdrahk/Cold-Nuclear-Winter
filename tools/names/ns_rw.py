"""RenderWare Graphics 3.6 namer.

The RenderWare code in Cold Winter is a release build: almost no error or
debug strings, no symbols beyond the 16 SNR2 exports. What it does keep are
constants, and RenderWare passes a lot of them:

  - plugin IDs (rwID_SKINPLUGIN 0x116, rwID_FRAMEMODULE 0x403, ...) to the
    plugin registry: RwEngineRegisterPlugin(size, id, open, close),
    Rp<Object>RegisterPlugin(size, id, ctor, dtor, copy),
    Rp<Object>RegisterPluginStream(id, read, write, getSize),
    Rp<Object>SetStream{Always,Rights}CallBack(id, cb) and
    Rp<Object>GetPluginOffset(id);
  - chunk IDs to RwStreamFindChunk(stream, type, &len, &ver) and to
    _rwStreamWriteVersionedChunkHeader(stream, type, size, 0x36003, build),
    whose fourth argument is the library version 0x36003.

The rules below use those constants, the call shapes (how many arguments
are code pointers) and link order (RenderWare objects are linked in the
order of their $Id strings in .rodata, so functions of one source file are
contiguous and in source order). IDs come from librw (src/rwbase.h) and the
RenderWare 3.x headers; module IDs 0x401.. and 0x501.. are
MAKECHUNKID(rwVENDORID_CRITERIONINT / _CRITERIONWORLD, n).

Descriptive names (callbacks whose real static names are unknown) are given
confidence "low" and say so in the evidence column.
"""

import re
from collections import Counter, defaultdict

# Engine plugins registered by RwEngineInit (core) and RpWorldPluginAttach
CORE_MODULES = {
    0x401: "Vector", 0x402: "Matrix", 0x403: "Frame", 0x404: "Stream", 0x405: "Camera",
    0x406: "Image", 0x407: "Raster", 0x408: "Texture", 0x409: "Pipe", 0x40a: "Immediate",
    0x40b: "Resources", 0x40c: "Device", 0x40d: "Color", 0x40f: "Error", 0x412: "ChunkGroup",
}
# Open/close names that RenderWare 3.x is known to use for these modules
KNOWN_MODULE_CB = {
    "Vector": ("_rwVectorOpen", "_rwVectorClose"),
    "Matrix": ("_rwMatrixOpen", "_rwMatrixClose"),
    "Frame": ("_rwFrameOpen", "_rwFrameClose"),
    "Stream": ("_rwStreamModuleOpen", "_rwStreamModuleClose"),
    "Camera": ("_rwCameraOpen", "_rwCameraClose"),
    "Image": ("_rwImageOpen", "_rwImageClose"),
    "Raster": ("_rwRasterOpen", "_rwRasterClose"),
    "Texture": ("_rwTextureOpen", "_rwTextureClose"),
}
WORLD_MODULES = {
    0x501: "Material", 0x502: "Mesh", 0x503: "Geometry", 0x504: "Clump", 0x505: "Light",
    0x506: "Collision", 0x507: "World", 0x508: "Random", 0x509: "WorldObj", 0x50a: "Sector",
    0x50b: "BinWorld", 0x50d: "WorldPipe", 0x50e: "BinMesh", 0x50f: "RxWorldDevice",
    0x510: "NativeData", 0x511: "VertexFmt",
}
PLUGINS = {
    0x105: "RpMorph", 0x10c: "RpRandom", 0x114: "RpLtMap", 0x116: "RpSkin",
    0x11d: "RpCollision", 0x11e: "RpHAnim", 0x11f: "RpUserData", 0x120: "RpMatFX",
    0x122: "RpDMorph", 0x12f: "RpPTank", 0x131: "RpPDS", 0x134: "RpADC",
}
TOOLKIT_INIT = {0x1b7: "RtAnimInitialize"}

# Chunk ID -> stream writer of that object
WRITERS = {
    0x05: "RwCameraStreamWrite", 0x06: "RwTextureStreamWrite", 0x07: "RpMaterialStreamWrite",
    0x08: "_rpMaterialListStreamWrite", 0x0b: "RpWorldStreamWrite", 0x0e: "_rwFrameListStreamWrite",
    0x0f: "RpGeometryStreamWrite", 0x10: "RpClumpStreamWrite", 0x12: "RpLightStreamWrite",
    0x16: "RwTexDictionaryStreamWrite", 0x18: "RwImageStreamWrite",
    0x1b: "RtAnimAnimationStreamWrite",
}
CORE_CHUNKS = set(range(0x01, 0x2e))
# (reader, child chunk types it must look for, other child types it may look for)
CONTAINER_READERS = [
    ("RpClumpStreamRead", {0x0e, 0x1a, 0x14}, {0x12, 0x05}),
    ("RpWorldStreamRead", {0x08, 0x09, 0x0a}, set()),
    ("RpGeometryStreamRead", {0x08}, set()),
    ("_rpMaterialListStreamRead", {0x07}, set()),
    ("RpMaterialStreamRead", {0x06}, set()),
    ("RwTexDictionaryStreamRead", {0x15}, set()),
]
RW_VERSION = 0x36003

RW_LO, RW_HI = 0x003d4548, 0x0047c000


class Context:
    def __init__(self, elf, funcs, addr_idx, strings, reg, layout):
        self.elf, self.funcs, self.addr_idx = elf, funcs, addr_idx
        self.strings, self.reg, self.layout = strings, reg, layout


def is_code(a):
    return a is not None and 0x00100000 <= a < 0x005820d0 and a % 4 == 0


def call_sites(funcs, target):
    for f in funcs.values():
        for site, t, args in f.calls:
            if t == target:
                yield f, site, args


def shape(args):
    return tuple("C" if is_code(args.get(r)) else ("k" if r in args else "?") for r in (4, 5, 6, 7))


def run(ctx):
    funcs, reg = ctx.funcs, ctx.reg
    counts = Counter()

    def add(a, name, src, conf, ev, kind="function"):
        if reg.add(a, name, kind, src, conf, component="renderware", evidence=ev):
            counts[src] += 1
            return True
        return False

    # --- plugin registry -------------------------------------------------
    # Which functions receive plugin IDs, with which call shape
    fam = defaultdict(lambda: {"ids": Counter(), "shapes": Counter(), "argpos": Counter(),
                               "callers": set()})
    for f in funcs.values():
        for site, t, args in f.calls:
            if t is None or not (RW_LO <= t < RW_HI):
                continue
            for r in (4, 5):
                v = args.get(r)
                if v is not None and (0x100 <= v < 0x200 or 0x400 <= v < 0x440 or 0x500 <= v < 0x520):
                    fam[t]["ids"][v] += 1
                    fam[t]["argpos"][r] += 1
                    fam[t]["shapes"][shape(args)] += 1
                    fam[t]["callers"].add(f.entry)

    # RwEngineRegisterPlugin: (size, id, open, close), registers core module IDs
    eng_reg = None
    best = 0
    for t, d in fam.items():
        core = sum(1 for i in d["ids"] if 0x400 <= i < 0x440)
        plug = sum(1 for i in d["ids"] if 0x100 <= i < 0x200)
        if d["argpos"][5] and core >= 5 and plug >= 5 and core + plug > best:
            eng_reg, best = t, core + plug
    if eng_reg is None:
        return {f"rw:{k}": v for k, v in counts.items()}
    add(eng_reg, "RwEngineRegisterPlugin", "rw-plugin", "high",
        f"called with (size, plugin ID, open, close) for {len(fam[eng_reg]['ids'])} plugin IDs "
        "including every core module 0x401 to 0x412")
    # callers: core modules, world modules, plugins
    for f, site, args in call_sites(funcs, eng_reg):
        pid = args.get(5)
        op, cl = args.get(6), args.get(7)
        if pid in CORE_MODULES:
            mod = CORE_MODULES[pid]
            names = KNOWN_MODULE_CB.get(mod)
            for cb, nm, which in ((op, names[0] if names else f"_rw{mod}ModuleOpen", "open"),
                                  (cl, names[1] if names else f"_rw{mod}ModuleClose", "close")):
                if is_code(cb):
                    add(cb, nm, "rw-plugin", "medium" if names else "low",
                        ("" if names else "descriptive: ") +
                        f"{which} callback of core module {pid:#x} ({mod}) in RwEngineRegisterPlugin")
        elif pid in WORLD_MODULES:
            mod = WORLD_MODULES[pid]
            for cb, which in ((op, "Open"), (cl, "Close")):
                if is_code(cb):
                    add(cb, f"_rp{mod}Module{which}", "rw-plugin", "low",
                        f"descriptive: {which.lower()} callback of world module {pid:#x} ({mod})")
        elif pid in PLUGINS:
            base = PLUGINS[pid]
            for cb, which in ((op, "Open"), (cl, "Close")):
                if is_code(cb):
                    add(cb, f"{base}Engine{which}", "rw-plugin", "low",
                        f"descriptive: engine {which.lower()} callback of plugin {pid:#x}")
    core_caller = [c for c in fam[eng_reg]["callers"]
                   if sum(1 for _, t, a in funcs[c].calls if t == eng_reg and a.get(5) in CORE_MODULES) >= 5]
    world_caller = [c for c in fam[eng_reg]["callers"]
                    if sum(1 for _, t, a in funcs[c].calls if t == eng_reg and a.get(5) in WORLD_MODULES) >= 5]
    for c in world_caller:
        add(c, "RpWorldPluginAttach", "rw-plugin", "high",
            "registers the world modules 0x501 to 0x50b with RwEngineRegisterPlugin")
    for f, site, args in call_sites(funcs, eng_reg):
        pid = args.get(5)
        if pid in PLUGINS and f.entry not in world_caller:
            add(f.entry, PLUGINS[pid] + "PluginAttach", "rw-plugin", "high",
                f"registers engine plugin {pid:#x} with RwEngineRegisterPlugin")
        elif pid in TOOLKIT_INIT:
            add(f.entry, TOOLKIT_INIT[pid], "rw-plugin", "high",
                f"registers engine plugin {pid:#x} with RwEngineRegisterPlugin")
        elif pid == 0x509 and f.entry not in world_caller:
            add(f.entry, "_rpWorldObjRegisterExtensions", "rw-plugin", "medium",
                "registers rwID_WORLDOBJMODULE (0x509) and its camera, light and clump extensions")

    # RwEngineInit calls the core-module registration helper
    engine_init = None
    for c in core_caller:
        add(c, "_rwEngineRegisterCoreModules", "rw-plugin", "low",
            "descriptive: registers core modules 0x401 to 0x412 with RwEngineRegisterPlugin")
        callers = funcs[c].callers
        if len(callers) == 1:
            engine_init = next(iter(callers))
            add(engine_init, "RwEngineInit", "rw-api", "high",
                "only caller of the core-module registration; called from the game's level boot "
                "before the plugin attach and RwEngineOpen")

    # RwEngineGetPluginOffset: one argument, plugin IDs, next to RwEngineRegisterPlugin
    for t, d in fam.items():
        if t != eng_reg and abs(t - eng_reg) < 0x80 and d["argpos"][4] and not d["argpos"][5]:
            add(t, "RwEngineGetPluginOffset", "rw-plugin", "high",
                "takes a plugin ID in a0, defined right after RwEngineRegisterPlugin")

    # Object plugin families by call shape
    reg_fns, stream_fns, cb_fns, off_fns = {}, {}, {}, {}
    for t, d in fam.items():
        if t == eng_reg or t not in funcs:
            continue
        ids = set(d["ids"])
        sh = d["shapes"].most_common(1)[0][0]
        size = funcs[t].size
        if d["argpos"][5] and size == 68:
            reg_fns[t] = ids
        elif d["argpos"][4] and size == 56 and sh[1:] == ("C", "C", "C"):
            stream_fns[t] = ids
        elif d["argpos"][4] and size == 40 and sh[1] == "C":
            cb_fns[t] = ids
        elif d["argpos"][4] and size == 36:
            off_fns[t] = ids

    obj_of = {}
    # The register function that receives PTank (atomic only) is RpAtomic...
    for t, ids in reg_fns.items():
        if 0x12f in ids:
            obj_of[t] = "RpAtomic"
        elif {0x50e, 0x510} <= ids and 0x120 not in ids:
            obj_of[t] = "RpGeometry"
        elif {0x50e, 0x510} <= ids:
            obj_of[t] = "RpWorldSector"
        elif ids == {0x110}:
            obj_of[t] = "RwTexture"
        elif 0x40c in ids and 0x509 in ids:
            obj_of[t] = "RwCamera"
        elif ids == {0x40c}:
            obj_of[t] = "RwRaster"
        elif ids <= {0x114, 0x120, 0x131} and len(ids) >= 2:
            obj_of[t] = "RpMaterial"
    atomic = [t for t, o in obj_of.items() if o == "RpAtomic"]
    for t, ids in reg_fns.items():
        if t in obj_of:
            continue
        if ids == {0x509}:
            # RpClumpRegisterPlugin is defined right after RpAtomicRegisterPlugin
            # (baclump.c); the other 0x509-only one is RpLightRegisterPlugin
            obj_of[t] = "RpClump" if atomic and 0 < t - atomic[0] < 0x100 else "RpLight"
        elif ids == {0x114}:
            obj_of[t] = "RpWorld"
    for t, o in obj_of.items():
        add(t, f"{o}RegisterPlugin", "rw-plugin", "high" if o != "RpLight" else "medium",
            f"(size, plugin ID, ctor, dtor, copy) shape; plugin IDs {' '.join(hex(i) for i in sorted(reg_fns[t]))}")

    def owner(t, ids):
        """Object of a stream/callback/offset function: the nearest
        register function at or before it whose IDs cover these IDs."""
        best_t, best_d = None, None
        for r, o in obj_of.items():
            if ids <= reg_fns[r] | {0x50f}:
                d = abs(t - r)
                if best_d is None or d < best_d:
                    best_t, best_d = r, d
        return obj_of.get(best_t) if best_t is not None else None

    for t, ids in stream_fns.items():
        o = owner(t, ids)
        if o:
            add(t, f"{o}RegisterPluginStream", "rw-plugin", "high",
                f"(plugin ID, read, write, getSize) shape; plugin IDs {' '.join(hex(i) for i in sorted(ids))}")
    by_obj = defaultdict(list)
    for t, ids in cb_fns.items():
        o = owner(t, ids)
        if o:
            by_obj[o].append(t)
    for o, ts in by_obj.items():
        ts.sort()
        if len(ts) == 2:
            pairs = [(ts[0], "Always"), (ts[1], "Rights")]
        else:
            ids = cb_fns[ts[0]]
            kind = "Rights" if 0x131 in ids else ("Always" if 0x50f in ids else None)
            pairs = [(ts[0], kind)] if kind else []
        for t, kind in pairs:
            add(t, f"{o}SetStream{kind}CallBack", "rw-plugin", "medium",
                f"(plugin ID, callback) shape; IDs {' '.join(hex(i) for i in sorted(cb_fns[t]))}; "
                "Always is defined before Rights in the RenderWare sources")
    for t, ids in off_fns.items():
        if reg.get(t) is not None:
            continue
        o = owner(t, ids)
        if o:
            add(t, f"{o}GetPluginOffset", "rw-plugin", "medium",
                f"one plugin ID argument; IDs {' '.join(hex(i) for i in sorted(ids))}")

    # Plugin callbacks registered on objects: descriptive names. One function
    # can serve several roles (a no-op used as both constructor and
    # destructor, one stream reader for geometry and world sectors), so the
    # roles are collected first.
    roles = defaultdict(list)   # callback -> [(base, obj, what, pid, registrar)]
    for t, o in obj_of.items():
        for f, site, args in call_sites(funcs, t):
            pid = args.get(5)
            base = PLUGINS.get(pid) or (f"_rp{WORLD_MODULES[pid]}" if pid in WORLD_MODULES else None)
            if not base:
                continue
            for r, what in ((6, "Constructor"), (7, "Destructor")):
                if is_code(args.get(r)):
                    roles[args[r]].append((base, o[2:], what, pid, f"{o}RegisterPlugin"))
    for t in stream_fns:
        o = owner(t, stream_fns[t])
        if not o:
            continue
        for f, site, args in call_sites(funcs, t):
            pid = args.get(4)
            base = PLUGINS.get(pid) or (f"_rp{WORLD_MODULES[pid]}" if pid in WORLD_MODULES else None)
            if not base:
                continue
            for r, what in ((5, "StreamRead"), (6, "StreamWrite"), (7, "StreamGetSize")):
                if is_code(args.get(r)):
                    roles[args[r]].append((base, o[2:], what, pid, f"{o}RegisterPluginStream"))
    for cb, rs in roles.items():
        uniq = sorted({(b, ob, w) for b, ob, w, _, _ in rs})
        bases = {b for b, _, _ in uniq}
        if len(bases) != 1:
            continue
        base = bases.pop()
        if len(uniq) == 1:
            _, ob, w = uniq[0]
            name = f"{base}{ob}{w}"
        else:
            name = base + "_" + "_".join(f"{ob}{w}" for _, ob, w in uniq)
        pid = rs[0][3]
        used = ", ".join(sorted({f"{w.lower()} for {r[4]}" for r in rs for w in [r[2]]}))
        add(cb, name, "rw-plugin", "low",
            f"descriptive: callback plugin {pid:#x} registers ({used})")

    # --- streams -----------------------------------------------------------
    find_chunk = write_header = None
    cand_find, cand_write = Counter(), Counter()
    chunk_ids = defaultdict(set)
    for f in funcs.values():
        for site, t, args in f.calls:
            if t is None:
                continue
            if args.get(7) == RW_VERSION:
                cand_write[t] += 1
            v = args.get(5)
            if v in CORE_CHUNKS or v in PLUGINS:
                chunk_ids[t].add(v)
                cand_find[t] += 1
    # RwStreamFindChunk sees rwID_STRUCT, at least five object chunk types and
    # plugin chunk IDs; other functions that take small integers in a1 do not
    objects = {0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0e, 0x0f, 0x10, 0x12, 0x14, 0x15, 0x16, 0x1a}
    for t in list(cand_find):
        ids = chunk_ids[t]
        if 0x01 not in ids or len(ids & objects) < 5 or not ids & set(PLUGINS):
            del cand_find[t]
    if cand_write:
        write_header, n = cand_write.most_common(1)[0]
        if n >= 5:
            add(write_header, "_rwStreamWriteVersionedChunkHeader", "rw-chunk", "high",
                f"{n} calls pass the library version {RW_VERSION:#x} as the fourth argument "
                "(the RwStreamWriteChunkHeader macro)")
        else:
            write_header = None
    if cand_find:
        find_chunk, n = cand_find.most_common(1)[0]
        if n >= 10 and find_chunk != write_header:
            add(find_chunk, "RwStreamFindChunk", "rw-chunk", "high",
                f"{n} calls pass a chunk ID as the second argument: rwID_STRUCT, "
                f"{len(chunk_ids[find_chunk] & objects)} object chunk types and plugin chunks")
        else:
            find_chunk = None
    # readers: a reader looks for the chunks of the objects it contains, so
    # the set of child chunk types it asks RwStreamFindChunk for identifies it
    if find_chunk:
        kids = defaultdict(set)
        for f in funcs.values():
            if not (RW_LO <= f.entry < RW_HI):
                continue
            for _, t, a in f.calls:
                if t == find_chunk and a.get(5) not in (None, 0x01, 0x03):
                    kids[f.entry].add(a[5])
        claims = defaultdict(list)
        for fn, ks in kids.items():
            if reg.get(fn) is not None:
                continue
            for name, need, extra in CONTAINER_READERS:
                if need <= ks and ks <= need | extra:
                    claims[name].append(fn)
        for name, fns in claims.items():
            if len(fns) == 1:
                need = next(n for nm, n, _ in CONTAINER_READERS if nm == name)
                add(fns[0], name, "rw-chunk", "medium",
                    "looks for child chunks " + " ".join(f"{k:#x}" for k in sorted(kids[fns[0]])) +
                    " with RwStreamFindChunk")
    # writers: first versioned header written is the object's own chunk
    writer_of = defaultdict(list)
    if write_header:
        for f in funcs.values():
            first = next((a.get(5) for _, t, a in f.calls if t == write_header), None)
            if first in WRITERS:
                writer_of[first].append(f.entry)
    for chunk, fs in writer_of.items():
        if len(fs) == 1:
            add(fs[0], WRITERS[chunk], "rw-chunk", "medium",
                f"its first chunk header is type {chunk:#x}")

    # --- source files ------------------------------------------------------
    var_file, direct, files = attribute_files(ctx, eng_reg)
    ctx.rw_files = files
    counts["module_vars"] = len(var_file)
    counts["file_direct"] = len(direct)
    counts["file_filled"] = len(files)

    # --- engine lifecycle ----------------------------------------------------
    if engine_init is not None:
        for boot in funcs[engine_init].callers:
            seq = [t for _, t, _ in funcs[boot].calls if t is not None]
            if engine_init not in seq:
                continue
            rest = seq[seq.index(engine_init) + 1:]
            near = [t for t in rest if abs(t - engine_init) < 0x400 and t != engine_init]
            # level boot order: Open, Start, ..., Stop, Close, Term
            if len(near) >= 5 and len(set(near[:5])) == 5:
                for t, nm in zip(near[:5], ("RwEngineOpen", "RwEngineStart", "RwEngineStop",
                                            "RwEngineClose", "RwEngineTerm")):
                    add(t, nm, "rw-api", "medium",
                        f"called after RwEngineInit by the level boot at {boot:#010x} in the "
                        "RenderWare start-up and shutdown order")
                break
    return {f"rw:{k}": v for k, v in counts.items()}


# Module -> RenderWare source file (rwsdk/ paths as in the $Id strings)
MODULE_FILES = {
    ("core", "Vector"): "src/plcore/bavector.c", ("core", "Matrix"): "src/plcore/bamatrix.c",
    ("core", "Frame"): "src/baframe.c", ("core", "Stream"): "src/plcore/bastream.c",
    ("core", "Camera"): "src/bacamera.c", ("core", "Image"): "src/baimage.c",
    ("core", "Raster"): "src/baraster.c", ("core", "Texture"): "src/batextur.c",
    ("core", "Pipe"): "src/pipe/p2/bapipe.c", ("core", "Immediate"): "src/pipe/p2/baim3d.c",
    ("core", "Resources"): "src/plcore/baresour.c", ("core", "Color"): "src/plcore/bacolor.c",
    ("core", "Error"): "src/plcore/baerr.c", ("core", "ChunkGroup"): "src/plcore/batkbin.c",
    ("world", "Material"): "world/bamateri.c", ("world", "Mesh"): "world/bamesh.c",
    ("world", "Geometry"): "world/bageomet.c", ("world", "Clump"): "world/baclump.c",
    ("world", "Light"): "world/balight.c", ("world", "WorldObj"): "world/baworobj.c",
    ("world", "Sector"): "world/basector.c", ("world", "World"): "world/baworld.c",
    ("world", "BinWorld"): "world/babinwor.c",
    ("plugin", "RpMorph"): "plugin/morph/rpmorph.c", ("plugin", "RpRandom"): "plugin/random/rprandom.c",
    ("plugin", "RpLtMap"): "tool/ltmap (lmrgbren.c, lmwcren.c)", ("plugin", "RpSkin"): "plugin/skin2/rpskin.c",
    ("plugin", "RpCollision"): "plugin/collis/ctbuild.c", ("plugin", "RpMatFX"): "plugin/matfx/rpmatfx.c",
    ("plugin", "RpDMorph"): "plugin/dmorph/rpdmorph.c", ("plugin", "RpPTank"): "plugin/ptank/rpptank.c",
    ("plugin", "RpPDS"): "plugin/pds", ("plugin", "RpADC"): "plugin/adc/rpadc.c",
    ("plugin", "RtAnim"): "tool/anim/rtanim.c",
}


# Functions named by the rules above that sit in a known file
NAME_FILES = [
    ("RwEngine", "src/badevice.c"), ("_rwEngineRegisterCoreModules", "src/badevice.c"),
    ("RwMatrix", "src/plcore/bamatrix.c"), ("_rwMatrix", "src/plcore/bamatrix.c"),
    ("RwV3d", "src/plcore/bavector.c"), ("_rwVector", "src/plcore/bavector.c"),
    ("RwCameraStream", "src/babincam.c"), ("RwCamera", "src/bacamera.c"), ("_rwCamera", "src/bacamera.c"),
    ("RwFrame", "src/baframe.c"), ("_rwFrame", "src/baframe.c"),
    ("RwTextureRegisterPluginStream", "src/babintex.c"), ("RwTextureStream", "src/babintex.c"),
    ("RwTexDictionaryStream", "src/babintex.c"),
    ("RwTexture", "src/batextur.c"), ("_rwTexture", "src/batextur.c"),
    ("RwRaster", "src/baraster.c"), ("_rwRaster", "src/baraster.c"),
    ("RwImage", "src/baimage.c"), ("_rwImage", "src/baimage.c"),
    ("_rwStreamModule", "src/plcore/bastream.c"),
    ("RpAtomic", "world/baclump.c"), ("RpClump", "world/baclump.c"),
    ("RpGeometry", "world/bageomet.c"), ("_rpMaterialList", "world/bamatlst.c"),
    ("RpMaterial", "world/bamateri.c"), ("RpWorldSector", "world/basector.c"),
    ("RpWorldPluginAttach", "world/baworld.c"), ("RpWorldStream", "world/babinwor.c"),
    ("RpWorld", "world/baworld.c"), ("RpLight", "world/balight.c"),
    ("_rpWorldObj", "world/baworobj.c"),
    ("RpRandomMT", "plugin/random/mertwist.c"), ("RpRandom", "plugin/random/rprandom.c"),
    ("RpMorph", "plugin/morph/rpmorph.c"), ("RpSkin", "plugin/skin2/rpskin.c"),
    ("RpMatFX", "plugin/matfx/rpmatfx.c"), ("RpDMorph", "plugin/dmorph/rpdmorph.c"),
    ("RpPTank", "plugin/ptank/rpptank.c"), ("RpADC", "plugin/adc/rpadc.c"),
    ("RpCollision", "plugin/collis/ctbuild.c"), ("RtAnim", "tool/anim/rtanim.c"),
]


def module_var_of(elf, entry, end):
    """The global an engine-plugin open callback (instance, offset, size)
    stores its offset argument (a1) into: the module's globalsOffset."""
    import mips
    insns = mips.decode_range(elf, entry, end)
    holders = {mips.A1}
    for ins, regs in mips.track(insns, gp=0x00719ff0):
        if ins.op == "sw" and ins.rt in holders:
            a = mips.mem_address(ins, regs)
            if a is not None and 0x00712000 <= a < 0x007fe1bc:
                return a
        if ins.op in ("move", "move_rt"):
            src = ins.rs if ins.op == "move" else ins.rt
            if src in holders:
                holders.add(ins.dest)
                continue
        if ins.dest is not None:
            holders.discard(ins.dest)
        if ins.is_call:
            holders -= {4, 5, 6, 7}
    return None


def attribute_files(ctx, eng_reg):
    """RenderWare source file per function: module variables from the open
    callbacks, then gap filling between functions of the same file."""
    elf, funcs = ctx.elf, ctx.funcs
    var_file = {}
    for f, site, args in call_sites(funcs, eng_reg):
        pid, op = args.get(5), args.get(6)
        if pid in CORE_MODULES:
            key = ("core", CORE_MODULES[pid])
        elif pid in WORLD_MODULES:
            key = ("world", WORLD_MODULES[pid])
        elif pid in PLUGINS:
            key = ("plugin", PLUGINS[pid])
        elif pid in TOOLKIT_INIT:
            key = ("plugin", "RtAnim")
        else:
            continue
        path = MODULE_FILES.get(key)
        if not path or op not in funcs:
            continue
        var = module_var_of(elf, op, funcs[op].end)
        if var is not None:
            var_file[var] = path
    # rodata windows: a file's constants follow its $Id string
    ids = []
    for m in re.finditer(rb"\$Id: //RenderWare/RW36Active/rwsdk/([^#]+)#\d+ \$", elf.data):
        off = m.start()
        while elf.data[off - 1] != 0:
            off -= 1
        sec = elf.by_name[".rodata"]
        ids.append((sec.addr + off - sec.offset, m.group(1).decode()))
    ids.sort()
    starts = [a for a, _ in ids]
    # windows followed by non-RenderWare rodata (RW Audio after rtfsyst.c,
    # Karma after rpadc.c) are not used
    dirty = {"tool/fsyst/rtfsyst.c", "plugin/adc/rpadc.c"}
    import bisect
    direct = {}
    for e, f in funcs.items():
        if not (RW_LO <= e < RW_HI):
            continue
        files = {var_file[a] for _, a in f.addrs if a in var_file}
        for _, a in f.addrs:
            if starts and starts[0] <= a < starts[-1] + 0x200:
                path = ids[bisect.bisect_right(starts, a) - 1][1]
                if path not in dirty:
                    files.add(path)
        name = ctx.reg.name_of(e) or ""
        for prefix, path in NAME_FILES:
            if name.startswith(prefix):
                files.add(path)
                break
        if len(files) == 1:
            direct[e] = files.pop()
    # gap fill: everything between two functions of the same file
    order = sorted(e for e in funcs if RW_LO <= e < RW_HI)
    out = dict(direct)
    anchors = [e for e in order if e in direct]
    pos = {e: i for i, e in enumerate(order)}
    for a, b in zip(anchors, anchors[1:]):
        if direct[a] == direct[b]:
            for e in order[pos[a] + 1:pos[b]]:
                out.setdefault(e, direct[a])
    return var_file, direct, out
