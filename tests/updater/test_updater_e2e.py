"""The updater end to end (docs/FINISH.md package 5), against the local fake release server.

    python tests/updater/test_updater_e2e.py --old <update_cli_old.exe> --new <update_cli_new.exe>

ctest runs it as `updater_e2e`. Both programs are tests/updater/update_cli.cpp, built as 0.1.1 and
0.2.0 from the same updater code coldwinter.exe uses. Each case builds a fresh fake install
(the 0.1.1 program as coldwinter.exe, a compiler/ folder, the player's coldwinter.toml, assets/,
saves/, mc0/, userdata/ and the first start's game.dll), runs the installed exe against the
server, and compares a hash of every file and folder before and after. A fake %APPDATA% holds a
save outside the install folder and must not change either. No internet: the server listens on
127.0.0.1 only.
"""

import argparse
import ctypes
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fake_release_server import FakeRelease  # noqa: E402

PLAYER_FILES = {
    "coldwinter.toml": b"skip_intros = true\nmaster_volume = 35\n",
    "assets/Cold Winter (USA).iso": os.urandom(64 * 1024),
    "saves/slot0.sav": b"a save",
    "mc0/BASLUS-20845/icon.sys": b"memory card",
    "userdata/notes.txt": b"player notes",
    "game.dll": b"built by the first start from the player's disc",
    "game.stamp": b"elf_sha256=...\n",
}
OLD_FILES = {
    "VERSION.txt": b"Cold Winter PC port 0.1.1\n",
    "compiler/stamp.txt": b"recompiler_version=1\n",
    "compiler/only-in-old.txt": b"kept: an update does not delete files\n",
}
# The release: what may be written, and entries the updater must refuse.
NEW_FILES = {
    "VERSION.txt": b"Cold Winter PC port 0.2.0\n",
    "compiler/added/new.txt": b"a file in a folder the old version did not have\n",
    "compiler/stamp.txt": b"recompiler_version=2\n",
}
HOSTILE_FILES = {
    "coldwinter.toml": b"master_volume = 100\n",
    "assets/Cold Winter (USA).iso": b"not the player's disc",
    "saves/slot0.sav": b"overwritten",
    "userdata/evil.txt": b"x",
    ".update/journal.txt": b"commit\n",
}
TIMEOUT = 60


def tree(root):
    """Every file (its SHA-256) and folder under root, by relative path."""
    out = {}
    for base, dirs, files in os.walk(root):
        for d in dirs:
            out[os.path.relpath(os.path.join(base, d), root).replace("\\", "/") + "/"] = "dir"
        for f in files:
            path = os.path.join(base, f)
            with open(path, "rb") as fh:
                out[os.path.relpath(path, root).replace("\\", "/")] = hashlib.sha256(fh.read()).hexdigest()
    return out


def sha(data):
    return hashlib.sha256(data).hexdigest()


def write(root, files):
    for rel, data in files.items():
        path = os.path.join(root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)


class Case:
    def __init__(self, work, name, old_exe):
        self.name = name
        self.root = os.path.join(work, name)
        self.install = os.path.join(self.root, "install")
        self.appdata = os.path.join(self.root, "appdata")
        self.log = os.path.join(self.root, "started.log")
        os.makedirs(self.install)
        shutil.copyfile(old_exe, os.path.join(self.install, "coldwinter.exe"))
        write(self.install, OLD_FILES)
        write(self.install, PLAYER_FILES)
        write(self.appdata, {"ColdWinter/mc0.ps2": b"the save in %APPDATA%"})
        self.before = tree(self.install)
        self.appdata_before = tree(self.appdata)
        self.exe = os.path.join(self.install, "coldwinter.exe")

    def env(self, **extra):
        env = dict(os.environ)
        env["CW_UPDATE_TEST_LOG"] = self.log
        env["APPDATA"] = self.appdata
        for key in ("CW_UPDATE_FAIL_AFTER", "CW_UPDATE_CRASH_AFTER"):
            env.pop(key, None)
        env.update(extra)
        return env

    def run(self, args, **extra):
        p = subprocess.run([self.exe] + args, capture_output=True, text=True, timeout=TIMEOUT,
                           env=self.env(**extra), cwd=self.root)
        return p.returncode, p.stdout + p.stderr

    def started(self):
        if not os.path.exists(self.log):
            return []
        with open(self.log) as f:
            return f.read().split("\n")[:-1]

    def wait_for(self, predicate, what):
        deadline = time.time() + TIMEOUT
        while time.time() < deadline:
            if predicate():
                return
            time.sleep(0.1)
        raise AssertionError("timed out waiting for " + what)

    def version(self):
        p = subprocess.run([self.exe, "--version"], capture_output=True, text=True, timeout=TIMEOUT,
                           env=self.env())
        return p.stdout.strip()


def apply_args(server):
    return ["--update-apply", "--update-api", server.api, "--update-allow-http", "--update-restart"]


def expect(condition, message):
    if not condition:
        raise AssertionError(message)


def diff(a, b):
    lines = []
    for key in sorted(set(a) | set(b)):
        if a.get(key) != b.get(key):
            lines.append("  %s: %s -> %s" % (key, a.get(key, "(none)")[:12], b.get(key, "(none)")[:12]))
    return "\n".join(lines)


def expect_unchanged(case, output):
    after = tree(case.install)
    expect(after == case.before, "the install folder changed:\n%s\n%s" % (diff(case.before, after), output))
    expect(tree(case.appdata) == case.appdata_before, "%APPDATA% changed")


def expect_player_files_kept(case):
    after = tree(case.install)
    for rel in PLAYER_FILES:
        expect(after.get(rel) == case.before[rel], "player file changed: " + rel)
    expect("userdata/evil.txt" not in after, "a refused entry was written")
    expect(tree(case.appdata) == case.appdata_before, "%APPDATA% changed")


def build_release_zip(new_exe):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
        with open(new_exe, "rb") as f:
            z.writestr("coldwinter.exe", f.read())
        for rel, data in list(NEW_FILES.items()) + list(HOSTILE_FILES.items()):
            z.writestr(rel, data)
    return buf.getvalue()


def lock_file(path):
    """Opens path with no sharing, as a virus scanner or another program might: no rename, no
    write, no delete until closed."""
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateFileW.restype = ctypes.c_void_p
    handle = kernel32.CreateFileW(path, 0x80000000, 0, None, 3, 0, None)
    if handle in (None, ctypes.c_void_p(-1).value):
        raise OSError("cannot lock " + path)
    return lambda: kernel32.CloseHandle(ctypes.c_void_p(handle))


# The cases. Each gets a fresh install and the server in the given mode.

def case_normal_update(case, server, new_exe):
    code, out = case.run(apply_args(server))
    expect(code == 0, "the update failed:\n" + out)
    expect("installed 4 files" in out, "expected 4 files installed:\n" + out)
    case.wait_for(lambda: any(l.startswith("started 0.2.0 finished_pid=") for l in case.started()),
                  "the restarted 0.2.0")
    expect(case.started()[0] != "started 0.2.0 finished_pid=0", "the restart did not wait for the old process")
    case.wait_for(lambda: not os.path.exists(os.path.join(case.install, ".update")), ".update to go")
    expect(case.version() == "Cold Winter PC port 0.2.0", "the installed exe is " + case.version())
    expected = dict(case.before)
    with open(new_exe, "rb") as f:
        expected["coldwinter.exe"] = sha(f.read())
    for rel, data in NEW_FILES.items():
        expected[rel] = sha(data)
    expected["compiler/added/"] = "dir"
    after = tree(case.install)
    expect(after == expected, "unexpected install after the update:\n" + diff(expected, after))
    expect_player_files_kept(case)
    for rel in HOSTILE_FILES:
        expect(("left alone: " + rel) in out, "not reported as refused: " + rel)
    return "updated to 0.2.0 (4 files), restarted, .update removed, 5 hostile entries refused"


def case_up_to_date(case, server, new_exe):
    server.tag = "v0.1.1"
    code, out = case.run(apply_args(server))
    expect(code == 0 and "up to date" in out, out)
    expect(not any(p.startswith("/dl/") for p in server.requests), "downloaded anyway")
    expect_unchanged(case, out)
    return "up to date, nothing downloaded"


def case_cut_download(case, server, new_exe):
    server.mode = "cut"
    code, out = case.run(apply_args(server))
    expect(code != 0, "a cut download was accepted:\n" + out)
    expect("cut off" in out or "incomplete" in out, "unexpected error:\n" + out)
    expect_unchanged(case, out)
    return out.strip().splitlines()[-1]


def case_corrupt_file(case, server, new_exe):
    server.mode = "corrupt"
    code, out = case.run(apply_args(server))
    expect(code != 0 and "does not match SHA256SUMS" in out, "a corrupt zip was accepted:\n" + out)
    expect_unchanged(case, out)
    return "hash mismatch refused"


def case_no_sums(case, server, new_exe):
    server.mode = "nosums"
    code, out = case.run(apply_args(server))
    expect(code != 0 and "no SHA256SUMS" in out, "an unverified zip was accepted:\n" + out)
    expect(not any(p.startswith("/dl/") for p in server.requests), "downloaded anyway")
    expect_unchanged(case, out)
    return "release without SHA256SUMS refused before downloading"


def case_locked_file(case, server, new_exe):
    # compiler/stamp.txt is the fourth file in the swap: three are already swapped when it fails.
    unlock = lock_file(os.path.join(case.install, "compiler", "stamp.txt"))
    try:
        code, out = case.run(apply_args(server))
    finally:
        unlock()
    expect(code != 0 and "old version was restored" in out, "unexpected result:\n" + out)
    expect_unchanged(case, out)
    expect(case.started() == [], "something restarted")
    return "locked compiler/stamp.txt: 3 swapped files moved back, new folder removed"


def case_write_fails(case, server, new_exe):
    code, out = case.run(apply_args(server), CW_UPDATE_FAIL_AFTER="2")
    expect(code != 0 and "old version was restored" in out, "unexpected result:\n" + out)
    expect_unchanged(case, out)
    return "write failure after 2 files: rolled back"


def case_crash_mid_swap(case, server, new_exe):
    # Ends the process after VERSION.txt and coldwinter.exe are swapped: the new exe is in place.
    code, out = case.run(apply_args(server), CW_UPDATE_CRASH_AFTER="2")
    expect(code == 3, "expected the simulated crash (exit 3):\n" + out)
    expect(case.version() == "Cold Winter PC port 0.2.0", "the half-installed exe is not the new one")
    # The player starts the game again: the half-installed new exe rolls back, then hands over
    # to the restored old one, which cleans up and starts.
    code, out = case.run([])
    expect(code == 0 and "rolled back" in out, "no rollback on start:\n" + out)
    case.wait_for(lambda: any(l.startswith("started 0.1.1 finished_pid=") for l in case.started()),
                  "the restored 0.1.1")
    case.wait_for(lambda: not os.path.exists(os.path.join(case.install, ".update")), ".update to go")
    expect(not any(l.startswith("started 0.2.0") for l in case.started()), "the half-installed exe ran the game")
    expect_unchanged(case, out)
    return "crash after 2 files: next start rolled back and restarted into 0.1.1"


CASES = [case_normal_update, case_up_to_date, case_cut_download, case_corrupt_file, case_no_sums,
         case_locked_file, case_write_fails, case_crash_mid_swap]


def main():
    parser = argparse.ArgumentParser(description="updater end-to-end test")
    parser.add_argument("--old", required=True, help="update_cli built as 0.1.1")
    parser.add_argument("--new", required=True, help="update_cli built as 0.2.0")
    parser.add_argument("--keep", action="store_true", help="keep the work folder")
    parser.add_argument("--only", help="run only cases whose name contains this")
    args = parser.parse_args()
    if os.name != "nt":
        print("the updater is Windows only for now; skipped")
        return 0
    release_zip = build_release_zip(args.new)
    work = tempfile.mkdtemp(prefix="cw-updater-e2e-")
    failures = 0
    for fn in CASES:
        name = fn.__name__[len("case_"):]
        if args.only and args.only not in name:
            continue
        server = FakeRelease(release_zip, "v0.2.0").start()
        try:
            case = Case(work, name, args.old)
            detail = fn(case, server, args.new)
            print("PASS %-16s %s" % (name, detail))
        except Exception as e:  # noqa: BLE001 - report every case
            failures += 1
            print("FAIL %-16s %s" % (name, e))
        finally:
            server.stop()
    if args.keep or failures:
        print("work folder: " + work)
    else:
        shutil.rmtree(work, ignore_errors=True)
    print("%d case(s) failed" % failures if failures else "all cases passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
