#!/usr/bin/env python3
"""First-start build on Linux, called by the host as compiler/first_start.sh.

    first_start.py ELF NETGAME_FOLDER RELEASE_DIR

Links netgame.rel into the ELF, runs the bundled recompiler, compiles the generated C++ with the
system clang++ in unity batches of 64, and links libcoldwinter_game.so beside the host. The
runtime symbols stay undefined in the library: the host exports them and the loader resolves
them. Needs python3 (the netgame linker) and clang++/LLD in PATH.
"""
import concurrent.futures
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
BATCH = 64


def main(argv):
    if len(argv) != 3:
        print("usage: first_start.py ELF NETGAME_FOLDER RELEASE_DIR", file=sys.stderr)
        return 2
    elf, disc, release = (os.path.abspath(p) for p in argv)
    root = HERE  # compiler/
    work = os.path.join(os.environ.get("TMPDIR", "/tmp"), "coldwinter-firststart")
    shutil.rmtree(work, ignore_errors=True)
    gen = os.path.join(work, "recomp")
    objects = os.path.join(work, "obj")
    os.makedirs(gen)
    os.makedirs(objects)
    start = time.time()

    def stage(message):
        print(f"[{time.time() - start:6.1f} s] {message}", flush=True)

    subprocess.run([sys.executable, "-I", os.path.join(root, "tools/netgame/link_netgame.py"),
                    elf, "--disc", disc, "--base", "0x00800000", "-o", os.path.join(work, "linked.elf")],
                   check=True)
    stage("netgame linked")

    with open(os.path.join(root, "config/coldwinter.toml"), encoding="utf-8") as f:
        config = f.read().splitlines()
    lines = []
    for line in config:
        if line.startswith("input = "):
            line = f'input = "{os.path.join(work, "linked.elf")}"'
        elif line.startswith("output = "):
            line = f'output = "{gen}"'
        lines.append(line)
    config_path = os.path.join(work, "coldwinter.toml")
    with open(config_path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    subprocess.run([os.path.join(root, "ps2_recomp"), config_path], cwd=root, check=True)
    stage("recompiled")

    generated = [os.path.join(gen, name) for name in os.listdir(gen)
                 if name.endswith(".cpp") and name != "register_functions.cpp"]
    generated.sort(key=lambda path: -os.path.getsize(path))
    huge, rest = generated[0], generated[1:]
    unity = []
    for i in range(0, len(rest), BATCH):
        path = os.path.join(work, f"unity_{len(unity):04d}.cxx")
        with open(path, "w", encoding="utf-8") as f:
            for source in rest[i:i + BATCH]:
                f.write(f'#include "{source}"\n')
        unity.append(path)
    stage(f"{len(unity)} unity batches")

    includes = [f"-I{gen}"] + [f"-I{os.path.join(root, p)}" for p in (
        "include/ps2xRuntime/include", "include/ps2xIOP/include",
        "include/ps2xRuntime/src/lib", "include/ps2xRuntime/src/lib/Kernel")]
    base = ["clang++", "-std=c++20", "-fPIC", "-pthread", "-w", "-march=x86-64-v2"] + includes
    jobs = ((os.cpu_count() or 4) + 1) // 2  # the host likely runs on the same machine
    tasks = [(path, os.path.join(objects, os.path.basename(path) + ".o"), "-O2") for path in unity]
    tasks.append((os.path.join(gen, "register_functions.cpp"),
                  os.path.join(objects, "register_functions.o"), "-O0"))
    tasks.append((huge, os.path.join(objects, "huge.o"), "-O1"))
    for stub in sorted(os.listdir(os.path.join(root, "src/game"))):
        if stub.endswith(".cpp"):
            tasks.append((os.path.join(root, "src/game", stub),
                          os.path.join(objects, stub + ".o"), "-O2"))

    def compile_one(task):
        source, obj, opt = task
        subprocess.run(base + [opt, "-c", source, "-o", obj], check=True)
        return obj

    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        compiled = list(pool.map(compile_one, tasks))
    stage("compiled")

    library = os.path.join(release, "libcoldwinter_game.so")
    subprocess.run(["clang++", "-shared", "-pthread", "-o", library] + compiled, check=True)
    stage(f"linked {library}")
    # The runtime must load the linked image, not the retail ELF: the netgame code and data
    # live at and above 0x800000. The host looks for game.elf beside the executable.
    shutil.copyfile(os.path.join(work, "linked.elf"), os.path.join(release, "game.elf"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
