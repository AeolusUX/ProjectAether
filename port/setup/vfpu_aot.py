"""VFPU instructions as C, written once when the game is translated.

Upstream's emitter turns every VFPU instruction into a call to the runtime's interpreter,
rt_vfpu(c, word, pc), which decodes the word again each time it runs. This module writes the
common instructions out as straight C instead, with their register numbers worked out here.

Each translation is exact only while no prefix is pending (S and T are the identity 0xE4 and D is
0): then the interpreter's prefix steps (apply_st, apply_d, retain_invalid, the write mask, eat)
change nothing, and the C below does the same arithmetic in the same order as rt_vfpu.c. A
pending prefix is checked at run time, and the instruction then goes to rt_vfpu as before.
Instructions not handled here (transcendentals, conversions, vmin/vmax, ...) always go to rt_vfpu.

emit(word, pc) returns the C statement for one VFPU word, as upstream's emitc.simple does.
RTV_NOPFX, which the statements use, is defined in funcs.h by translate.py (DEFINES below).
"""
from __future__ import annotations

import struct

DEFINES = ("#define RTV_NOPFX(c) ((c)->vctrl[0] == 0xE4u && (c)->vctrl[1] == 0xE4u && (c)->vctrl[2] == 0u)\n"
           "static inline uint32_t rtv_f2u_(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }\n")

ONE = 0x3F800000  # 1.0f
TOPS = {18, 24, 25, 27, 50, 52, 53, 54, 55, 58, 60, 61, 62, 63}  # allegrex.py VFPU_OPCODES


def vlen(op: int) -> int:
    return (((op >> 7) & 1) | ((op >> 14) & 2)) + 1


def vidx(reg: int, n: int, i: int) -> int:
    """rt_vfpu.c vidx: physical index of element i of an n-element vector register"""
    mtx, col = (reg >> 2) & 7, reg & 3
    if n == 1:
        return mtx * 16 + col * 4 + ((reg >> 5) & 3)
    row = (reg >> 6) & 1 if n == 3 else (reg >> 5) & 2
    if (reg >> 5) & 1:
        return mtx * 16 + col + ((row + i) & 3) * 4
    return mtx * 16 + col * 4 + ((row + i) & 3)


def midx(reg: int, side: int, j: int, i: int) -> int:
    """rt_vfpu.c midx: physical index of element i of vector j of a side x side matrix register"""
    mtx, col, tr = (reg >> 2) & 7, reg & 3, (reg >> 5) & 1
    if side == 1:
        tr, row = 0, (reg >> 5) & 3
    else:
        row = (reg >> 6) & 1 if side == 3 else (reg >> 5) & 2
    if tr:
        return mtx * 16 + ((row + i) & 3) * 4 + ((col + j) & 3)
    return mtx * 16 + ((col + j) & 3) * 4 + ((row + i) & 3)


def VD(op): return op & 0x7F
def VS(op): return (op >> 8) & 0x7F
def VT(op): return (op >> 16) & 0x7F


def R(n: int) -> str:
    return "0u" if n == 0 else f"c->r[{n}]"


def fallback(op: int, pc: int) -> str:
    return f"rt_vfpu(c, 0x{op:08X}u, 0x{pc:08X}u);"


def guarded(body: str, op: int, pc: int) -> str:
    return f"if (RTV_NOPFX(c)) {{ {body} }} else {fallback(op, pc)}"


def fread(name: str, idx: list[int]) -> str:
    return "".join(f"float {name}{k} = c->v[{x}].f; " for k, x in enumerate(idx))


def fwrite(idx: list[int], exprs: list[str]) -> str:
    """all results into temporaries first: a destination may overlap a source"""
    tmp = "".join(f"float d{k} = {e}; " for k, e in enumerate(exprs))
    return tmp + "".join(f"c->v[{x}].f = d{k}; " for k, x in enumerate(idx))


def iwrite(idx: list[int], exprs: list[str]) -> str:
    tmp = "".join(f"uint32_t d{k} = {e}; " for k, e in enumerate(exprs))
    return tmp + "".join(f"c->v[{x}].i = d{k}; " for k, x in enumerate(idx))


def vec(reg: int, n: int) -> list[int]:
    return [vidx(reg, n, i) for i in range(n)]


def half_to_float_bits(h: int) -> int:
    """rt_vfpu.c half_to_float, as bits"""
    sign, exp, frac = (h >> 15) & 1, (h >> 10) & 0x1F, h & 0x3FF
    if exp == 0x1F:
        return (sign << 31) | (255 << 23) | frac
    if exp == 0 and frac == 0:
        return sign << 31
    e = exp
    if e == 0:
        while True:
            frac <<= 1
            e -= 1
            if frac & 0x400:
                break
        frac &= 0x3FF
    return ((sign << 31) | ((e + 112) << 23) | (frac << 13)) & 0xFFFFFFFF


def f32_bits(x: float) -> int:
    return struct.unpack("<I", struct.pack("<f", x))[0]


def sum_expr(terms: list[str]) -> str:
    """float acc = 0.0f; acc += t for each t, in order (as the interpreter's loops)"""
    return "".join(f" acc = acc + {t};" for t in terms)


def addr(op: int) -> str:
    return f"{R((op >> 21) & 0x1F)} + 0x{(op & 0xFFFC) - (0x10000 if op & 0x8000 else 0) & 0xFFFFFFFF:X}u"


def emit(op: int, pc: int) -> str:
    top = op >> 26
    n = vlen(op)

    if top == 18:  # COP2 moves: no prefix involved
        rs, rt, imm = (op >> 21) & 0x1F, (op >> 16) & 0x1F, op & 0xFF
        if rs == 3:  # mfv / mfvc
            if rt == 0:
                return ""
            if imm < 128:
                return f"c->r[{rt}] = c->v[{vidx(imm, 1, 0)}].i;"
            if imm < 144:
                return f"c->r[{rt}] = c->vctrl[{imm - 128}];"
        elif rs == 7:  # mtv / mtvc
            if imm < 128:
                return f"c->v[{vidx(imm, 1, 0)}].i = {R(rt)};"
            mask = [0xFFFFF, 0xFFFFF, 0xFFF, 0x3F, 0xFFFFFFFF, 0, 0, 0] + [0x3FFFFFFF] * 8
            if imm < 144:
                m = mask[imm - 128]
                return f"c->vctrl[{imm - 128}] = {R(rt)} & 0x{m:X}u;" if m else ""
        return fallback(op, pc)

    if top == 50:  # lv.s
        vt = ((op >> 16) & 0x1F) | ((op & 3) << 5)
        return f"c->v[{vidx(vt, 1, 0)}].i = rt_r32({addr(op)});"
    if top == 58:  # sv.s
        vt = ((op >> 16) & 0x1F) | ((op & 3) << 5)
        return f"rt_w32({addr(op)}, c->v[{vidx(vt, 1, 0)}].i);"
    if top == 54:  # lv.q: the D prefix's write mask applies
        vt = ((op >> 16) & 0x1F) | ((op & 1) << 5)
        d = vec(vt, 4)
        body = f"uint32_t a_ = {addr(op)}; " + iwrite(d, [f"rt_r32(a_ + {4 * i}u)" for i in range(4)])
        return f"if ((c->vctrl[2] & 0xF00u) == 0u) {{ {body}}} else {fallback(op, pc)}"
    if top == 62:  # sv.q
        vt = ((op >> 16) & 0x1F) | ((op & 1) << 5)
        s = vec(vt, 4)
        return f"{{ uint32_t a_ = {addr(op)}; " + "".join(f"rt_w32(a_ + {4 * i}u, c->v[{x}].i); " for i, x in enumerate(s)) + "}"

    if top == 55:
        s = (op >> 23) & 7
        if s <= 5:  # vpfxs / vpfxt / vpfxd
            which = (op >> 24) & 3
            data = op & 0x000FFFFF
            if which == 2:
                data &= 0xFFF
            return f"c->vctrl[{which}] = 0x{data:X}u;"
        bits = f32_bits(float(struct.unpack("<h", struct.pack("<H", op & 0xFFFF))[0])) if s == 6 else half_to_float_bits(op & 0xFFFF)
        return guarded(f"c->v[{vidx(VT(op), 1, 0)}].i = 0x{bits:08X}u;", op, pc)  # viim / vfim

    if top == 63:  # vflush / vnop / vsync: only 0xFFFFxxxx keeps the prefixes
        if (op & 0xFFFF0000) == 0xFFFF0000:
            return ""
        return "c->vctrl[0] = 0xE4u; c->vctrl[1] = 0xE4u; c->vctrl[2] = 0u;"

    if top in (24, 25):
        s = (op >> 23) & 7
        kind = {(24, 0): "+", (24, 1): "-", (24, 7): "/", (25, 0): "*"}.get((top, s))
        if kind:  # vadd vsub vdiv vmul
            si, ti, di = vec(VS(op), n), vec(VT(op), n), vec(VD(op), n)
            return guarded(fread("s", si) + fread("t", ti) + fwrite(di, [f"s{i} {kind} t{i}" for i in range(n)]), op, pc)
        if top == 25 and s == 1:  # vdot: four lanes, the missing ones zero
            si, ti = vec(VS(op), n), vec(VT(op), n)
            terms = [f"s{i} * t{i}" if i < n else "0.0f * 0.0f" for i in range(4)]
            return guarded(fread("s", si) + fread("t", ti) + "float acc = 0.0f;" + sum_expr(terms)
                           + f" c->v[{vidx(VD(op), 1, 0)}].f = acc;", op, pc)
        if top == 25 and s == 2:  # vscl: every lane times one T element
            si, di = vec(VS(op), n), vec(VD(op), n)
            return guarded(fread("s", si) + f"float k = c->v[{vidx(VT(op), 1, 0)}].f; "
                           + fwrite(di, [f"s{i} * k" for i in range(n)]), op, pc)
        return fallback(op, pc)

    if top == 27 and (op >> 23) & 7 == 0:  # vcmp, the plain comparisons
        cond = op & 0xF
        cmp = {0: None, 1: "==", 2: "<", 3: "<=", 4: None, 5: "!=", 6: ">=", 7: ">", 8: "== 0.0f", 12: "!= 0.0f"}
        if cond not in cmp:
            return fallback(op, pc)
        si, ti = vec(VS(op), n), vec(VT(op), n)
        if cond in (0, 4):
            rs = ["0" if cond == 0 else "1"] * n
        elif cond in (8, 12):
            rs = [f"(s{i} {cmp[cond]})" for i in range(n)]
        else:
            rs = [f"(s{i} {cmp[cond]} t{i})" for i in range(n)]
        affected = 0x30 | ((1 << n) - 1)
        body = (fread("s", si) + (fread("t", ti) if cond not in (0, 4, 8, 12) else "")
                + "".join(f"uint32_t r{i} = (uint32_t){e}; " for i, e in enumerate(rs))
                + "uint32_t cc = " + " | ".join(f"(r{i} << {i})" for i in range(n))
                + "; uint32_t any = " + " | ".join(f"r{i}" for i in range(n))
                + "; uint32_t all = " + " & ".join(f"r{i}" for i in range(n))
                + f"; c->vctrl[3] = (c->vctrl[3] & ~0x{affected:X}u) | ((cc | (any << 4) | (all << 5)) & 0x{affected:X}u);")
        return guarded(body, op, pc)

    if top == 52:
        sub, t = (op >> 21) & 0x1F, (op >> 16) & 0x1F
        si, di = vec(VS(op), n), vec(VD(op), n)
        if sub == 0:
            if t == 3:  # vidt
                vd = VD(op)
                offmask = 3 if n in (3, 4) else 1
                off = vd & offmask
                return guarded(iwrite(di, [f"0x{ONE if off == (i & offmask) else 0:X}u" for i in range(n)]), op, pc)
            if t in (6, 7):  # vzero / vone
                return guarded(iwrite(di, [f"0x{ONE if t == 7 else 0:X}u"] * n), op, pc)
            if t in (0, 1, 2):  # vmov / vabs / vneg: bits
                f = {0: "{}", 1: "{} & 0x7FFFFFFFu", 2: "{} ^ 0x80000000u"}[t]
                tmp = "".join(f"uint32_t s{i} = c->v[{x}].i; " for i, x in enumerate(si))
                return guarded(tmp + iwrite(di, [f.format(f"s{i}") for i in range(n)]), op, pc)
            if t in (4, 5):  # vsat0 / vsat1: a NaN is kept as it is
                lo = "0.0f" if t == 4 else "-1.0f"
                tmp = "".join(f"float s{i} = c->v[{x}].f; uint32_t b{i} = c->v[{x}].i; " for i, x in enumerate(si))
                if t == 4:
                    ex = [f"(s{i} != s{i}) ? b{i} : rtv_f2u_(s{i} <= 0 ? 0.0f : (s{i} > 1.0f ? 1.0f : s{i}))" for i in range(n)]
                else:
                    ex = [f"(s{i} != s{i}) ? b{i} : rtv_f2u_(s{i} < {lo} ? {lo} : (s{i} > 1.0f ? 1.0f : s{i}))" for i in range(n)]
                return guarded(tmp + iwrite(di, ex), op, pc)
            unary = {16: "1.0f / {}", 17: "1.0f / sqrtf({})", 22: "fabsf(sqrtf({}))", 24: "-(1.0f / {})"}
            if t in unary:
                return guarded(fread("s", si) + fwrite(di, [unary[t].format(f"s{i}") for i in range(n)]), op, pc)
            return fallback(op, pc)
        if sub == 20:  # vi2f
            imm = (op >> 16) & 0x1F
            tmp = "".join(f"int32_t s{i} = (int32_t)c->v[{x}].i; " for i, x in enumerate(si))
            return guarded(tmp + f"float m = 1.0f / (float)(1u << {imm}); "
                           + fwrite(di, [f"(float)s{i} * m" for i in range(n)]), op, pc)
        if sub == 21:  # vcmov
            tf, imm3 = (op >> 19) & 1, (op >> 16) & 7
            if imm3 == 7:
                return fallback(op, pc)
            tmp = "".join(f"uint32_t s{i} = c->v[{x}].i; " for i, x in enumerate(si))
            want = 0 if tf else 1
            if imm3 < 6:
                body = tmp + f"if (((c->vctrl[3] >> {imm3}) & 1u) == {want}u) {{ " + iwrite(di, [f"s{i}" for i in range(n)]) + "}"
            else:
                body = tmp + "".join(f"if (((c->vctrl[3] >> {i}) & 1u) == {want}u) c->v[{x}].i = s{i}; " for i, x in enumerate(di))
            return guarded(body, op, pc)
        return fallback(op, pc)

    if top == 60:
        s = (op >> 21) & 0x1F
        if s <= 3:  # vmmul
            S = [[midx(VS(op), n, j, i) for i in range(n)] for j in range(n)]
            T = [[midx(VT(op), n, j, i) for i in range(n)] for j in range(n)]
            D = [[midx(VD(op), n, j, i) for i in range(n)] for j in range(n)]
            rd = "".join(f"float s{j}{i} = c->v[{S[j][i]}].f; float t{j}{i} = c->v[{T[j][i]}].f; " for j in range(n) for i in range(n))
            calc, wr = "", ""
            for a in range(n):
                for b in range(n):
                    last = a == n - 1 and b == n - 1
                    terms = [f"s{b}{k} * t{a}{k}" for k in range(n)] + (["0.0f * 0.0f"] * (4 - n) if last else [])
                    calc += f"float d{a}{b}; {{ float acc = 0.0f;{sum_expr(terms)} d{a}{b} = acc; }} "
                    wr += f"c->v[{D[a][b]}].f = d{a}{b}; "
            return guarded(rd + calc + wr, op, pc)
        if s <= 15:  # vtfm2/3/4, vhtfm2/3/4
            ins = (op >> 23) & 3
            side = ins + 1
            tn = min(n, side)
            S = [[midx(VS(op), side, j, i) for i in range(side)] for j in range(side)]
            Tv = vec(VT(op), side)
            rd = "".join(f"float s{j}{i} = c->v[{S[j][i]}].f; " for j in range(side) for i in range(side)) + fread("t", Tv)
            calc = ""
            for i in range(ins):
                terms = [f"s{i}{k} * t{k}" for k in range(1, tn)] + ([f"s{i}{ins}"] if ins >= n else [])
                calc += f"float d{i}; {{ float acc = s{i}0 * t0;{sum_expr(terms)} d{i} = acc; }} "
            # the last row: T's missing lanes are 0, and lane ins is 1 when the matrix is one wider than the vector
            tl = []
            for k in range(4):
                if k < n:
                    tl.append(f"t{k}" if k < side else "0.0f")
                else:
                    tl.append("1.0f" if (k == ins and ins >= n) else "0.0f")
            sl = [f"s{ins}{k}" if k < side else "0.0f" for k in range(4)]
            terms = [f"{sl[k]} * {tl[k]}" for k in range(1, 4)]
            calc += f"float d{ins}; {{ float acc = {sl[0]} * {tl[0]};{sum_expr(terms)} d{ins} = acc; }} "
            Dv = vec(VD(op), side)
            wr = "".join(f"c->v[{x}].f = d{k}; " for k, x in enumerate(Dv))
            return guarded(rd + calc + wr, op, pc)
        if 20 <= s <= 23 and n in (3, 4):  # vcrsp.t / vqmul.q
            si, ti, di = vec(VS(op), n), vec(VT(op), n), vec(VD(op), n)
            rd = fread("s", si) + fread("t", ti)
            if n == 3:
                rd += "float s3 = 0.0f, t3 = 0.0f; "
                ex = ["s1 * t2 - s2 * t1", "s2 * t0 - s0 * t2",
                      "s0 * t1 + s1 * (-t0) + s2 * t3 + s3 * t2"]
            else:
                ex = ["s0 * t3 + s1 * t2 - s2 * t1 + s3 * t0", "-s0 * t2 + s1 * t3 + s2 * t0 + s3 * t1",
                      "s0 * t1 - s1 * t0 + s2 * t3 + s3 * t2", "s0 * (-t0) + s1 * (-t1) + s2 * (-t2) + s3 * t3"]
            return guarded(rd + fwrite(di, ex), op, pc)
        if s == 28:
            k = (op >> 16) & 0xF
            side = n
            D = [midx(VD(op), side, j, i) for j in range(side) for i in range(side)]
            if k == 0:  # vmmov
                S = [midx(VS(op), side, j, i) for j in range(side) for i in range(side)]
                tmp = "".join(f"uint32_t s{q} = c->v[{x}].i; " for q, x in enumerate(S))
                return guarded(tmp + "".join(f"c->v[{x}].i = s{q}; " for q, x in enumerate(D)), op, pc)
            if k in (3, 6, 7):  # vmidt / vmzero / vmone
                vals = [(ONE if i == j else 0) if k == 3 else (ONE if k == 7 else 0) for j in range(side) for i in range(side)]
                return guarded("".join(f"c->v[{x}].i = 0x{v:X}u; " for x, v in zip(D, vals)), op, pc)
        return fallback(op, pc)

    return fallback(op, pc)
