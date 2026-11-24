"""Namers for the SNR2 table, the PS2 SDK, libgcc and the C library."""

import csv
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "snr2"))
from decode_snr2 import split_gcc2  # noqa: E402

TEXT_START, TEXT_END = 0x00100000, 0x005820d0

# Interrupt-context ("i") variants are called with the negated slot number.
# Checked against the SNR2 names of iSignalSema, iPollSema, iReferSemaStatus
# and iReleaseWaitThread. Slots not listed here are left unnamed.
NEGATIVE_SYSCALLS = {
    0x1a: "_iEnableIntc", 0x1b: "_iDisableIntc", 0x1c: "_iEnableDmac", 0x1d: "_iDisableDmac",
    0x1e: "iSetAlarm", 0x1f: "iReleaseAlarm",
    0x26: "iTerminateThread", 0x2a: "iChangeThreadPriority", 0x2c: "iRotateThreadReadyQueue",
    0x2e: "iReleaseWaitThread", 0x31: "iReferThreadStatus", 0x34: "iWakeupThread",
    0x36: "iCancelWakeupThread", 0x38: "iSuspendThread", 0x3a: "iResumeThread",
    0x43: "iSignalSema", 0x46: "iPollSema", 0x48: "iReferSemaStatus",
    0x5c: "iEnableIntcHandler", 0x5d: "iDisableIntcHandler",
    0x5e: "iEnableDmacHandler", 0x5f: "iDisableDmacHandler",
    0x70: "iGsGetIMR", 0x71: "iGsPutIMR",
    0x76: "isceSifDmaStat", 0x77: "isceSifSetDma", 0x78: "isceSifSetDChain",
}


def display_name(cls, member, mangled):
    member = member or mangled
    member = member.replace("operator ", "operator_")
    return f"{cls}::{member}" if cls else member


def demangle(mangled):
    cls, member, kind = split_gcc2(mangled)
    return display_name(cls, member, mangled), kind


def add_snr2(reg, path):
    n = 0
    with open(path) as f:
        for row in csv.DictReader(f):
            if row["type"] == "import":
                continue
            a = int(row["address"], 16)
            data_kind = row["kind"] in ("static data", "vtable") or row["type"] == "absolute"
            kind = "function" if TEXT_START <= a < TEXT_END and not data_kind else "data"
            name = display_name(row["class"], row["member"], row["mangled"])
            reg.add(a, name, kind, "snr2", "high", mangled=row["mangled"],
                    evidence=f"SNR2 {row['type']} symbol #{row['index']}")
            n += 1
    return n


def add_sce(reg, path):
    """Unique hits only; a GLOBAL name that hits at several addresses is a
    structural match, not an identity."""
    n = 0
    with open(path) as f:
        for row in csv.DictReader(f):
            if row["status"] != "unique":
                continue
            if row["scope"] != "LOCAL" and row["hits"] != "1":
                continue
            a = int(row["address"], 16)
            name, _ = demangle(row["name"])
            mangled = row["name"] if name != row["name"] else ""
            v30 = any(s.startswith("3.0") for s in row["sdk"].split())
            reg.add(a, name, "function", "sce-sig", "high" if v30 else "medium",
                    component=row["library"], mangled=mangled,
                    evidence=f"{row['library']} {row['size']} bytes, SDK {row['sdk'].split()[-1] if row['sdk'] else '?'}"
                             + ("" if v30 else ", no 3.0 sample"))
            n += 1
    return n


def load_syscall_table(xml_path):
    """syscall number -> names, in table order (two SDK wrappers can share
    a number, for example AddIntcHandler and AddIntcHandler2 are both 0x10)."""
    text = open(xml_path).read()
    table = {}
    for data, label in re.findall(r'<data>([^<]*)</data>\s*<funcstart label="([^"]+)"', text):
        b = [int(t, 16) for t in data.split()]
        table.setdefault(b[0] | (b[1] << 8), []).append(label)
    return table


def add_syscalls(reg, elf, funcs, xml_path):
    """addiu v1, zero, N; syscall; jr ra; nop at a function start."""
    table = load_syscall_table(xml_path)
    stubs = []
    for entry in sorted(funcs):
        w = [elf.u32(entry + 4 * i) for i in range(3)]
        if None in w or (w[0] >> 16) != 0x2403 or w[1] != 0x0000000c or w[2] != 0x03e00008:
            continue
        num = w[0] & 0xffff
        stubs.append((entry, num - 0x10000 if num & 0x8000 else num))
    per_num = {}
    for _, num in stubs:
        per_num[num] = per_num.get(num, 0) + 1
    n = 0
    seen = {}
    for entry, num in stubs:
        conf, note = "high", ""
        if num >= 0:
            names = table.get(num, [])
            if not names:
                continue
            k = seen.get(num, 0)
            seen[num] = k + 1
            # stubs sharing a number are defined in table order
            name = names[min(k, len(names) - 1)]
            if len(names) > per_num[num]:
                conf = "medium"
                note = f"; the SDK has {' and '.join(names)} on this number, only one is linked"
        else:
            name = NEGATIVE_SYSCALLS.get(-num)
            if not name:
                continue
        shown = f"{num:#x}" if num >= 0 else f"-{-num:#x}"
        reg.add(entry, name, "function", "syscall", conf, component="libkernl",
                evidence=f"syscall stub, v1 = {shown}{note}")
        n += 1
    return n


IMPURE_PTR = 0x006921fc  # _impure_ptr (SNR2)

# newlib wrapper -> how to find the reentrant worker it calls
#   ("only", name): the wrapper calls one function
#   ("middle", name): lock, worker, unlock (Sony's thread-safe allocator wrappers)
NEWLIB_WORKERS = {
    "malloc": ("middle", "_malloc_r"), "free": ("middle", "_free_r"),
    "realloc": ("middle", "_realloc_r"), "calloc": ("middle", "_calloc_r"),
    "memalign": ("middle", "_memalign_r"),
    "fopen": ("only", "_fopen_r"), "getenv": ("only", "_getenv_r"),
    "strtol": ("only", "_strtol_r"), "strtok": ("only", "strtok_r"),
}


def add_newlib_workers(reg, funcs):
    """Name the newlib workers behind SNR2-named libc wrappers. Each wrapper
    must load _impure_ptr (the reentrancy struct it passes on)."""
    n = 0
    by_name = {e.name: e.address for e in reg.entries.values() if e.source == "snr2"}
    for wrapper, (how, worker) in NEWLIB_WORKERS.items():
        a = by_name.get(wrapper)
        f = funcs.get(a)
        if f is None or not any(x == IMPURE_PTR for _, x in f.addrs):
            continue
        callees = [t for _, t, _ in f.calls if t is not None]
        if how == "only" and len(set(callees)) == 1:
            target = callees[0]
        elif how == "middle" and len(callees) == 3 and len(set(callees)) == 3:
            target = callees[1]
        else:
            continue
        if reg.add(target, worker, "function", "callgraph", "medium", component="libc",
                   evidence=f"the reentrant worker {wrapper} calls with _impure_ptr"):
            n += 1
    # strcasecmp and strncasecmp call one helper for every character
    helpers = set()
    for wrapper in ("strcasecmp", "strncasecmp"):
        f = funcs.get(by_name.get(wrapper))
        if f is not None:
            helpers |= {t for _, t, _ in f.calls if t is not None}
    if len(helpers) == 1:
        t = helpers.pop()
        if t in funcs and funcs[t].size <= 64 and reg.add(
                t, "tolower", "function", "callgraph", "medium", component="libc",
                evidence="the only function strcasecmp and strncasecmp call, once per character"):
            n += 1
    # the allocator lock pair around every worker call
    pairs = set()
    for wrapper in ("malloc", "free", "realloc", "calloc", "memalign"):
        f = funcs.get(by_name.get(wrapper))
        if f is not None:
            c = [t for _, t, _ in f.calls if t is not None]
            if len(c) == 3:
                pairs.add((c[0], c[2]))
    if len(pairs) == 1:
        lock, unlock = pairs.pop()
        for t, nm in ((lock, "__malloc_lock"), (unlock, "__malloc_unlock")):
            if reg.add(t, nm, "function", "callgraph", "low", component="libc",
                       evidence="descriptive: called before and after the allocator worker by "
                                "malloc, free, realloc, calloc and memalign"):
                n += 1
    return n
