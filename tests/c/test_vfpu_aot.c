/* port/setup/vfpu_aot.py against upstream's interpreter (runtime/rt_vfpu.c): every word of
 * vfpu_aot_cases.h runs from the same random state both ways, and the whole CPU context and the
 * guest memory it can reach must come out bit for bit the same. Each word runs with no prefix
 * pending (the translated C) and with random prefixes (the C hands those to the interpreter).
 * Two NaNs count as the same value (same_ctx). */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "psp_rt.h"
#include "vfpu_aot_cases.h"

uint8_t *rt_mem;
static jmp_buf trap_jmp;
static int trapped;
void rt_trap(RtCtx *c, uint32_t pc, uint32_t word, const char *what) {
    (void)c; (void)pc; (void)word; (void)what;
    trapped = 1;
    longjmp(trap_jmp, 1);
}

#define MEM_LO 0x08880000u
#define MEM_SPAN 0x10000u

static uint64_t rs_ = 88172645463325252ull;
static uint32_t rnd(void) { rs_ ^= rs_ << 13; rs_ ^= rs_ >> 7; rs_ ^= rs_ << 17; return (uint32_t)rs_; }
static uint32_t rnd_float(void) {
    static const uint32_t special[] = { 0, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x7F800000u, 0xFF800000u,
                                        0x7FC00000u, 0xFFC00000u, 0x7F800001u, 0xFFBFFFFFu, 0x00000001u, 0x807FFFFFu,
                                        0x3F000000u, 0x40000000u, 0x7F7FFFFFu, 0x4B000000u };
    switch (rnd() % 8) {
    case 0: return special[rnd() % 16];
    case 1: return rnd();  /* any bits, NaN payloads included */
    case 2: { float f = (float)((int32_t)rnd() % 1000) / 8.0f; uint32_t u; memcpy(&u, &f, 4); return u; }
    default: { float f = ((float)(rnd() % 20001) - 10000.0f) / 1000.0f; uint32_t u; memcpy(&u, &f, 4); return u; }
    }
}
/* Which NaN a sum or product of two NaNs gives depends on the operand order the compiler picks for the
 * interpreter (a + b and b + a are the same to it), and the PSP's own rule is neither: any two NaNs count
 * as the same. Everything else must match bit for bit. */
static int is_nan(uint32_t u) { return (u & 0x7F800000u) == 0x7F800000u && (u & 0x7FFFFFu); }
static int same_ctx(const RtCtx *a, const RtCtx *b) {
    for (int i = 0; i < 128; i++)
        if (a->v[i].i != b->v[i].i && !(is_nan(a->v[i].i) && is_nan(b->v[i].i))) return 0;
    return !memcmp(a->r, b->r, sizeof a->r) && !memcmp(a->vctrl, b->vctrl, sizeof a->vctrl) &&
           !memcmp(a->fpr, b->fpr, sizeof a->fpr) && a->hi == b->hi && a->lo == b->lo && a->fcr31 == b->fcr31 &&
           a->fpcond == b->fpcond && a->ic == b->ic;
}
static void fill(RtCtx *c, int prefixes) {
    rt_ctx_init(c);
    for (int i = 1; i < 32; i++) c->r[i] = MEM_LO + 0x4000u + (rnd() % 0x2000u) * 4u;
    if (rnd() % 4 == 0) c->r[1 + rnd() % 31] = rnd();  /* a value, for mtv */
    for (int i = 0; i < 128; i++) c->v[i].i = rnd_float();
    c->vctrl[3] = rnd() & 0x3F;
    if (prefixes) {
        int which = rnd() % 4;  /* S, T, D or all three */
        if (which == 0 || which == 3) c->vctrl[0] = rnd() & 0xFFFFF;
        if (which == 1 || which == 3) c->vctrl[1] = rnd() & 0xFFFFF;
        if (which == 2 || which == 3) c->vctrl[2] = rnd() & 0xFFF;
    }
}

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 40;
    rt_mem = mmap(NULL, 0x20000000u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (rt_mem == MAP_FAILED) { perror("mmap"); return 2; }
    static uint8_t mem0[MEM_SPAN], mem_ref[MEM_SPAN];
    long runs = 0, fast = 0, skipped = 0, bad = 0;
    for (int k = 0; k < aot_count; k++) {
        for (int r = 0; r < rounds; r++) {
            RtCtx c0, ref, got;
            fill(&c0, r % 3 == 2);
            for (uint32_t i = 0; i < MEM_SPAN; i += 4) { uint32_t v = rnd_float(); memcpy(mem0 + i, &v, 4); }
            memcpy(rt_mem + MEM_LO, mem0, MEM_SPAN);
            ref = c0;
            trapped = 0;
            if (setjmp(trap_jmp) == 0) rt_vfpu(&ref, aot_cases[k].word, aot_cases[k].pc);
            if (trapped) { skipped++; continue; }  /* an instruction the games don't use */
            memcpy(mem_ref, rt_mem + MEM_LO, MEM_SPAN);
            memcpy(rt_mem + MEM_LO, mem0, MEM_SPAN);
            got = c0;
            if (setjmp(trap_jmp) == 0) aot_cases[k].fn(&got);
            runs++;
            fast += RTV_NOPFX(&c0);
            if (trapped || !same_ctx(&ref, &got) || memcmp(mem_ref, rt_mem + MEM_LO, MEM_SPAN)) {
                if (bad++ < 12) {
                    printf("FAIL word %08X (round %d, prefixes %05X %05X %03X)%s\n", aot_cases[k].word, r,
                           c0.vctrl[0], c0.vctrl[1], c0.vctrl[2], trapped ? ": trapped" : "");
                    for (int i = 0; i < 128; i++)
                        if (ref.v[i].i != got.v[i].i && !(is_nan(ref.v[i].i) && is_nan(got.v[i].i))) printf("  v[%d] interpreter %08X, translated %08X\n", i, ref.v[i].i, got.v[i].i);
                    for (int i = 0; i < 16; i++)
                        if (ref.vctrl[i] != got.vctrl[i]) printf("  vctrl[%d] interpreter %08X, translated %08X\n", i, ref.vctrl[i], got.vctrl[i]);
                    for (int i = 0; i < 32; i++)
                        if (ref.r[i] != got.r[i]) printf("  r[%d] interpreter %08X, translated %08X\n", i, ref.r[i], got.r[i]);
                }
            }
        }
    }
    printf("%s vfpu_aot: %d words, %ld runs (%ld with no prefix), %ld left out (the interpreter traps), %ld different\n",
           bad ? "FAIL" : "ok  ", aot_count, runs, fast, skipped, bad);
    return bad != 0;
}
