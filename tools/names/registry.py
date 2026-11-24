"""Name registry shared by the Phase 2 namers.

Every namer proposes names with a source and a confidence. The registry keeps
one name per address: a proposal from a higher priority source replaces a
lower one, an equal priority proposal with a different name is recorded as a
conflict and dropped. Conflicts are written to the report so they can be
looked at by hand.

Output columns (docs/data/retail_names.csv):
  address     0x-prefixed virtual address
  name        C name, or Class::member for C++ (namespaces with ::)
  kind        function, data, vtable or label
  source      where the name comes from (see SOURCES)
  confidence  high, medium or low
  component   which part of the program the address belongs to
  mangled     the GCC 2.x mangled name when one is known
  evidence    short note on why
"""

import csv
import re

# Priority order: earlier wins.
SOURCES = [
    "snr2",        # decoded .sndata export table (exact names from the linker)
    "elf",         # the ELF header (entry point)
    "sce-sig",     # PS2Recomp SCE symbol DB, masked-byte SHA-1 match
    "rwsdk",       # RW Graphics 3.5 PS2 SDK library masked-byte match
    "syscall",     # libkernl syscall stub, named by syscall number
    "rw-plugin",   # RenderWare plugin attach/registration by plugin ID
    "rw-chunk",    # RenderWare stream function by chunk ID
    "rw-api",      # RenderWare function identified from its behaviour and callers
    "string",      # the function prints its own name in a message
    "rws-factory", # RenderWare Studio class factory registration string
    "vtable",      # vtable slot inherited from a named base slot
    "ctor",        # stores a known vtable, so constructor or destructor
    "callgraph",   # deduced from a named caller or callee
    "rw-module",   # RenderWare source file known, function itself not named
]
PRIORITY = {s: i for i, s in enumerate(SOURCES)}



class Entry:
    __slots__ = ("address", "name", "kind", "source", "confidence", "component",
                 "mangled", "evidence")

    def __init__(self, address, name, kind, source, confidence, component, mangled, evidence):
        self.address = address
        self.name = name
        self.kind = kind
        self.source = source
        self.confidence = confidence
        self.component = component
        self.mangled = mangled
        self.evidence = evidence


class Registry:
    def __init__(self):
        self.entries = {}
        self.conflicts = []
        self.rejected = []

    def get(self, address):
        return self.entries.get(address)

    def name_of(self, address):
        e = self.entries.get(address)
        return e.name if e else None

    def add(self, address, name, kind, source, confidence="medium", component="",
            mangled="", evidence=""):
        if source not in PRIORITY:
            raise ValueError("unknown source " + source)
        name = name.strip()
        if not name or "," in name or " " in name.replace("operator ", "operator_"):
            self.rejected.append((address, name, source, "bad name"))
            return False
        new = Entry(address, name, kind, source, confidence, component, mangled, evidence)
        old = self.entries.get(address)
        if old is None:
            self.entries[address] = new
            return True
        if old.name == name:
            # Same name from another source: keep the higher priority one,
            # but fill in what it lacks.
            if PRIORITY[source] < PRIORITY[old.source]:
                new.mangled = new.mangled or old.mangled
                new.component = new.component or old.component
                self.entries[address] = new
            else:
                old.mangled = old.mangled or mangled
                old.component = old.component or component
            return True
        if PRIORITY[source] < PRIORITY[old.source]:
            self.conflicts.append((address, old.name, old.source, name, source, "replaced"))
            new.component = new.component or old.component
            self.entries[address] = new
            return True
        if PRIORITY[source] == PRIORITY[old.source]:
            self.conflicts.append((address, old.name, old.source, name, source, "kept first"))
        return False

    def names(self):
        """Map name -> list of addresses (to spot duplicates)."""
        out = {}
        for e in self.entries.values():
            out.setdefault(e.name, []).append(e.address)
        return out

    def write(self, path):
        with open(path, "w", newline="") as f:
            w = csv.writer(f, lineterminator="\n")
            w.writerow(["address", "name", "kind", "source", "confidence", "component",
                        "mangled", "evidence"])
            for a in sorted(self.entries):
                e = self.entries[a]
                w.writerow([f"0x{a:08x}", e.name, e.kind, e.source, e.confidence,
                            e.component, e.mangled, e.evidence])
