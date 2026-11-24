#!/usr/bin/env python3
"""Print the draw list of an N0 frame capture (PS2X_CAPTURE_FRAME output).

The GS side of a capture is the raw GIF stream, so the draw list is decoded here
from the PACKED and REGLIST records: PRIM, TEX0, ALPHA, TEST and ZBUF, plus the
vertex kick that makes each primitive. A one-vertex tag is a strip continuation,
not a draw, so the count follows the GS's own vertex kick and not the NLOOP.
"""
import argparse
import struct

HEADER = "<4sIIQIIIQQQQQQ"
KICK = "<IIIII16384s512s"
# Version 2 appends TOP, ITOP, the MSCNT flag, the code hash, VI and the 16 KB code.
KICK2 = KICK + "IIIIQ16i16384s"
EVENT = "<IIIIQQQ" + "I" * 9 + "I" * 12 + "I" * 4 + "I" * 3 + "I" * 4

EVENT_FIELDS = [
    "kickIndex", "kind", "reg", "vertexCount",
    "regValue", "alpha", "test",
    "primType", "iip", "tme", "fge", "abe", "aa1", "fst", "ctxt", "fix",
    "tbp0", "tbw", "psm", "tw", "th", "tcc", "tfx", "cbp", "cpsm", "csm", "csa", "cld",
    "fbp", "fbw", "fbsm", "fbmsk",
    "zbp", "zpsm", "zmask",
    "gifSize", "gifNloop", "gifFlg", "gifNreg",
]
KIND_NAMES = {0: "giftag", 1: "register", 2: "draw", 3: "transfer", 4: "present"}
PRIM_NAMES = {0: "point", 1: "line", 2: "linestrip", 3: "tri", 4: "tristrip", 5: "trifan", 6: "sprite"}
PRIM_FLAGS = (("iip", 3), ("tme", 4), ("fge", 5), ("abe", 6), ("aa1", 7), ("fst", 8), ("ctxt", 9), ("fix", 10))

# GS register addresses the draw line needs.
REG_PRIM, REG_TEX0_1, REG_ALPHA_1, REG_TEST_1, REG_ZBUF_1 = 0x00, 0x06, 0x42, 0x47, 0x4E


def load(path):
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < struct.calcsize(HEADER):
        raise SystemExit(f"{path}: too short for an N0 capture ({len(data)} bytes)")
    (magic, version, header_size, vsync, kick_count, event_count, packet_count,
     local_size, kick_off, event_off, packet_off, packet_data_off, local_off) = struct.unpack_from(HEADER, data, 0)
    if magic != b"CWN0" or version not in (1, 2):
        raise SystemExit(f"{path}: not an N0 capture: {magic!r} version {version}")
    kicks = []
    for i in range(kick_count):
        layout = KICK2 if version >= 2 else KICK
        fields = struct.unpack_from(layout, data, kick_off + i * struct.calcsize(layout))
        kick = {"unit": fields[0], "entryPc": fields[1], "dataSize": fields[2],
                "packetStart": fields[3], "packetCount": fields[4],
                "data": fields[5], "vf": struct.unpack("<128f", fields[6])}
        if version >= 2:
            kick.update({"top": fields[7], "itop": fields[8], "continued": fields[9],
                         "codeHash": fields[11], "vi": fields[12:28], "code": fields[28]})
        kicks.append(kick)
    events = []
    for i in range(event_count):
        fields = struct.unpack_from(EVENT, data, event_off + i * struct.calcsize(EVENT))
        events.append(dict(zip(EVENT_FIELDS, fields)))
    packets = []
    at = packet_data_off
    for i in range(packet_count):
        kick_index, gif_path, size = struct.unpack_from("<III", data, packet_off + i * 12)
        packets.append({"kickIndex": kick_index, "path": gif_path, "size": size,
                        "data": data[at:at + size]})
        at += size
    return {"path": path, "version": version, "vsync": vsync, "kicks": kicks, "events": events, "packets": packets,
            "localSize": local_size}


def prim_name(prim):
    return PRIM_NAMES.get(prim & 7, f"type{prim & 7}")


def tex0_fields(reg):
    return {"tbp0": (reg & 0x3FFF) << 6, "tbw": ((reg >> 14) & 0x3F) << 6,
            "psm": (reg >> 20) & 0x3F, "tw": (reg >> 26) & 0xF, "th": (reg >> 30) & 0xF,
            "tcc": (reg >> 34) & 0xF, "tfx": (reg >> 38) & 0xF}


def parse_packets(cap):
    """Replay the GS primitive assembly from the raw GIF packets: the PACKED and
    REGLIST NLOOP x NREG walks, the A+D register writes, and the vertex kick that
    produces each draw."""
    draws = []
    state = {REG_PRIM: 0, REG_TEX0_1: 0, REG_ALPHA_1: 0, REG_TEST_1: 0, REG_ZBUF_1: 0}
    needed = {0: 1, 1: 2, 2: 2, 3: 3, 4: 3, 5: 3, 6: 2}
    vtx_count = 0

    def draw(kick_index):
        nonlocal vtx_count
        prim = state[REG_PRIM]
        need = needed.get(prim & 7, 0)
        if need == 0 or vtx_count < need:
            return
        draws.append({"kick": kick_index, "verts": need, "prim": prim,
                      "tex0": state[REG_TEX0_1], "alpha": state[REG_ALPHA_1],
                      "test": state[REG_TEST_1], "zbuf": state[REG_ZBUF_1]})
        kind = prim & 7
        vtx_count = 0 if kind in (0, 1, 3, 6) else (1 if kind == 2 else 2)

    def write(reg, value, kick_index):
        if reg == REG_PRIM:
            state[REG_PRIM] = value & 0x7FF
        elif reg in state:
            state[reg] = value
        elif reg == 0x0F:
            draw(kick_index)

    def vertex(kick_index, auto_kick):
        nonlocal vtx_count
        vtx_count += 1
        if auto_kick:
            draw(kick_index)

    for packet in cap["packets"]:
        data = packet["data"]
        kick_index = packet["kickIndex"]
        off = 0
        while off + 16 <= len(data):
            lo, hi = struct.unpack_from("<QQ", data, off)
            off += 16
            nloop = lo & 0x7FFF
            flg = (lo >> 58) & 3
            nreg = (lo >> 60) & 0xF or 16
            if (lo >> 46) & 1:
                state[REG_PRIM] = (lo >> 47) & 0x7FF
            regs = [(hi >> (i * 4)) & 0xF for i in range(nreg)]
            if flg == 0:  # PACKED: nloop vertices, 128-bit registers each
                if off + nloop * nreg * 16 > len(data):
                    break
                for _ in range(nloop):
                    for reg in regs:
                        value_lo, value_hi = struct.unpack_from("<QQ", data, off)
                        off += 16
                        if reg == 0x00:
                            state[REG_PRIM] = value_lo & 0x7FF
                        elif reg in (0x04, 0x05):
                            vertex(kick_index, not ((value_hi >> 47) & 1))
                        elif reg in (0x0C, 0x0D):
                            vertex(kick_index, False)
                        elif reg == 0x0E:  # A+D: the address in hi's low byte, the value in lo
                            write(value_hi & 0xFF, value_lo, kick_index)
                        elif reg == 0x0F:
                            draw(kick_index)
                        elif reg in state:
                            state[reg] = value_lo
            elif flg == 1:  # REGLIST: nloop * nreg 64-bit registers, odd count padded to 16
                if off + nloop * nreg * 8 > len(data):
                    break
                for _ in range(nloop):
                    for reg in regs:
                        value = struct.unpack_from("<Q", data, off)[0]
                        off += 8
                        write(reg, value, kick_index)
                if (nloop * nreg) & 1:
                    off += 8
            else:  # IMAGE, and FLG 3 which behaves like it
                off += nloop * 16
    return draws


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("capture")
    ap.add_argument("--limit", type=int, default=200, help="draws to print, 0 for all (default 200)")
    ap.add_argument("--summary", action="store_true", help="counts only")
    args = ap.parse_args()

    cap = load(args.capture)
    draws = parse_packets(cap)
    kicks = cap["kicks"]
    print(f"{args.capture}: vsync {cap['vsync']}, {len(kicks)} kicks, {len(cap['events'])} events, "
          f"{len(cap['packets'])} packets, {len(draws)} draws, local {cap['localSize']} bytes")
    if args.summary:
        return
    for i, d in enumerate(draws):
        if args.limit and i >= args.limit:
            print(f"  ... {len(draws) - i} more draws (use --limit 0)")
            break
        kick = kicks[d["kick"]] if d["kick"] < len(kicks) else None
        pc = f"0x{kick['entryPc']:08x}" if kick else "?"
        unit = kick["unit"] if kick else "?"
        prim = d["prim"]
        flags = "".join(name for name, bit in PRIM_FLAGS if (prim >> bit) & 1)
        t = tex0_fields(d["tex0"])
        print(f"  draw {i:5d} kick {d['kick']:4d} unit {unit} pc {pc} verts {d['verts']:4d} "
              f"prim {prim & 7}:{prim_name(prim):9s} {flags:22s} "
              f"tex0(tbp0=0x{t['tbp0']:x} tbw={t['tbw']} psm={t['psm']} tw={t['tw']} th={t['th']} "
              f"tcc={t['tcc']} tfx={t['tfx']}) alpha 0x{d['alpha']:04x} test 0x{d['test']:04x} "
              f"zbuf 0x{d['zbuf']:04x}")


if __name__ == "__main__":
    main()
