# tools/karma/sink.py GAME_LOG...: each ragdoll after a HumanCharacter::Die, from a run with
# CW_KARMA_TRACE=1 (tools/karma/fight.sh). The ragdoll is the first group of 3+ Karma world queries
# within 150 units of each other in the 20 frames after the death (a group with a body of radius
# over 60 is the player's, skipped); each body is then followed frame by frame (nearest query with
# the same radius, within 200 units) for up to 150 frames. Reported per death: how far the lowest
# body went below the start floor (the lowest body in the first frame), how high one went, the
# widest spread between two bodies, how long the bodies were queried (Karma stops once they sleep)
# and where each came to rest (its centre's height over the surface below). A ragdoll that falls
# through the level goes hundreds of units down and stops being queried within about 30 frames.
import re, sys, collections
pat = re.compile(r"\[karma-q\] frame (\d+) (?:model \S+ )?pos (\S+) (\S+) (\S+) r (\S+) tris (-?\d+) depth (\S+)")
die = re.compile(r"frame (\d+): HumanCharacter::Die")
def d2(a, b): return (a[1] - b[1]) ** 2 + (a[2] - b[2]) ** 2 + (a[3] - b[3]) ** 2
for path in sys.argv[1:]:
    byf = collections.defaultdict(list); deaths = []
    for l in open(path, encoding="latin1"):
        m = pat.search(l)
        if m:
            q = (int(m[1]), float(m[2]), float(m[3]), float(m[4]), float(m[5]), int(m[6]), float(m[7]))
            byf[q[0]].append(q); continue
        d = die.search(l)
        if d: deaths.append(int(d[1]))
    print(path)
    falls = []
    for D in deaths:
        group = None
        for f in range(D + 1, D + 21):
            qs = byf.get(f, [])
            for a in qs:
                near = [b for b in qs if d2(a, b) < 150 ** 2]
                if len(near) >= 3:
                    group = near; break
            if group: break
        if not group:
            print(f"  death at {D}: no ragdoll found"); continue
        tracks = [[q] for q in group]
        f = group[0][0]
        for g in range(f + 1, f + 150):
            qs = byf.get(g, [])
            for t in tracks:
                last = t[-1]
                c = [q for q in qs if abs(q[4] - last[4]) < 0.6 and d2(q, last) < 200 ** 2]
                if c: t.append(min(c, key=lambda q: d2(q, last)))
        if any(t[0][4] > 60 for t in tracks):
            print(f"  death at {D}: the player (bodies of r over 60), skipped"); continue
        floor = min(t[0][2] for t in tracks)
        low = min(q[2] for t in tracks for q in t)
        high = max(q[2] for t in tracks for q in t)
        span = max(t[-1][0] for t in tracks) - f
        # Spread: the largest distance between two of the ragdoll's bodies, at its widest.
        spread = 0.0
        for g in range(f, f + span + 1):
            pts = [q for t in tracks for q in t if q[0] == g]
            for i in range(len(pts)):
                for j in range(i + 1, len(pts)):
                    spread = max(spread, d2(pts[i], pts[j]) ** 0.5)
        end = [t[-1] for t in tracks]
        rest = sorted(q[6] for q in end if q[6] < 1e8)
        falls.append(floor - low)
        print(f"  death at {D}: {len(tracks)} bodies, lowest went {floor - low:.0f} below the start floor, "
              f"highest {high - floor:.0f} above it, widest spread {spread:.0f}, followed {span} frames, "
              f"end heights over the surface below: {' '.join('%.0f' % x for x in rest)}")
    if falls:
        print(f"  {sum(1 for x in falls if x > 60)} of {len(falls)} ragdolls went over 60 below their start")
