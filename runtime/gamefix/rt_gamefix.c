/* Game functions the runtime provides because the translation alone misbehaves (wired in by upstream's
 * recomp/runtime_funcs.json, like rt_coro.c). From gow-psp-recomp 0eef207 runtime/rt_gamefix.c (GPL-3.0,
 * DrummingBird1 and contributors), kept here so the package does not depend on an edit to another checkout,
 * and changed for Project Aether: every guest address it touches is checked before anything is written.
 * Compiled by port/package.sh with -I <upstream>/runtime; tests/c/run-gamefix.sh tests it without the game.
 *
 * Ghost of Sparta: animation controllers at a high frame rate (upstream issues #51, #56, #62, #65, #66)
 *
 * The game advances its animation and event timelines in whole milliseconds. FUN_00261854
 * (0x08A65854, "advance controller CTL by DT ms") scales the frame time by the controller's
 * speed (float at CTL + 0xC) and rounds it to the nearest millisecond:
 *
 *     step = (int)(dt * speed + 0.5)        (dt: 16 or 17 at 60 FPS)
 *
 * and hands the step to the timeline (CTL + 0, its vtable's +0x10 entry; FUN_00262484 adds it
 * to the position at timeline + 0x40). A controller slower than 0.5 ms per frame never moves:
 * at 60 game frames per second that is any speed below 0.03. "The Vortex" (vtx_030_boat) waits on
 * such a timeline: its controller runs at speed 0.026, which is 0.42-0.44 ms per frame at
 * 60 FPS (0 after rounding) and 0.86 ms at 30 FPS (1). In the port it never advances, so the
 * boat never reaches the vortex and the enemy waves go on forever. PPSSPP has the same bug
 * (hrydgard/ppsspp#8299, "gow_vortex_hack" in its ReplaceTables.cpp).
 *
 * The fix: when the rounded step is 0 although the scaled time is above 0, the fraction is
 * carried over for that controller until it makes a whole millisecond, so such a controller
 * runs at its own speed (0.026 ms per ms) at any frame rate. Every other step, including
 * every step of a controller faster than 0.5 ms per frame, is exactly the game's.
 *
 * The hook is translated in only for the executable it was checked against (port/setup/executables.txt,
 * port/setup/translate.py). Even then, the controller, the stack, the timeline, its vtable entry, the
 * adjusted pointer and the function called are checked before the first write: a state that is not one the
 * game's own code could have stops the game with a runtime fault naming it, instead of writing guest memory
 * at a wrong place. */
#include <math.h>
#include <string.h>

#include "rt_kernel.h"

#define GOS_CURRENT_CTL 0x08C14EE0u  /* the controller being advanced (saved and restored) */
#define GOS_ADVANCE_RA  0x08A65950u  /* the return address of the timeline call in FUN_00261854 */
#define GOS_R18         0x08C10000u  /* what the game's own code leaves in s2 */

/* the PSP's user memory, where the game's objects and its stack are (upstream rt_hle.c, rt_debug.c) */
#define GUEST_RAM_BASE 0x08800000u
#define GUEST_RAM_END  0x0A000000u

/* ADDR .. ADDR + SIZE in user memory, through the cached (0x0...) or uncached (0x4...) view only, ALIGN-aligned */
int rt_gamefix_span_ok(uint32_t addr, uint32_t size, uint32_t align) {
    const uint32_t view = addr & 0xE0000000u, a = addr & RT_ADDR_MASK;
    if (view != 0 && view != 0x40000000u) return 0;
    if (align > 1 && (a & (align - 1))) return 0;
    return a >= GUEST_RAM_BASE && a < GUEST_RAM_END && size <= GUEST_RAM_END - a;
}

/* carried fractions of a millisecond, by controller address */
#define SLOW_SLOTS 1024
static struct { uint32_t ctl; float carry; } g_slow[SLOW_SLOTS];
static uint64_t g_slow_steps;

static float *slow_carry(uint32_t ctl) {
    uint32_t h = (ctl >> 2) * 2654435761u >> 22;  /* 10 bits */
    for (int i = 0; i < 8; i++) {
        uint32_t k = (h + i) & (SLOW_SLOTS - 1);
        if (g_slow[k].ctl == ctl) return &g_slow[k].carry;
        if (!g_slow[k].ctl) { g_slow[k].ctl = ctl; g_slow[k].carry = 0.0f; return &g_slow[k].carry; }
    }
    g_slow[h].ctl = ctl;  /* full: a freed controller's leftover fraction is dropped */
    g_slow[h].carry = 0.0f;
    return &g_slow[h].carry;
}

/* the game's rounding: to the nearest integer, halves away from zero (cvt via trunc.w.s) */
static int32_t game_round(float f) {
    const float two31 = 2147483648.0f;
    if (f <= 0.0f) {
        float g = -f + 0.5f;
        return g < two31 ? -(int32_t)rt_trunc_w_s(g) : -(int32_t)(rt_trunc_w_s(g - two31) + 0x80000000u);
    }
    float g = f + 0.5f;
    return g < two31 ? (int32_t)rt_trunc_w_s(g) : (int32_t)(rt_trunc_w_s(g - two31) + 0x80000000u);
}

static float rd_f32(uint32_t a) { uint32_t v = rt_r32(a); float f; memcpy(&f, &v, 4); return f; }

static void bad_state(const char *what, uint32_t addr, uint32_t extra) {
    rt_log("[gamefix] Ghost of Sparta controller: %s (%08X, %08X): stopping rather than writing there\n", what, addr, extra);
    rt_abort(RT_ABORT_TRAP, addr, extra, what);
}

/* FUN_00261854(ctl, dt): the game's code, in its own stack frame and with its own registers, except for
 * the carried fraction above. */
void rt_gos_advance_controller(RtCtx *c) {
    const uint32_t ctl = c->r[4], dt = c->r[5], sp0 = c->r[29];
    /* the controller (its timeline at +0, speed at +0xC, flags at +0x10) and the 0x20 byte frame below sp */
    if (!rt_gamefix_span_ok(ctl, 0x14u, 4)) { bad_state("controller outside the game's memory", ctl, dt); return; }
    if (sp0 < 0x20u || !rt_gamefix_span_ok(sp0 - 0x20u, 0x20u, 4)) { bad_state("stack outside the game's memory", sp0, ctl); return; }
    const uint32_t timeline = rt_r32(ctl), sp = sp0 - 0x20u;
    uint32_t entry = 0, adj = 0, fn = 0;
    if (timeline) {  /* its vtable's +0x10 entry: a signed adjustment of the pointer, then the function */
        if (!rt_gamefix_span_ok(timeline, 0x10u, 4)) { bad_state("timeline outside the game's memory", timeline, ctl); return; }
        const uint32_t vtable = rt_r32(timeline + 0xCu);
        if (!rt_gamefix_span_ok(vtable, 0x18u, 4)) { bad_state("timeline vtable outside the game's memory", vtable, timeline); return; }
        entry = vtable + 0x10u;
        adj = (uint32_t)(int32_t)(int16_t)rt_r16(entry);
        fn = rt_r32(entry + 4u);
        if (!rt_gamefix_span_ok(timeline + adj, 4u, 1)) { bad_state("adjusted timeline outside the game's memory", timeline + adj, adj); return; }
        if (!rt_lookup(fn)) { bad_state("timeline function not in the game", fn, timeline); return; }
    }

    rt_w32(sp + 0xCu, c->r[16]);
    rt_w32(sp + 0x10u, c->r[17]);
    rt_w32(sp + 0x14u, c->r[18]);
    rt_w32(sp + 0x18u, c->r[31]);
    c->r[6] = timeline;
    c->r[4] = dt;
    if (!timeline) return;

    uint32_t outer = rt_r32(GOS_CURRENT_CTL);
    rt_w32(GOS_CURRENT_CTL, ctl);
    float scaled = (float)(int32_t)dt * rd_f32(ctl + 0xCu);
    int32_t step = game_round(scaled);
    if (step == 0 && scaled > 0.0f) {
        float *carry = slow_carry(ctl);
        *carry += scaled;
        step = game_round(*carry);
        *carry -= (float)step;
        if (step && !g_slow_steps++)
            rt_log("[gamefix] a controller slower than 0.5 ms per frame (%08X, %.4f ms per frame) moves by its carried fraction\n",
                   ctl, scaled);
    }
    rt_w32(sp + 0x4u, dt);
    rt_w32(sp + 0x8u, (uint32_t)step);

    c->r[29] = sp;
    c->r[16] = ctl;
    c->r[17] = outer;
    c->r[18] = GOS_R18;
    c->r[4] = timeline + adj;
    c->r[5] = sp + 0x4u;
    c->r[6] = fn;
    c->r[7] = adj;
    c->r[31] = GOS_ADVANCE_RA;
    rt_call(c, fn);
    if (c->r[2]) rt_w32(ctl + 0x10u, rt_r32(ctl + 0x10u) | 1u);
    rt_w32(GOS_CURRENT_CTL, outer);
    c->r[16] = rt_r32(sp + 0xCu);
    c->r[17] = rt_r32(sp + 0x10u);
    c->r[18] = rt_r32(sp + 0x14u);
    c->r[31] = rt_r32(sp + 0x18u);
    c->r[29] = sp + 0x20u;
}
