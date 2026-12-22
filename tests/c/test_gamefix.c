/* runtime/gamefix/rt_gamefix.c without the game: a stand-in guest memory, one stand-in timeline function, and
 * controllers in good and in impossible states. Built against upstream's runtime headers (run-gamefix.sh). */
#define _GNU_SOURCE
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "rt_kernel.h"

void rt_gos_advance_controller(RtCtx *c);
int rt_gamefix_span_ok(uint32_t addr, uint32_t size, uint32_t align) __attribute__((weak));

uint8_t *rt_mem;
static jmp_buf g_jmp;
static int g_aborts;
void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_abort(int kind, uint32_t addr, uint32_t extra, const char *what) { (void)kind; (void)addr; (void)extra; (void)what; g_aborts++; longjmp(g_jmp, 1); }

#define FN 0x08900000u
static int g_calls;
static uint32_t g_step_sum, g_last_a0, g_last_step, g_ret;
static void timeline_fn(RtCtx *c) {  /* what FUN_00262484 gets: the adjusted timeline, and sp + 4: dt, step */
    g_calls++;
    g_last_a0 = c->r[4];
    g_last_step = rt_r32(c->r[5] + 4u);
    g_step_sum += g_last_step;
    if (getenv("TRACE")) printf("call a0=%08X step=%u dt=%u sp=%08X ra=%08X s0=%08X s1=%08X\n", c->r[4], g_last_step, rt_r32(c->r[5]), c->r[29], c->r[31], c->r[16], c->r[17]);
    c->r[2] = g_ret;
    c->r[16] = c->r[17] = c->r[18] = 0xDEADBEEFu;  /* a callee may change them: the hook restores them */
}
RtFunc rt_lookup(uint32_t addr) { return (addr & RT_ADDR_MASK) == FN ? timeline_fn : NULL; }
void rt_call(RtCtx *c, uint32_t addr) { RtFunc f = rt_lookup(addr); if (!f) rt_abort(RT_ABORT_MISSING_FUNCTION, addr, 0, "missing"); f(c); }

static int g_fail, g_pass;
#define CHECK(what, cond) do { if (cond) g_pass++; else { g_fail++; printf("FAIL %s (line %d)\n", what, __LINE__); } } while (0)

#define CTL 0x09000000u
#define TL  0x09000100u
#define VT  0x09000200u
#define SP  0x09F00000u
#define CUR 0x08C14EE0u
static void wf(uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); rt_w32(a, v); }
static void setup(float speed, int16_t adj) {
    memset(rt_mem + 0x08800000u, 0, 0x01800000u);
    rt_w32(CTL, TL); wf(CTL + 0xCu, speed); rt_w32(CTL + 0x10u, 0);
    rt_w32(TL + 0xCu, VT);
    rt_w16(VT + 0x10u, (uint16_t)adj); rt_w32(VT + 0x14u, FN);
    rt_w32(CUR, 0x11111111u);
}
static RtCtx ctx(uint32_t ctl, uint32_t dt) {
    RtCtx c;
    memset(&c, 0, sizeof c);
    c.r[4] = ctl; c.r[5] = dt; c.r[29] = SP; c.r[16] = 0x16; c.r[17] = 0x17; c.r[18] = 0x18; c.r[31] = 0x31;
    return c;
}
/* one call that must stop with a fault and change nothing of the guest's memory */
static void must_fault(const char *what, uint32_t ctl, uint32_t sp) {
    static uint8_t *before;
    if (!before) before = malloc(0x01800000u);
    memcpy(before, rt_mem + 0x08800000u, 0x01800000u);
    RtCtx c = ctx(ctl, 16);
    c.r[29] = sp;
    const int a0 = g_aborts, calls = g_calls;
    if (!setjmp(g_jmp)) rt_gos_advance_controller(&c);
    char m[160];
    snprintf(m, sizeof m, "%s: a runtime fault, nothing written, nothing called", what);
    CHECK(m, g_aborts == a0 + 1 && !memcmp(before, rt_mem + 0x08800000u, 0x01800000u) && g_calls == calls && rt_r32(CUR) == 0x11111111u);
}

int main(void) {
    rt_mem = mmap(NULL, RT_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (rt_mem == MAP_FAILED) { perror("mmap"); return 2; }

    if (!getenv("TRACE")) {
    CHECK("span: user memory", rt_gamefix_span_ok(0x08800000u, 4, 4) && rt_gamefix_span_ok(0x09FFFFFCu, 4, 4));
    CHECK("span: its uncached view", rt_gamefix_span_ok(0x48800000u, 4, 4));
    CHECK("span: not the kernel view", !rt_gamefix_span_ok(0x88800000u, 4, 4) && !rt_gamefix_span_ok(0xC8800000u, 4, 4));
    CHECK("span: not below user memory", !rt_gamefix_span_ok(0x087FFFFCu, 4, 4) && !rt_gamefix_span_ok(0x00010000u, 4, 4));
    CHECK("span: not past its end", !rt_gamefix_span_ok(0x09FFFFFCu, 8, 4) && !rt_gamefix_span_ok(0x0A000000u, 1, 1));
    CHECK("span: alignment", !rt_gamefix_span_ok(0x08800002u, 4, 4) && rt_gamefix_span_ok(0x08800002u, 2, 2));
    CHECK("span: a size that wraps", !rt_gamefix_span_ok(0x08800000u, 0xFFFFFFF0u, 1));
    }

    /* the Vortex's controller: 0.026 ms per ms at 60 FPS (dt 16 and 17) */
    setup(0.026f, 0);
    int ok = 1;
    for (volatile int f = 0; f < 600; f++) {
        RtCtx c = ctx(CTL, f % 3 ? 17u : 16u);
        if (setjmp(g_jmp)) { ok = 0; break; }
        rt_gos_advance_controller(&c);
        if (c.r[29] != SP || c.r[16] != 0x16 || c.r[17] != 0x17 || c.r[18] != 0x18 || c.r[31] != 0x31) ok = 0;
        if (rt_r32(CUR) != 0x11111111u) ok = 0;
    }
    CHECK("vortex: registers, stack pointer and the current controller as they were, every frame", ok);
    CHECK("vortex: it moves at its own speed (about 0.026 x 10000 ms in 600 frames)", g_step_sum >= 255 && g_step_sum <= 268);
    printf("figure vortex: %u ms in 600 frames of 16-17 ms (0.026 per ms would be %.0f)\n", g_step_sum, 0.026 * (600 / 3 * 16 + 400 * 17));

    setup(1.0f, 0); g_step_sum = 0;
    for (int f = 0; f < 10; f++) { RtCtx c = ctx(CTL, 16); if (!setjmp(g_jmp)) rt_gos_advance_controller(&c); }
    CHECK("a controller at speed 1: exactly the game's steps", g_step_sum == 160 && g_last_step == 16);
    setup(0.5f, -8); g_calls = 0;
    { RtCtx c = ctx(CTL, 17); if (!setjmp(g_jmp)) rt_gos_advance_controller(&c); }
    CHECK("0.5 x 17 = 8.5 rounds away from zero to 9, as the game's", g_last_step == 9);
    CHECK("the adjustment is signed", g_last_a0 == TL - 8 && g_calls == 1);
    setup(1.0f, 0); g_ret = 1;
    { RtCtx c = ctx(CTL, 16); if (!setjmp(g_jmp)) rt_gos_advance_controller(&c); }
    CHECK("a timeline that ends sets the controller's flag", rt_r32(CTL + 0x10u) & 1u);
    g_ret = 0;

    setup(1.0f, 0); rt_w32(CTL, 0); g_calls = 0;
    { RtCtx c = ctx(CTL, 16); if (!setjmp(g_jmp)) rt_gos_advance_controller(&c);
      CHECK("no timeline: as the game, nothing called, its registers saved on the stack",
            g_calls == 0 && c.r[6] == 0 && c.r[4] == 16 && c.r[29] == SP && rt_r32(SP - 0x20u + 0x18u) == 0x31 && rt_r32(CUR) == 0x11111111u); }

    if (getenv("TRACE")) return 0;  /* the states the game's own code makes: compared with upstream's file */
    setup(1.0f, 0);
    must_fault("a controller at 0x00001000", 0x00001000u, SP);
    must_fault("a controller in the kernel's view", 0x89000000u, SP);
    must_fault("a controller not aligned", CTL + 2, SP);
    must_fault("a controller at the end of memory", 0x09FFFFF8u, SP);
    must_fault("a stack at 0x10", CTL, 0x10u);
    must_fault("a stack past memory", CTL, 0x0A000100u);
    rt_w32(CTL, 0x00400000u); must_fault("a timeline outside memory", CTL, SP);
    setup(1.0f, 0); rt_w32(TL + 0xCu, 0x7FFFFFF0u); must_fault("a vtable outside memory", CTL, SP);
    setup(1.0f, 0); rt_w32(VT + 0x14u, 0x08A00000u); must_fault("a function that is not the game's", CTL, SP);
    setup(1.0f, 0); rt_w32(CTL, 0x08800004u); rt_w32(0x08800004u + 0xCu, VT); rt_w16(VT + 0x10u, (uint16_t)-16);
    must_fault("an adjustment out of memory", CTL, SP);

    printf("gamefix: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
