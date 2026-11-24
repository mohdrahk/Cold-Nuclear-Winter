"""Where the main ELF uses the 60 symbols it imports from netgame.rel.

netgame.rel is never shipped with the port. In the original game the SN DLL
loader patches the 129 relocation sites when netgame.rel is loaded; until
then each R_MIPS_26 site is "jal 0x0" and each HI16/LO16 pair builds address
0. So the question for Phase 2 is whether a single-player (offline) path can
reach one of those sites.

How netgame.rel gets loaded (main ELF code, read from the decompiler):
  - FUN_001091c0 boots a level. When the level name has "_" as its second
    character and starts with M, N, m or n (multiplayer maps such as
    M_CH1, M_FHQ1, and the N_ levels), it calls FUN_003aec90, which reads
    cdrom0:\\MODULES\\NETGAME.REL (retrying sceOpen forever if it is
    missing), calls snDllLoaded and then the import
    NetGame::skyinternalCreateNetworkGame. Any other level name takes the
    other branch, which calls FUN_003af018 to unload it again.
  - The network adapter check (FUN_003ae900, NetGame::s_detected_NIC) only
    decides whether a power-off thread is started; it does not gate loading.

Each site's guard below was read from the Ghidra decompilation of its
function (tools/ghidra/DecompileFunctions.java). The table is curated, not
computed; the code here joins it with the relocation list.
"""

import bisect
import csv

# function entry -> (guard kind, guard)
GUARDS = {
    0x001099c8: ("level-name", "only in the branch for level names starting with M or m, which "
                               "FUN_001091c0 boots after loading netgame.rel"),
    0x00142e90: ("null-check", "ControlObjective::sm_active_objectives != 0"),
    0x00145048: ("netgame-object", "wrapper taking a ControlObjective; ControlObjective objects "
                                   "only come from the imported constructor"),
    0x00145068: ("netgame-object", "uses the objective at this+0x5c or the ControlObjective list, "
                                   "empty without netgame.rel"),
    0x00145650: ("null-check", "*(this+0x5c) != 0 (the objective)"),
    0x0017bdb8: ("null-check", "NetGame::g_Host != 0"),
    0x0017bfa0: ("null-check", "NetGame::g_Host != 0"),
    0x0017c258: ("netgame-class", "AIMPBot virtual method (vtable 0x0069be38), multiplayer bot; "
                                  "no check of NetGame::g_Host"),
    0x0017c2b0: ("netgame-class", "AIMPBot virtual method (vtable 0x0069be38), multiplayer bot; "
                                  "no check of NetGame::g_Host"),
    0x0017c3e8: ("null-check", "MultiplayerHost::sm_the_host != 0 and NetGame::g_Host != 0"),
    0x001ebef8: ("flag-check", "EngineResources+0x158 != 0, a flag only the AIMPBot constructor "
                               "sets"),
    0x001ebfe0: ("flag-check", "EngineResources+0x158 != 0, a flag only the AIMPBot constructor "
                               "sets"),
    0x002cec30: ("netgame-ui", "one case of a HUD text switch that prints a multiplayer faction "
                               "name from NetGame::s_fac_name; no direct check"),
    0x002ef638: ("netgame-ui", "virtual method (vtable slot at 0x006d8c54) of an online server "
                               "list screen; calls the GameSpy imports first thing, no check"),
    0x003049e0: ("null-check", "NetGame::gp_StateMachine != 0"),
    0x00325e78: ("null-check", "MultiplayerHost::sm_the_host != 0"),
    0x00327098: ("caller-guarded", "only called by FUN_003280a8 inside MultiplayerHost::sm_the_host != 0"),
    0x003280a8: ("null-check", "MultiplayerHost::sm_the_host != 0"),
    0x003ae3f8: ("netgame-factory", "RWS MakeNew of a netgame class; the constructor is the import"),
    0x003ae458: ("netgame-factory", "RWS MakeNew of a netgame class; the constructor is the import"),
    0x003ae4b8: ("netgame-factory", "RWS MakeNew of a netgame class; the constructor is the import"),
    0x003ae518: ("netgame-factory", "RWS MakeNew of a netgame class; the constructor is the import"),
    0x003ae5a0: ("netgame-factory", "RWS MakeNew of a netgame class; the constructor is the import"),
    0x003ae600: ("netgame-factory", "RWS MakeNew of a netgame class; the constructor is the import"),
    0x003ae660: ("netgame-factory", "RWS MakeNew of a netgame class; the constructor is the import"),
    0x003ae6c0: ("netgame-factory", "RWS MakeNew of a netgame class; the constructor is the import"),
    0x003ae720: ("netgame-factory", "RWS MakeNew of a netgame class; the constructor is the import"),
    0x003ae780: ("null-check", "NetGame::gp_StateMachine != 0 (power-off thread)"),
    0x003ae988: ("level-name", "builds the NetGame state machine; only called by FUN_003aec90 "
                               "after snDllLoaded"),
    0x003aec90: ("level-name", "loads netgame.rel and calls into it; only on M_ and N_ level boot"),
    0x003af018: ("null-check", "NetGame::gp_StateMachine != 0"),
    0x003af0d8: ("netgame-callback", "cwGetHostByName, an SNR2 export that netgame.rel calls; "
                                     "no caller in the main ELF"),
    0x0057ce30: ("netgame-object", "method of NetGame::Factory_DynamicPickup (vtable 0x00706e8c), "
                                   "created only by FUN_003aec90"),
    0x0057cec0: ("netgame-object", "NetGame::DynamicPickup constructor (imported vtable), only "
                                   "called by FUN_003aec90"),
}


def run(ctx, relocs_path, out_path=None):
    funcs, reg = ctx.funcs, ctx.reg
    starts = sorted(funcs)
    extra = sorted(GUARDS)

    def owner(site):
        i = bisect.bisect_right(starts, site) - 1
        if i >= 0 and funcs[starts[i]].entry <= site < funcs[starts[i]].end:
            return starts[i]
        # a function Ghidra had no body for yet (factory MakeNew)
        j = bisect.bisect_right(extra, site) - 1
        if j >= 0 and site - extra[j] < 0x100:
            return extra[j]
        return None

    rows = []
    with open(relocs_path) as f:
        for r in csv.DictReader(f):
            site = int(r["site"], 16)
            fn = owner(site)
            kind, why = GUARDS.get(fn, ("unclassified", ""))
            name = reg.name_of(fn) if fn is not None else ""
            rows.append([r["site"], r["reloc"], r["symbol"], f"0x{fn:08x}" if fn else "",
                         name or "", kind, why])
    if out_path:
        with open(out_path, "w", newline="") as f:
            w = csv.writer(f, lineterminator="\n")
            w.writerow(["site", "reloc", "import", "function", "function_name", "guard_kind", "guard"])
            w.writerows(rows)
    kinds = {}
    for row in rows:
        kinds[row[5]] = kinds.get(row[5], 0) + 1
    funcs_seen = {row[3] for row in rows}
    return [f"{len(rows)} relocation sites in {len(funcs_seen)} functions", f"by guard kind: {kinds}"]
