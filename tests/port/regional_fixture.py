#!/usr/bin/env python3
"""A made-up program for translate.py's European path (no game data): regional_fixture.py RECOMP_OUT_DIR ELF_OUT

Writes a stand-in pspelf.py into RECOMP_OUT_DIR (next to upstream's allegrex.py and emitc.py, copied there by the
test) and the program it reads to ELF_OUT. The program has: an entry that calls two functions, one with a jump
table in .rodata; a coroutine switch with the prologue detect_co_switch looks for; and a callback reached only
through a relocated word in .data. Its hi/lo and 32-bit relocations are given as the real pspelf.py records them.
"""
import json
import sys
from pathlib import Path

ZERO, AT, V0, A0, SP, RA = 0, 1, 2, 4, 29, 31


def i_type(op, rs, rt, imm): return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)
def r_type(rs, rt, rd, sa, fn): return (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | fn
def addiu(rt, rs, imm): return i_type(9, rs, rt, imm)
def sltiu(rt, rs, imm): return i_type(11, rs, rt, imm)
def lui(rt, imm): return i_type(15, 0, rt, imm)
def lw(rt, imm, rs): return i_type(35, rs, rt, imm)
def sw(rt, imm, rs): return i_type(43, rs, rt, imm)
def beq(rs, rt, off): return i_type(4, rs, rt, off)
def jal(target): return (3 << 26) | ((target >> 2) & 0x03FFFFFF)
def jr(rs): return r_type(rs, 0, 0, 0, 8)
def sll(rd, rt, sa): return r_type(0, rt, rd, sa, 0)
def addu(rd, rs, rt): return r_type(rs, rt, rd, 0, 0x21)
NOP = 0

BASE = 0x08804000
TEXT, RODATA, DATA = 0x0, 0x400, 0x500        # offsets in the image
SWAP_SLOT = 0x08804510                        # in .data: the coroutine switch's slots


def build():
    code, hilo, a32 = {}, [], {}
    a = lambda off: BASE + off  # noqa: E731
    # entry (0x000): calls the switch user and the coroutine switch, returns
    entry = [addiu(SP, SP, -16), sw(RA, 0, SP), jal(a(0x040)), NOP, jal(a(0x100)), NOP, lw(RA, 0, SP), jr(RA), addiu(SP, SP, 16)]
    # 0x040: switch (a0) over 3 cases through a table at .rodata 0x400
    sw_fn = [sltiu(AT, A0, 3), beq(AT, ZERO, 12), sll(A0, A0, 2), lui(AT, 0x0880), addu(AT, AT, A0), lw(V0, 0x4400, AT), jr(V0), NOP]
    # the cases at 0x060, 0x068 and 0x070, and the default at 0x078 (the beq at 0x044 goes to 0x048 + 12 * 4)
    cases = [jr(RA), addiu(V0, ZERO, 1), jr(RA), addiu(V0, ZERO, 2), jr(RA), addiu(V0, ZERO, 3), jr(RA), addiu(V0, ZERO, 0)]
    # 0x100: the coroutine switch, by its prologue, with lui/lw of the swap slot at +0x68/+0x6C
    co = [0x27BDFFA0, 0xAFA40000, 0xAFBF0004] + [NOP] * 23 + [lui(AT, SWAP_SLOT >> 16), lw(V0, SWAP_SLOT & 0xFFFF, AT),
                                                              lw(RA, 4, SP), jr(RA), addiu(SP, SP, 0x60)]
    # 0x200: a callback reached only through the relocated word at .data 0x500
    cb = [addiu(V0, ZERO, 7), jr(RA), NOP]
    for off, words in ((0x000, entry), (0x040, sw_fn), (0x060, cases), (0x100, co), (0x200, cb)):
        for k, w in enumerate(words):
            code[off + 4 * k] = w
    hilo.append((a(0x04C), a(0x054), a(RODATA)))                 # lui at 0x04C, lw at 0x054: the table
    hilo.append((a(0x168), a(0x16C), SWAP_SLOT))                 # the swap slot (data, not code)
    table = [a(0x060), a(0x068), a(0x070)]
    for k, t in enumerate(table):
        a32[a(RODATA + 4 * k)] = t
    a32[a(DATA)] = a(0x200)
    return code, hilo, a32, table


STUB = '''"""Stand-in for upstream's pspelf.py: the made-up program of regional_fixture.py, already relocated."""
import json, struct
from types import SimpleNamespace


class PspModule:
    @staticmethod
    def parse(data):
        m = PspModule(); m.d = json.loads(data); return m

    def load(self, base):
        d = self.d; self.base = base
        self.image = bytearray(d["size"])
        for off, w in d["code"].items():
            struct.pack_into("<I", self.image, int(off), w)
        for addr, v in d["a32"].items():
            struct.pack_into("<I", self.image, int(addr) - base, v)
        self.hilo_values = [tuple(x) for x in d["hilo"]]
        self.addr32_values = {int(k): v for k, v in d["a32"].items()}
        self.reloc_stats = {}

    def u32(self, addr): return struct.unpack_from("<I", self.image, addr - self.base)[0]
    def section(self, name): return SimpleNamespace(addr=self.d["sections"][name][0], size=self.d["sections"][name][1])
    def imports(self): return []
    def module_info(self): return {"name": "Fixture", "gp": self.base + 0x8000}

    @property
    def entry_addr(self): return self.base + self.d["entry"]
'''

if __name__ == "__main__":
    recomp, elf = Path(sys.argv[1]), Path(sys.argv[2])
    code, hilo, a32, table = build()
    (recomp / "pspelf.py").write_text(STUB)
    elf.write_text(json.dumps({"size": 0x600, "entry": 0, "code": code, "hilo": hilo, "a32": a32,
                               "sections": {".text": [TEXT, 0x400], ".rodata": [RODATA, 0x100], ".data": [DATA, 0x100]}}))
    print(json.dumps({"table": table, "co": BASE + 0x100, "swap": SWAP_SLOT, "callback": BASE + 0x200}))
