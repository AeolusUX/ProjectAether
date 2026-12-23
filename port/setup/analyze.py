"""Functions, jump tables and the coroutine switch of a program without a function map (a European release).

From upstream gow-psp-recomp's recomp/recomp.py (auto_analyze and detect_co_switch, PR #48 by MaksVolkov7863 and
its fixes, v1.6.0), GPL-3.0-or-later. Upstream checked it on the US Chains of Olympus: built this way, the game is
identical to the one built from the Ghidra export (34 of 34 frames). It has not been run on a European disc.
Here auto_analyze returns the function entries alone; translate.py's control-flow walk finds their bodies.
"""
import bisect

from allegrex import BRANCH, CALL, JR, decode


def auto_analyze(mod):
    """(set of function entry addresses, {jr address: sorted targets}) from the loaded module's own code"""
    base = mod.base
    text = mod.section(".text")
    t_lo, t_hi = base + text.addr, base + text.addr + text.size
    rodata = mod.section(".rodata")
    r_lo, r_hi = base + rodata.addr, base + rodata.addr + rodata.size
    hilo_by_lo = {lo: val for _hi, lo, val in mod.hilo_values}
    rodata_refs = sorted(set(val for _hi, _lo, val in mod.hilo_values if r_lo <= val < r_hi))
    jumptables = {}
    jt_rodata_addrs = set()
    # a jr through a register whose table address was built with lui/addiu just before it: the table's entries
    # are the relocated words in .rodata from there, up to the next address the code builds or the sltiu bound
    for pc in range(t_lo, t_hi, 4):
        ins = decode(mod.u32(pc), pc)
        if ins.flow == JR and ins.rs != 31:
            tbl = next((hilo_by_lo[pc - off] for off in range(4, 32, 4)
                        if pc - off in hilo_by_lo and r_lo <= hilo_by_lo[pc - off] < r_hi), None)
            if not tbl:
                continue
            n_bound = None
            for off in range(4, 64, 4):
                bi = decode(mod.u32(pc - off), pc - off)
                prev = decode(mod.u32(pc - off - 4), pc - off - 4)
                if prev.flow == BRANCH and prev.likely:
                    continue
                if bi.op in ("sltiu", "slti") and 0 < bi.uimm < 2048:
                    n_bound = bi.uimm
                    break
            idx = bisect.bisect_right(rodata_refs, tbl)
            next_ref = rodata_refs[idx] if idx < len(rodata_refs) else r_hi
            pts, addr = [], tbl
            while addr < min(next_ref, r_hi):
                val = mod.addr32_values.get(addr, 0)
                if not (t_lo <= val < t_hi) or (val & 3):
                    break
                pts.append(val)
                jt_rodata_addrs.add(addr)
                addr += 4
                if n_bound and len(pts) >= n_bound:
                    break
            if pts:
                jumptables[pc] = sorted(set(pts))
    # entries: the program's entry, every call and linked branch target, and every code address the program
    # builds or relocates (callbacks, vtables), but for the jump tables' own entries
    entries = {mod.entry_addr}
    for pc in range(t_lo, t_hi, 4):
        ins = decode(mod.u32(pc), pc)
        if ins.flow == CALL and t_lo <= ins.target < t_hi:
            entries.add(ins.target)
        elif ins.flow == BRANCH and ins.link and t_lo <= ins.target < t_hi:
            entries.add(ins.target)
    for _hi_a, _lo_a, val in mod.hilo_values:
        if t_lo <= val < t_hi and not (val & 3):
            entries.add(val)
    for a, val in mod.addr32_values.items():
        if a not in jt_rodata_addrs and t_lo <= val < t_hi and not (val & 3):
            entries.add(val)
    return entries, jumptables


def detect_co_switch(mod):
    """(address, swap slot, current slot) of the game's coroutine switch, found by its prologue, or None.
    In the US programs this finds the addresses runtime_funcs.json lists for them (checked upstream)."""
    base = mod.base
    text = mod.section(".text")
    t_lo, t_hi = base + text.addr, base + text.addr + text.size
    for pc in range(t_lo, t_hi - 0x70, 4):
        if mod.u32(pc) == 0x27BDFFA0 and mod.u32(pc + 4) == 0xAFA40000 and mod.u32(pc + 8) == 0xAFBF0004:
            i_lui = decode(mod.u32(pc + 0x68), pc + 0x68)
            i_lw = decode(mod.u32(pc + 0x6C), pc + 0x6C)
            if i_lui.op == "lui" and i_lw.op == "lw":
                swap_slot = ((i_lui.uimm << 16) + i_lw.imm) & 0xFFFFFFFF
                return pc, swap_slot, (swap_slot + 8) & 0xFFFFFFFF
    return None
