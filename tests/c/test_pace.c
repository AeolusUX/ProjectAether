/* runtime/gles/rt_pace.h: the vblanks a frame of BIFROST_FLIP_VBLANKS=auto covers.
 * At the 30 fps cap it must be exactly what rt_hle-r36s.c did before frame_rate (old_pace below is that code, from
 * bdecaae, with its statics in a struct), for long random runs in every mode. At 60 it is checked on frame times of
 * a simple model: light scenes keep 60, a scene too heavy for 60 settles at a steady 30 and one too heavy for 30 at 20,
 * and the pace comes back when the scene is light again. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt_pace.h"

static int g_pass, g_fail;
#define CHECK(what, cond) do { if (cond) { g_pass++; printf("ok   %s\n", what); } else { g_fail++; printf("FAIL %s (line %d)\n", what, __LINE__); } } while (0)

#define VB 16683
typedef struct { int64_t credit; uint64_t c_now; int steady, run, need, since; uint32_t lates; } Old;
/* bdecaae's code, from "if (debt < 0)" to "nv = 4", with VBLANK_US = VB and its movie test passed in */
static int old_pace(Old *s, uint64_t now, int64_t *pdebt, int64_t slack, int64_t pct, int old, int mix, int movie, int movie_6s, int ff, int64_t *forgiven) {
    int64_t debt = *pdebt;
    int64_t credit = s->credit; uint64_t c_now = s->c_now; int steady = s->steady, run = s->run, need = s->need, since = s->since; uint32_t lates = s->lates;
    uint64_t nv;
    *forgiven = 0;
    if (debt < 0) debt = 0;
    if (debt > 3 * (int64_t)VB) debt = 3 * (int64_t)VB;
    if (movie) debt = 0;
    credit += (int64_t)(now - c_now) * pct / 100;
    c_now = now;
    if (credit > 160000) credit = 160000;
    if (!old && !steady && debt >= (int64_t)VB / 2 && credit > 0) {
        const int64_t give = debt < credit ? debt : credit;
        *forgiven = give;
        credit -= give;
        debt -= give;
    }
    if (old) nv = 2 + (debt >= (int64_t)VB) + (debt >= 2 * (int64_t)VB);
    else nv = 2 + (debt >= (int64_t)VB / 2) + (debt >= (int64_t)VB * 3 / 2);
    if (mix || movie) { steady = 0; lates = 0; }
    else if (!steady) {
        lates = lates << 1 | (nv > 2);
        since++;
        if (__builtin_popcount(lates & 0xFFF) >= 4) {
            steady = 1;
            run = 0;
            need = since < 90 ? (need < 384 ? need * 2 : 384) : 24;
        }
    } else {
        if (slack >= (int64_t)VB + 2000) run++;
        else run = run > 4 ? run - 4 : 0;
        if (run >= (need == 24 && movie_6s ? 8 : need)) { steady = 0; lates = 0; since = 0; }
    }
    if (steady && nv < 3) nv = 3;
    if (ff && !movie) nv = 4;
    *pdebt = debt;
    s->credit = credit; s->c_now = c_now; s->steady = steady; s->run = run; s->need = need; s->since = since; s->lates = lates;
    return (int)nv;
}

static uint64_t g_rng = 88172645463325252ull;
static uint64_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return g_rng; }

/* a random run at the 30 cap, old against new; 0 when they differ anywhere */
static int same_at_30(int old, int mix, int64_t pct, int frames) {
    Old o = { 0, 0, 0, 0, 24, 1000, 0 };
    RtPace p = RT_PACE_INIT;
    uint64_t now = 0;
    int64_t od = 0, nd = 0;  /* the old way keeps its debt from frame to frame */
    int phase = 0, left = 0, movie = 0, mleft = 0;
    for (int f = 0; f < frames; f++) {
        if (left-- <= 0) { phase = (int)(rnd() % 5); left = (int)(rnd() % 400); }
        if (mleft-- <= 0) { movie = rnd() % 8 == 0; mleft = (int)(rnd() % 300); }
        /* how late or early a flip is: light scenes early, heavy ones late by up to 70 ms, and noise */
        static const int64_t centre[5] = { -20000, -2000, 9000, 25000, 60000 };
        int64_t d = centre[phase] + (int64_t)(rnd() % 30000) - 15000;
        if (rnd() % 50 == 0) d = (int64_t)(rnd() % 200000) - 50000;
        int ff = rnd() % 97 == 0, m6 = movie || rnd() % 5 == 0;
        int64_t dold = old ? od + d / 8 : d, dnew = old ? nd + d / 8 : d, slack = -d, fo, fn;
        int a = old_pace(&o, now, &dold, slack, pct, old, mix, movie, m6, ff, &fo);
        int b = rt_pace_vblanks(&p, 2, now, &dnew, slack, VB, pct, old, mix, movie, m6, ff, &fn);
        if (a != b || fo != fn || dold != dnew) {
            printf("     frame %d: old %d (forgave %lld, debt %lld), new %d (forgave %lld, debt %lld)\n", f, a, (long long)fo, (long long)dold, b,
                   (long long)fn, (long long)dnew);
            return 0;
        }
        od = dold; nd = dnew;
        now += (uint64_t)a * VB + rnd() % 3000;
    }
    return 1;
}

/* the model: each frame takes cost us to be ready, and its slot is the vblanks the frame before got. The game's clock
 * falls behind the wall clock by what a frame takes beyond its slot (lag, as bifrost_host_late_us counts it); when it
 * is early the host sleeps; more than 100 ms behind, it runs on from there (rt_host_idle) */
typedef struct { RtPace p; uint64_t now; int nv; int64_t lag; int count[5]; } Sim;
static void sim_run(Sim *s, int base, int64_t cost, int frames, int movie, int ff) {
    memset(s->count, 0, sizeof s->count);
    for (int f = 0; f < frames; f++) {
        int64_t x = s->lag + cost - (int64_t)s->nv * VB, debt = x, give;
        s->nv = rt_pace_vblanks(&s->p, base, s->now, &debt, -x, VB, 4, 0, 0, movie, 0, ff, &give);
        s->lag = x - give > 0 ? x - give : 0;
        if (s->lag > 100000) s->lag = 0;
        s->now += (uint64_t)s->nv * VB;
        s->count[s->nv < 5 ? s->nv : 4]++;
    }
}
static int mostly(const Sim *s, int nv, int frames) {
    printf("     vblanks a frame: 1: %d, 2: %d, 3: %d, 4+: %d\n", s->count[1], s->count[2], s->count[3], s->count[4]);
    return s->count[nv] * 100 >= frames * 95;
}

int main(void) {
    int all = 1;
    for (int old = 0; old < 2; old++)
        for (int mix = 0; mix < 2; mix++)
            for (int k = 0; k < 3; k++) all &= same_at_30(old, mix || old, (int64_t[]){ 0, 4, 25 }[k], 200000);
    CHECK("30 fps cap: the same vblanks, forgiveness and debt as before frame_rate, 2.4 million random frames in every mode", all);

    Sim s = { RT_PACE_INIT, 0, 1, 0, { 0 } };
    sim_run(&s, 1, 12000, 600, 0, 0);
    CHECK("60: frames ready in 12 ms keep 60", s.count[1] == 600);
    sim_run(&s, 1, 25000, 600, 0, 0);
    CHECK("60: frames of 25 ms settle at a steady 30 (2 vblanks), not a mix", mostly(&s, 2, 600) && s.count[3] + s.count[4] < 12);
    sim_run(&s, 1, 12000, 900, 0, 0);
    CHECK("60: back to 60 when the scene is light again", s.count[1] > 700);
    sim_run(&s, 1, 42000, 600, 0, 0);
    CHECK("60: frames of 42 ms settle at a steady 20 (3 vblanks)", mostly(&s, 3, 600));
    sim_run(&s, 1, 12000, 3000, 0, 0);
    CHECK("60: from a steady 20, back to 60 when light (through 30)", s.count[1] > 2000 && s.count[3] < 1000);
    sim_run(&s, 1, 12000, 300, 1, 0);
    CHECK("60: movies stay at 30", s.count[2] == 300);
    sim_run(&s, 1, 12000, 100, 0, 1);
    CHECK("60: fast forward as at 30 (4 vblanks)", s.count[4] == 100);

    Sim t = { RT_PACE_INIT, 0, 2, 0, { 0 } };
    sim_run(&t, 2, 12000, 300, 0, 0);
    CHECK("30: light frames keep 30", t.count[2] == 300);
    sim_run(&t, 2, 42000, 600, 0, 0);
    CHECK("30: frames of 42 ms settle at a steady 20", mostly(&t, 3, 600));
    sim_run(&t, 1, 12000, 300, 0, 0);
    CHECK("switching the cap to 60 in the menu starts the new pace afresh: light frames at 60 at once", t.count[1] >= 299 && t.p.steady == 0);
    sim_run(&t, 2, 12000, 300, 0, 0);
    CHECK("and back to 30", t.count[2] >= 299);

    printf("pace: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
