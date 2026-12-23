#!/usr/bin/env python3
"""Writes the C for tests/c/test_vfpu_aot.c: VFPU words, and for each the C that port/setup/vfpu_aot.py makes.

vfpu_aot_cases.py REPO OUT.c [COUNT]

Every form vfpu_aot.py translates, at every size and with random registers, then random words from the whole
VFPU opcode space (most of those go to the interpreter). The test runs each word both ways and compares.
"""
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(sys.argv[1]) / "port/setup"))
import vfpu_aot  # noqa: E402

out = Path(sys.argv[2])
count = int(sys.argv[3]) if len(sys.argv) > 3 else 6000
rng = random.Random(20261223)


def sz(w, n):  # the size bits: 1..4 lanes
    n -= 1
    return (w & ~((1 << 7) | (1 << 15))) | ((n & 1) << 7) | (((n >> 1) & 1) << 15)


def r7():
    return rng.randrange(128)


def word(top, rest):
    return (top << 26) | (rest & 0x3FFFFFF)


forms = []
for n in range(1, 5):
    for _ in range(40):
        vd, vs, vt = r7(), r7(), r7()
        three = (vt << 16) | (vs << 8) | vd
        for top, s in ((24, 0), (24, 1), (24, 7), (25, 0), (25, 1), (25, 2), (27, 0), (27, 2), (27, 3)):
            forms.append(sz(word(top, (s << 23) | three | (rng.randrange(16) if top == 27 and s == 0 else 0)), n))
        for t in (0, 1, 2, 3, 4, 5, 6, 7, 16, 17, 18, 19, 20, 21, 22, 23, 24, 26, 28):
            forms.append(sz(word(52, (0 << 21) | (t << 16) | (vs << 8) | vd), n))
        forms.append(sz(word(52, (20 << 21) | (rng.randrange(32) << 16) | (vs << 8) | vd), n))  # vi2f
        forms.append(sz(word(52, (21 << 21) | (rng.randrange(16) << 16) | (vs << 8) | vd), n))  # vcmov
        forms.append(sz(word(52, (2 << 21) | (4 << 16) | (vs << 8) | vd), n))  # vocp (interpreter)
        for s in (0, 1, 2, 3):
            forms.append(sz(word(60, (s << 21) | three), n))  # vmmul
        for s in range(4, 16):
            forms.append(sz(word(60, (s << 21) | three), n))  # vtfm / vhtfm
        for s in (20, 21, 22, 23):
            forms.append(sz(word(60, (s << 21) | three), n))  # vcrsp / vqmul
        for k in (0, 3, 6, 7):
            forms.append(sz(word(60, (28 << 21) | (k << 16) | (vs << 8) | vd), n))
for _ in range(200):
    rs, rt, imm = rng.randrange(32), rng.randrange(32), rng.randrange(256)
    forms.append(word(18, (3 << 21) | (rt << 16) | imm))
    forms.append(word(18, (7 << 21) | (rt << 16) | imm))
    off = rng.randrange(-2048, 2048) * 4
    forms.append(word(50, (rs << 21) | (rng.randrange(32) << 16) | (off & 0xFFFC) | rng.randrange(4)))
    forms.append(word(58, (rs << 21) | (rng.randrange(32) << 16) | (off & 0xFFFC) | rng.randrange(4)))
    forms.append(word(54, (rs << 21) | (rng.randrange(32) << 16) | (off & 0xFFFC) | rng.randrange(4)))
    forms.append(word(62, (rs << 21) | (rng.randrange(32) << 16) | (off & 0xFFFC) | rng.randrange(4)))
    forms.append(word(55, (rng.randrange(8) << 23) | rng.randrange(1 << 23)))  # prefixes, viim, vfim
    forms.append(word(63, rng.randrange(1 << 26)))
    forms.append(0xFFFF0000 | rng.randrange(1 << 16))
while len(forms) < count:
    w = word(rng.choice(sorted(vfpu_aot.TOPS)), rng.randrange(1 << 26))
    if not (w >> 26 == 18 and (w >> 21) & 0x1F == 8):  # bvf/bvt: branches, emitted by emitc
        forms.append(w)

lines = ["/* written by vfpu_aot_cases.py */", "#include \"psp_rt.h\"", vfpu_aot.DEFINES]
for k, w in enumerate(forms):
    pc = 0x08900000 + 4 * k
    lines.append(f"static void aot_{k}(RtCtx *c) {{ {vfpu_aot.emit(w, pc)} }}")
lines.append("typedef struct { uint32_t word, pc; void (*fn)(RtCtx *); } AotCase;")
lines.append("static const AotCase aot_cases[] = {")
lines += [f"  {{0x{w:08X}u, 0x{0x08900000 + 4 * k:08X}u, aot_{k}}}," for k, w in enumerate(forms)]
lines.append("};")
lines.append(f"static const int aot_count = {len(forms)};")
out.write_text("\n".join(lines) + "\n")
print(f"{len(forms)} VFPU words")
