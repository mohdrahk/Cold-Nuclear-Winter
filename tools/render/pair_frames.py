#!/usr/bin/env python3
"""Score native renders against the game's GS frames of the same game frames (R7).

    python -I tools/render/pair_frames.py RENDER_DIR GS_DIR OUT_DIR [--worst N] [--capture CWSC]

RENDER_DIR holds cwreplay's offscreen renders r_<game frame>.bmp; GS_DIR the game's frame dumps
of the same run, g<game frame>_<k>.png (the scene capture asks for them when
PS2X_DUMP_FRAMES_DIR is set; k counts uploaded frames after the frame was drawn). The k that
matches best over the whole run is the picture's delay; every frame the native renderer draws
something in (not movies or loading screens) is then scored at that k:
the mean absolute difference per channel (0..255) at 160x112. Prints the delay, the median,
90th percentile and worst frames, and writes side-by-sides (native left, game right) of the
worst N to OUT_DIR. With --capture (the run's scene capture), only frames after the level's own
.DFF was opened are scored (not the front end, its menus and movies). The last line is the
level's score, for the sweep: "score <median> <p90>".
Game-derived pictures stay under build/.
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from PIL import Image, ImageChops, ImageStat

SIZE = (160, 112)


def load(path):
    return Image.open(path).convert("RGB").resize(SIZE)


def diff(a, b):
    return sum(ImageStat.Stat(ImageChops.difference(a, b)).mean) / 3.0


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if len(args) < 3:
        print(__doc__)
        return 2
    worst_n = 6
    if "--worst" in sys.argv:
        worst_n = int(sys.argv[sys.argv.index("--worst") + 1])
    render_dir, gs_dir, out_dir = args[:3]
    level_start = None
    if "--capture" in sys.argv:
        import scene_dump  # noqa: E402

        frame = 0
        for kind, payload in scene_dump.records(sys.argv[sys.argv.index("--capture") + 1]):
            if kind == 1:
                frame = scene_dump.parse(kind, payload)["frame"]
            elif kind == 13 and level_start is None:
                # The level's own file: LEVELS/PS2/<name>.DFF, not the loading screen, the front
                # end, skins or weapons.
                path = scene_dump.parse(kind, payload)["path"].upper().replace(chr(92), "/")
                parts = path.split("/")
                name = parts[-1]
                if len(parts) >= 3 and parts[-3:-1] == ["LEVELS", "PS2"] and not name.startswith(("LASL.", "N_FE.")):
                    level_start = frame + 1
    os.makedirs(out_dir, exist_ok=True)
    renders = {}
    for name in os.listdir(render_dir):
        m = re.fullmatch(r"r_(\d+)\.bmp", name)
        if m:
            renders[int(m.group(1))] = os.path.join(render_dir, name)
    dumps = {}
    for name in os.listdir(gs_dir):
        m = re.fullmatch(r"g(\d+)_(\d+)\.png", name)
        if m:
            dumps[(int(m.group(1)), int(m.group(2)))] = os.path.join(gs_dir, name)
    frames = sorted(f for f in renders if any((f, k) in dumps for k in range(4)))
    if level_start is not None:
        print(f"level from game frame {level_start}: {sum(1 for f in frames if f < level_start)} front-end frames left out")
        frames = [f for f in frames if f >= level_start]
    # Frames the native renderer draws nothing in (movies, loading: in the game the native
    # picture hides there and the GS one shows) are not scored.
    blank = [f for f in frames if max(ImageStat.Stat(load(renders[f])).stddev) < 2.0]
    frames = [f for f in frames if f not in blank]
    print(f"{len(blank)} frames with nothing native to draw (movies, loading) left out")
    if not frames:
        print("no frames with both a render and a GS dump")
        return 1
    scores = {}
    for f in frames:
        a = load(renders[f])
        scores[f] = {k: diff(a, load(dumps[(f, k)])) for k in range(4) if (f, k) in dumps}
    delays = sorted({k for s in scores.values() for k in s})
    totals = {k: sum(s[k] for s in scores.values() if k in s) / max(1, sum(1 for s in scores.values() if k in s))
              for k in delays}
    delay = min(totals, key=totals.get)
    print("mean difference by delay:", ", ".join(f"k={k}: {v:.1f}" for k, v in sorted(totals.items())))
    per_frame = sorted(((s[delay], f) for f, s in scores.items() if delay in s))
    values = [v for v, _ in per_frame]
    median = values[len(values) // 2]
    p90 = values[min(len(values) - 1, int(len(values) * 0.9))]
    print(f"{len(values)} frames at delay {delay}: median {median:.1f}, 90% {p90:.1f}, best {values[0]:.1f}, "
          f"worst {values[-1]:.1f}")
    for v, f in per_frame[-worst_n:][::-1]:
        a = Image.open(renders[f]).convert("RGB").resize((640, 448))
        b = Image.open(dumps[(f, delay)]).convert("RGB").resize((640, 448))
        side = Image.new("RGB", (1280, 448))
        side.paste(a, (0, 0))
        side.paste(b, (640, 0))
        side.save(os.path.join(out_dir, f"worst_{f}.png"))
        print(f"  frame {f}: {v:.1f}")
    print(f"score {median:.1f} {p90:.1f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
