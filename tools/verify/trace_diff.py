#!/usr/bin/env python3
"""Where two deterministic runs part (docs/NATIVE_PORT.md, V2).

    python -I tools/verify/trace_diff.py A.bin B.bin [CONTEXT]

A and B are BDR_TRACE_DISPATCH=<from>,<to>,<path> traces of two `coldwinter --deterministic`
runs (format in ps2xRuntime/include/runtime/dispatch_trace.h). Prints the record count of each,
the first record where they differ and CONTEXT records (default 20) before it, side by side.
Exit code 0 when the traces are equal over their common length, 1 otherwise.
"""
import struct
import sys

KINDS = ["interrupt", "alarm", "gs-callback", "rpc-callback", "syscall-override", "exit-handler", "hle-call"]
ACCESS = {1: "io-write", 2: "io-read", 3: "iop-write", 4: "sif-cmd"}


def read(path):
    with open(path, "rb") as f:
        data = f.read()
    return [struct.unpack_from("<QQ", data, i) for i in range(0, len(data) - 15, 16)]


def describe(record):
    cycle, word = record
    top = word >> 32
    if top == 0xFFFFFFFE:
        kind = (word >> 24) & 0xFF
        name = KINDS[kind] if kind < len(KINDS) else f"kind{kind}"
        return f"{cycle} queue {name} a0={(word >> 16) & 0xFF} pc=..{word & 0xFFFF:04x}"
    if word >> 56 == 0xFD:
        access = ACCESS.get((word >> 48) & 0xFF, "?")
        return f"{cycle} {access} {(word >> 24) & 0xFFFFFF:06x}={word & 0xFFFFFF:06x}"
    thread = top - (1 << 32) if top >= 0x80000000 else top
    return f"{cycle} T{thread} {word & 0xFFFFFFFF:06x}"


def main():
    if len(sys.argv) not in (3, 4):
        print(__doc__)
        return 2
    a, b = read(sys.argv[1]), read(sys.argv[2])
    context = int(sys.argv[3]) if len(sys.argv) == 4 else 20
    n = min(len(a), len(b))
    first = next((i for i in range(n) if a[i] != b[i]), None)
    print(f"records: A {len(a)}, B {len(b)}")
    if first is None:
        print(f"equal over the first {n} records")
        return 0
    print(f"first difference at record {first}")
    for i in range(max(0, first - context), min(n, first + 10)):
        mark = "" if a[i] == b[i] else "  <<"
        print(f"{i:9d}  {describe(a[i]):48s} | {describe(b[i])}{mark}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
