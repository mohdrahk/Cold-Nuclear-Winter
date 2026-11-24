"""Game speed from a coldwinter.exe log: pad reads a second (docs/FINISH.md package 3).

    python -I tools/render/pad_rate.py GAME_LOG [GAME_LOG ...] [--from SECONDS]

The host logs "[pad] port-0 read N at T s" every 50 reads. Full speed is about 30 reads a
second (one a game frame at 30 fps); the rate is taken from --from (default 60 s, past the boot
and the menus) to the last line, with the slowest 10 s window and the mean [host-fps].
"""

import re
import sys

READ = re.compile(rb"\[pad\] port-0 read (\d+) at ([0-9.]+) s")
FPS = re.compile(rb"\[host-fps\] ([0-9.]+) fps")


def rate(path, start):
    points = []
    fps = []
    with open(path, "rb") as f:
        for line in f:
            m = READ.search(line)
            if m:
                points.append((float(m.group(2)), int(m.group(1))))
                continue
            m = FPS.search(line)
            if m:
                fps.append(float(m.group(1)))
    late = [p for p in points if p[0] >= start]
    if len(late) < 2:
        return None
    t0, n0 = late[0]
    t1, n1 = late[-1]
    worst = None
    for i, (ta, na) in enumerate(late):
        for tb, nb in late[i + 1:]:
            if tb - ta >= 10.0:
                r = (nb - na) / (tb - ta)
                worst = r if worst is None else min(worst, r)
                break
    mean_fps = sum(fps) / len(fps) if fps else 0.0
    return (n1 - n0) / (t1 - t0), worst, t1, n1, mean_fps


def main():
    args = sys.argv[1:]
    start = 60.0
    if "--from" in args:
        i = args.index("--from")
        start = float(args[i + 1])
        del args[i:i + 2]
    for path in args:
        r = rate(path, start)
        if r is None:
            print(f"{path}: no pad reads after {start:.0f} s")
            continue
        mean, worst, t1, n1, fps = r
        worst_text = f"{worst:.1f}" if worst is not None else "-"
        print(f"{path}: {mean:.1f} reads/s from {start:.0f} s (slowest 10 s {worst_text}), "
              f"{n1} reads at {t1:.1f} s, host-fps {fps:.1f}")


if __name__ == "__main__":
    main()
