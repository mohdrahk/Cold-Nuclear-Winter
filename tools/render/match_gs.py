#!/usr/bin/env python3
"""Pair cwreplay renders with the game's own GS frames (docs/NATIVE_PORT.md, R3 check).

    python -I tools/render/match_gs.py RENDER_DIR GS_DIR OUT_DIR [--top N]

RENDER_DIR holds cwreplay's offscreen renders named r_<game frame>.bmp; GS_DIR the runtime's
frame dumps (PS2X_DUMP_FRAMES_DIR, frame_NNNNNN.png). Game frames and dump numbers count
different things, so each render is compared (64x45 greyscale, mean absolute difference)
against every dump and paired with the closest; a side-by-side PNG per pair goes to OUT_DIR,
and the table of pairs and differences is printed. Game-derived pictures stay under build/.
"""
import os
import re
import sys

from PIL import Image


def small(path):
    return Image.open(path).convert("L").resize((64, 45))


def diff(a, b):
    pa, pb = a.tobytes(), b.tobytes()
    return sum(abs(x - y) for x, y in zip(pa, pb)) / len(pa)


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    rdir, gdir, odir = sys.argv[1:4]
    os.makedirs(odir, exist_ok=True)
    renders = sorted((int(m.group(1)), os.path.join(rdir, f)) for f in os.listdir(rdir)
                     if (m := re.match(r"r_(\d+)\.bmp$", f)))
    dumps = sorted((int(m.group(1)), os.path.join(gdir, f)) for f in os.listdir(gdir)
                   if (m := re.match(r"frame_(\d+)\.png$", f)))
    gs_small = [(n, p, small(p)) for n, p in dumps]
    last = 0
    for frame, path in renders:
        rs = small(path)
        # Dumps advance with game frames: search forward from the last pair, and a little back.
        window = [g for g in gs_small if g[0] >= last - 200] or gs_small
        best = min(window, key=lambda g: diff(rs, g[2]))
        d = diff(rs, best[2])
        last = best[0]
        left = Image.open(path).convert("RGB").resize((640, 448))
        right = Image.open(best[1]).convert("RGB").resize((640, 448))
        pair = Image.new("RGB", (1280, 448))
        pair.paste(left, (0, 0))
        pair.paste(right, (640, 0))
        pair.save(os.path.join(odir, f"pair_{frame}.png"))
        print(f"game frame {frame:6}: GS dump {best[0]:6}, mean difference {d:5.1f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
