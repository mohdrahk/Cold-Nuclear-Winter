"""Name functions that print their own name.

Libraries built with assertions or warnings in release builds (MathEngine
Karma, the PS2 SDK, a few RenderWare and game files) start their messages
with the function name: "MdtBodyCopy: NOT YET IMPLEMENTED.",
"sceGsExecStoreImage: GS does not terminate". If every function that
references messages starting with one identifier is the same function, that
function gets the name.

Kept out on purpose:
  - prefixes that are module tags or log levels (libpad:, TTY:, ERROR:);
  - identifiers without a lower/upper case mix (AP_CHARGE::TRUE, CTF_INIT);
  - an identifier that two different functions print (a caller reporting a
    callee failure, or two copies of the same helper), which is ambiguous.
"""

import csv
import re
from collections import defaultdict

LEAD = re.compile(
    r"^\s*(?:EE\s+|IOP\s+)?([A-Za-z_][A-Za-z0-9_]*(?:::~?[A-Za-z_][A-Za-z0-9_]*)*)\s*(?:\(\s*\))?\s*:(?:\s|$)")
CALLFORM = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\(\)\s")

STOP = {"Error", "Warning", "ERROR", "WARNING", "Template", "ActionType", "Reading",
        "Karma", "MemBefore", "MemAfter", "BlendInformation", "Template", "Info",
        "Assert", "Assertion", "Note", "Debug", "Usage", "Unknown"}


API_PREFIX = re.compile(r"^(_?sce[A-Z]|Mdt[A-Z]|Mcd[A-Z]|Me[A-Z][a-z]|Mst[A-Z]|Kea|Rw[A-Z]|Rp[A-Z]|"
                        r"Rt[A-Z]|Rwa[A-Z]|_rw[A-Z]|_rp[A-Z]|Bink[A-Z]|RAD)")


def plausible(ident, rest):
    """An API-style prefix, or a CamelCase name with at least two humps that
    starts a real sentence (not a "Label: value" print)."""
    last = ident.split("::")[-1]
    if len(last) < 6 or ident in STOP or last in STOP or last.isupper():
        return False
    if API_PREFIX.match(last):
        return True
    humps = len(re.findall(r"[A-Z][a-z0-9]+", last))
    words = re.findall(r"[A-Za-z]{2,}", rest)
    return humps >= 2 and len(words) >= 3 and ("::" in ident or "_" not in last)


def load_strings(path):
    out = {}
    with open(path) as f:
        for row in csv.DictReader(f):
            a = int(row["address"], 16)
            if a < 0x00100000 or not row["block"].startswith("."):
                continue
            out[a] = row["value"]
    return out


def add_self_named(reg, funcs, strings, addr_idx):
    by_ident = defaultdict(set)
    sample = {}
    for a, value in strings.items():
        m = LEAD.match(value) or CALLFORM.match(value)
        if not m:
            continue
        ident = m.group(1)
        if not plausible(ident, value[m.end():]):
            continue
        users = addr_idx.get(a, set())
        for u in users:
            by_ident[ident].add(u)
            sample.setdefault((ident, u), value)
    n = 0
    taken = defaultdict(set)
    for ident, users in by_ident.items():
        taken[ident] |= users
    for ident, users in sorted(by_ident.items()):
        if len(users) != 1:
            continue
        (u,) = users
        if u not in funcs:
            continue
        msg = sample[(ident, u)].replace("\\n", " ").strip()
        if len(msg) > 60:
            msg = msg[:57] + "..."
        if reg.add(u, ident, "function", "string", "medium", evidence=f'prints "{msg}"'):
            n += 1
    return n
