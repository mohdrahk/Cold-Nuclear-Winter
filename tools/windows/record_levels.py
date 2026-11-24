#!/usr/bin/env python3
"""Records the VU programs of each level: starts a new game in that level, plays a scripted while, adds to build/win/vu-programs.

    python -I tools/windows/record_levels.py "path/to/Cold Winter (USA).iso" [--seconds 300] [LEVEL ...]

Each run uses --start-level, so reaching a level takes no playing through. Run tools/windows/build.ps1 afterwards to compile
what was recorded. A level counts as reached only if the game's log shows its .DFF opening, and PRBR's not opening.
"""
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WIN = os.path.join(ROOT, "build", "win")
LEVELS = ("PRBR", "PRES", "CARE", "CAR2", "CAR3", "FHQ1", "FHQA", "FHQ2", "BIO1", "BIO2", "BIO3", "RIN1", "RIN2", "WIN1", "WIN2", "WIN3")
PAD = """# real time: menu presses into a new game, skip the intro, then move, look and fire
15:cross
20:cross
25:start
30:cross
35:cross
40:cross
45:cross
50:cross
55:cross
60:start
65:cross
70:cross
75:cross
80:cross
85:cross
90:cross
95:cross
100:cross
105:cross
110:cross
115:cross
120:cross
125:cross
130:start
134:cross
140:start
144:cross
150:start
154:cross
165:stick:ly=0:hold=6
173:stick:rx=255:hold=2
176:stick:ly=0:hold=6
184:r1:hold=2
187:stick:rx=0:hold=2
190:stick:ly=0:hold=6
198:r1:hold=2
201:stick:rx=255:hold=3
205:stick:ly=0:hold=8
214:r1:hold=2
218:stick:rx=0:hold=3
222:stick:ly=255:hold=5
228:cross
232:stick:lx=0:hold=5
238:r1:hold=2
242:stick:lx=255:hold=5
248:stick:ly=0:hold=8
257:r1:hold=2
260:start
264:cross
268:stick:ly=0:hold=8
277:r1:hold=2
"""


def entries(profile):
    try:
        with open(os.path.join(profile, "entries.txt"), encoding="ascii") as f:
            return len({line.strip() for line in f if line.strip()})
    except OSError:
        return 0


def record(level, iso, seconds, profile, exe):
    work = os.path.join(WIN, "record", level)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    pad_path = os.path.join(work, "record.pad")
    with open(pad_path, "w", encoding="ascii") as f:
        f.write(PAD)
    shutil.copytree(os.path.join(WIN, "userdata"), os.path.join(work, "userdata"), ignore=shutil.ignore_patterns("cache"))
    log_path = os.path.join(work, "run.log")
    before = entries(profile)
    env = dict(os.environ, PS2_VU_PROGRAM_PROFILE=profile)
    start = time.time()
    with open(log_path, "wb") as log:
        code = subprocess.call([exe, "--disc", iso, "--elf", os.path.join("data", "SLUS_208.45.linked"), "--data", os.path.join(work, "userdata"),
                                "--pad-file", pad_path, "--seconds", str(seconds), "--start-level", level],
                               cwd=WIN, env=env, stdout=log, stderr=subprocess.STDOUT)
    with open(log_path, "rb") as log:
        text = log.read().decode("latin1").upper()
    reached = f"\\{level}.DFF" in text and (level == "PRBR" or "\\PRBR.DFF" not in text)
    print(f"{level}: exit {code}, {int(time.time() - start)} s, reached {reached}, new programs {entries(profile) - before}, total {entries(profile)}", flush=True)
    return reached


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    iso, seconds, chosen = argv[0], 300, []
    args = iter(argv[1:])
    for a in args:
        if a == "--seconds":
            seconds = int(next(args))
        else:
            chosen.append(a.upper())
    exe = os.path.join(WIN, "obj", "coldwinter.exe")
    profile = os.path.join(WIN, "vu-programs")
    missed = [level for level in (chosen or LEVELS) if not record(level, iso, seconds, profile, exe)]
    print("not reached:", missed or "none", flush=True)
    return 1 if missed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
