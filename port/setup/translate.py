#!/usr/bin/env python3
"""Translates the player's own decrypted EBOOT into C, for the first launch on the handheld.

The same translation as the upstream recomp.py --all (which it imports), in one pass, on all CPU cores,
without the test selections and reports. The functions listed in --hot go to hot_NN.c (compiled with
full optimisation), the rest to cold_NN.c (compiled with tcc).

translate.py --elf EBOOT.BIN --ghidra X.recomp.json --nids nids.tsv --hot hot.txt --recomp DIR --out DIR [--progress FILE]
             [--executables executables.txt]

A European release (UCES00842, UCES01401, UCES01473) has another program than the US one the function map in --ghidra
was exported from: its functions and jump tables are then found from the program itself, as upstream's recomp.py
does for them since v1.6.0 (auto_analyze), and its coroutine switch by its code (detect_co_switch). --auto-analyze
does that for any program, for tests.

A runtime hook in KNOWN_ONLY (one that writes the game's memory where it expects a given object) goes into the
translation only for a program whose SHA-256 is listed for this game in --executables; any other program of the
same game is translated without it, as the game's own code. The SHA-256 and which hooks went in are written to
OUT/executable.txt.
"""
import argparse
import gc
import hashlib
import json
import os
import sys
from pathlib import Path

ap = argparse.ArgumentParser()
for a in ("elf", "ghidra", "nids", "hot", "recomp", "out"):
    ap.add_argument("--" + a, required=True)
ap.add_argument("--progress")
ap.add_argument("--executables")
ap.add_argument("--game-id", choices=("UCUS98653", "UCES00842", "UCUS98737", "UCES01401", "UCES01473"), default="UCUS98653")
ap.add_argument("--vfpu-interp", action="store_true", help="every VFPU instruction through the runtime's interpreter, as upstream")
ap.add_argument("--auto-analyze", action="store_true", help="find the functions from the program, without --ghidra's map")
ap.add_argument("--base", default="0x08804000")
ap.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
args = ap.parse_args()
sys.path.insert(0, args.recomp)
sys.path.insert(1, str(Path(__file__).resolve().parent))  # analyze.py, from this package
import emitc  # noqa: E402
from allegrex import BRANCH, CALL, JALR, JR, JUMP, TRAP, decode  # noqa: E402
from analyze import auto_analyze, detect_co_switch  # noqa: E402  (next to this file)
import vfpu_aot  # noqa: E402  (next to this file)
from emitc import FuncInfo, Program, emit_function  # noqa: E402
from pspelf import PspModule  # noqa: E402

gc.disable()  # nothing here is garbage until the end
HOT_FILES, COLD_FILES = 16, 32

# an instruction's C depends on its word alone, but for the ones that name their address (VFPU, traps)
_simple, _cache = emitc.simple, {}


def simple(i):
    if i.op == "vfpu" and VFPU_AOT:  # written out as C here, instead of upstream's call to the interpreter
        return vfpu_aot.emit(i.word, i.pc)
    s = _cache.get(i.word)
    if s is None:
        s = _simple(i)
        if f"{i.pc:08X}" not in s:
            _cache[i.word] = s
    return s


emitc.simple = simple
VFPU_AOT = not args.vfpu_interp

base = int(args.base, 16)
out = Path(args.out)
out.mkdir(parents=True, exist_ok=True)
elf_bytes = Path(args.elf).read_bytes()
elf_sha256 = hashlib.sha256(elf_bytes).hexdigest()
mod = PspModule.parse(elf_bytes)
del elf_bytes
mod.load(base)
g = json.loads(Path(args.ghidra).read_text(encoding="utf-8"))
delta = base - int(g["image_base"], 16)
text = mod.section(".text")
t_lo, t_hi = base + text.addr, base + text.addr + text.size
# the map fits only the program it was exported from (the US one): another program's functions come from itself
auto = args.auto_analyze or text.size != int(g["text"][1], 16) - int(g["text"][0], 16) + 1
if auto and args.game_id.startswith("UCUS") and not args.auto_analyze:
    sys.exit("This game's program is not the one this port was made for.")
nids = {}
for line in Path(args.nids).read_text(encoding="utf-8").splitlines():
    f = line.split("\t")
    if len(f) >= 2:
        nids[int(f[0], 16)] = f[1]
stubs = {i.stub: (i.nid, i.library, nids.get(i.nid, f"{i.library}_{i.nid:08X}")) for i in mod.imports()}
if auto:
    print(f"translate: {args.game_id}: finding the functions from the program itself, without the function map", flush=True)
    entries, jumptables = auto_analyze(mod)
    # ranges: entry -> name and its (first, last) instruction addresses; the control-flow walk in build() adds the rest
    ranges = {e: {"name": f"FUN_{e - base:08x}", "ranges": [(e, e)]} for e in entries}
    print(f"translate: {len(ranges)} functions and {len(jumptables)} jump tables found", flush=True)
else:
    jumptables = {int(j["at"], 16) + delta: [int(t, 16) + delta for t in j["targets"]] for j in g["jumptables"]}
    ranges = {int(f["addr"], 16) + delta: {"name": f["name"], "ranges": [(int(lo, 16) + delta, int(hi, 16) + delta) for lo, hi in f["ranges"]]}
              for f in g["functions"]}
rt_cfg = json.loads((Path(args.recomp) / "runtime_funcs.json").read_text(encoding="utf-8"))
game_id = args.game_id
if game_id in rt_cfg:
    runtime_funcs = {int(a, 16): call for a, call in rt_cfg[game_id].items()}
else:
    # a release runtime_funcs.json doesn't list: the game's coroutine switch, found by its code, is the runtime's
    co = detect_co_switch(mod)
    if co is None:
        sys.exit(f"{game_id}: the game's coroutine switch was not found in its program")
    co_pc, swap_slot, cur_slot = co
    runtime_funcs = {co_pc: f"rt_co_switch(c, 0x{swap_slot:08X}u, 0x{cur_slot:08X}u)"}
    print(f"translate: {game_id}: coroutine switch at 0x{co_pc:08X} (slots 0x{swap_slot:08X}, 0x{cur_slot:08X})", flush=True)
# hooks that read and write the game's objects at fixed places: only for a program they were checked against
KNOWN_ONLY = ("rt_gos_advance_controller(",)


def known_executables(path):
    """GAME_ID -> the SHA-256 digests listed for it (lines "GAME_ID SHA256 description", # comments)."""
    known = {}
    if not path:
        return known
    for n, line in enumerate(Path(path).read_text(encoding="utf-8").splitlines(), 1):
        f = line.split("#", 1)[0].split()
        if not f:
            continue
        if len(f) < 2 or len(f[1]) != 64 or any(ch not in "0123456789abcdef" for ch in f[1]):
            sys.exit(f"{path}:{n}: expected GAME_ID and a SHA-256 in lowercase hex")
        known.setdefault(f[0], set()).add(f[1])
    return known


known = elf_sha256 in known_executables(args.executables).get(game_id, set())
left_out = sorted(a for a, call in runtime_funcs.items() if not known and call.startswith(KNOWN_ONLY))
for a in left_out:
    print(f"translate: this {game_id} program ({elf_sha256}) is not one the hook at 0x{a:08X} was checked against: "
          f"translating the game's own function instead of {runtime_funcs[a]}", file=sys.stderr)
    del runtime_funcs[a]
(out / "executable.txt").write_text(
    f"{game_id} {elf_sha256} {'known' if known else 'unknown'}\n"
    + "".join(f"hook 0x{a:08X} {call}\n" for a, call in sorted(runtime_funcs.items()))
    + "".join(f"left-out 0x{a:08X}\n" for a in left_out), encoding="utf-8")
missing_hooks = runtime_funcs.keys() - ranges.keys()
if missing_hooks:
    sys.exit("Missing runtime hook addresses: " + ", ".join(f"0x{a:08X}" for a in sorted(missing_hooks)))
prog = Program(mod.u32, {e: None for e in ranges}, jumptables, stubs, set(ranges))


def build(e):
    """The function's instructions: the exported ranges, completed by following its control flow."""
    f = ranges[e]
    addrs = set()
    for lo, hi in f["ranges"]:
        addrs.update(range(lo, hi + 1, 4))
    insns = {pc: decode(mod.u32(pc), pc) for pc in sorted(addrs)}
    body, work, seen = set(addrs), [e], set()
    while work:
        pc = work.pop()
        if pc in seen or not (t_lo <= pc < t_hi) or (pc != e and pc in ranges):
            continue
        seen.add(pc)
        i = insns.get(pc) or decode(mod.u32(pc), pc)
        if i.op == "invalid":
            continue
        body.add(pc)
        if i.has_delay_slot:
            body.add(pc + 4)
            if i.flow == BRANCH:
                work += [i.target, pc + 8]
            elif i.flow == JUMP:
                work.append(i.target)
            elif i.flow in (CALL, JALR):
                work.append(pc + 8)
            elif i.flow == JR and i.rs != 31:
                work += jumptables.get(pc, [])
        elif i.flow != TRAP:
            work.append(pc + 4)
    for pc in body - addrs:
        insns[pc] = decode(mod.u32(pc), pc)
    fi = FuncInfo(entry=e, name=f["name"], addrs=sorted(body))
    fi.insns = insns
    for i in insns.values():
        fi.has_vfpu |= i.is_vfpu
        fi.has_jalr |= i.flow == JALR
        fi.has_indirect_jr |= i.flow == JR and i.rs != 31
    return fi


def emit(e):
    if e in runtime_funcs:
        return f"void f_{e:08X}(RtCtx *c) {{ {runtime_funcs[e]}; }}\n"
    return emit_function(build(e), prog)


def put(name, s):
    tmp = out / (name + ".tmp")
    tmp.write_text(s, encoding="utf-8")
    tmp.replace(out / name)


_order = sorted(ranges)
_next = {e: (_order[k + 1] if k + 1 < len(_order) else t_hi) for k, e in enumerate(_order)}


def size(e):
    """for sharing the work out: the exported ranges, or for found functions the way to the next one (at most 64 KB)"""
    if auto:
        return min(_next[e] - e, 0x10000)
    return sum(hi - lo for lo, hi in ranges[e]["ranges"])


def share(entries, n):
    """n files of about the same size"""
    files, total = [[] for _ in range(n)], [0] * n
    for e in sorted(entries, key=lambda e: (-size(e), e)):
        k = total.index(min(total))
        files[k].append(e)
        total[k] += size(e) + 16
    return [sorted(f) for f in files]


hot = {int(x.split()[0].removeprefix("f_"), 16) for x in Path(args.hot).read_text().splitlines() if x.strip()} & set(ranges)
jobs = [(f"hot_{k:02d}.c", f) for k, f in enumerate(share(hot, HOT_FILES))]
jobs += [(f"cold_{k:02d}.c", f) for k, f in enumerate(share(set(ranges) - hot, COLD_FILES))]
jobs.sort(key=lambda j: -sum(map(size, j[1])))

put("funcs.h", "#pragma once\n#include \"psp_rt.h\"\n" + vfpu_aot.DEFINES + "".join(f"void f_{e:08X}(RtCtx *c);\n" for e in sorted(ranges))
    + "".join(f"void f_{s:08X}(RtCtx *c);\n" for s in sorted(stubs)))
put("stubs.c", "#include \"funcs.h\"\n\n" + "".join(
    f"void f_{s:08X}(RtCtx *c) {{ rt_hle(c, 0x{nid:08X}u, \"{lib}\", \"{name}\"); }}\n" for s, (nid, lib, name) in sorted(stubs.items())))
table = sorted([(e, f"f_{e:08X}") for e in ranges] + [(s, f"f_{s:08X}") for s in stubs])
put("table.c", "#include \"funcs.h\"\n\nconst RtFuncEntry rt_funcs[] = {\n" + "".join(f"  {{0x{a:08X}u, {n}}},\n" for a, n in table)
    + f"}};\nconst size_t rt_funcs_count = {len(table)};\n")
mi = mod.module_info()
put("module_info.c", "#include \"psp_rt.h\"\n"
    f"const char *const RT_GAME_ID = \"{game_id}\";\nconst char *const RT_MODULE_NAME = \"{mi['name']}\";\n"
    f"const uint32_t RT_IMAGE_BASE = 0x{base:08X}u;\nconst uint32_t RT_IMAGE_SIZE = 0x{len(mod.image):X}u;\n"
    f"const uint32_t RT_ENTRY = 0x{mod.entry_addr:08X}u;\nconst uint32_t RT_GP = 0x{mi['gp']:08X}u;\n")
(out / "image.bin").write_bytes(bytes(mod.image))

# the files go to the workers through a pipe, one byte each; every finished one moves the progress on
r, w = os.pipe()
os.write(w, bytes(range(len(jobs))))
os.close(w)
pids = []
for _ in range(max(1, args.jobs)):
    pid = os.fork()
    if pid == 0:
        try:
            while b := os.read(r, 1):
                name, entries = jobs[b[0]]
                put(name, "/* Generated from the player's own game: personal use only, do not distribute. */\n#include \"funcs.h\"\n\n"
                    + "\n".join(emit(e) for e in entries))
                if args.progress:
                    with open(args.progress, "a") as p:
                        p.write(f"{name}\n")
        except BaseException as ex:  # noqa: BLE001
            print(f"translate: {ex!r}", file=sys.stderr, flush=True)
            os._exit(1)
        os._exit(0)
    pids.append(pid)
os.close(r)
failed = [p for p in pids if os.waitpid(p, 0)[1]]
if failed or any(not (out / n).exists() for n, _ in jobs):
    sys.exit("translating the game failed")
print(f"{len(ranges)} functions, {len(hot)} of them fully optimised, {len(jobs)} files")
