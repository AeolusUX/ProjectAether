/* Project Aether: how many vblanks a frame of BIFROST_FLIP_VBLANKS=auto covers (rt_hle-r36s.c), apart from the
 * clock, so that tests/c/test_pace.c can run it without the game.
 *
 * The cap is 30 fps (base 2: a frame each two vblanks) or, with frame_rate=60 in the settings, 60 (base 1). A frame
 * the host was late with covers one or two vblanks more, as on the PSP when its GE was late: the game keeps its speed
 * (it steps by elapsed time) and shows fewer frames. When too many frames are late for the cap, every frame gets one
 * vblank more until they have been ready in time for a while (steady): at 30, a steady 20; at 60 a steady 30 first,
 * and a steady 20 when 30 fails too. At base 2 this is exactly what the flip code did before frame_rate. */
#ifndef RT_PACE_H
#define RT_PACE_H
#include <stdint.h>

typedef struct {
    int64_t credit;   /* forgivable lateness (BIFROST_FORGIVE) */
    uint64_t c_now;
    int steady;       /* vblanks added to the cap: 0, 1 (30 at 60; 20 at 30) or 2 (20 at 60) */
    int run, need, since;
    uint32_t lates;   /* the last frames, a bit each: 1 when late for the pace in force */
    int base;         /* the cap the state is for: 2 (30 fps) or 1 (60); 0 before the first frame */
} RtPace;
#define RT_PACE_INIT { 0, 0, 0, 0, 24, 1000, 0, 0 }

/* now: the virtual time of the flip; *debt: how late it is for its slot in us (kept by the caller in the old way,
 * BIFROST_OLD_DEBT=1: clamped here); slack: how early it was (before clamping); vb: the vblank in us; pct: BIFROST_FORGIVE;
 * movie: a movie plays (a steady 30, never faster); movie_6s: within 6 s of one; ff: fast forward is held.
 * Returns the vblanks for this frame; *forgive is the lateness the host clock should let go (bifrost_host_forgive). */
static inline int rt_pace_vblanks(RtPace *p, int base, uint64_t now, int64_t *debt, int64_t slack, int64_t vb, int64_t pct,
                                  int old, int mix, int movie, int movie_6s, int ff, int64_t *forgive) {
    *forgive = 0;
    if (base != 1) base = 2;
    if (base != p->base) {  /* the cap changed: watch the new one afresh */
        p->steady = 0; p->run = 0; p->need = 24; p->since = 1000; p->lates = 0;
        p->base = base;
    }
    const int top = 3 - base;  /* the most vblanks steady adds: up to a steady 20 */
    if (*debt < 0) *debt = 0;
    if (*debt > 3 * vb) *debt = 3 * vb;
    if (movie) *debt = 0;
    /* A few frames a little late: the game runs up to 4% slower for that moment, which nobody sees and the sound
     * follows, where longer frames would soon bring the steady pace below. */
    p->credit += (int64_t)(now - p->c_now) * pct / 100;
    p->c_now = now;
    if (p->credit > 160000) p->credit = 160000;
    if (!old && !p->steady && *debt >= vb / 2 && p->credit > 0) {
        const int64_t give = *debt < p->credit ? *debt : p->credit;
        *forgive = give;
        p->credit -= give;
        *debt -= give;
    }
    int nv;
    if (old) nv = base + (*debt >= vb) + (*debt >= 2 * vb);
    else nv = base + (*debt >= vb / 2) + (*debt >= vb * 3 / 2);
    /* With 4 of the last 12 frames late every frame gets a vblank more, until they have been ready in time for the
     * faster pace for a while. When that pace then fails again soon, the next try comes later. Within 6 s of a movie
     * 8 such frames are enough. */
    if (mix || movie) { p->steady = 0; p->lates = 0; }
    else {
        const int was = p->steady;
        int up = 0;
        if (was < top) {
            p->lates = p->lates << 1 | (uint32_t)(nv > base + was);
            p->since++;
            if (__builtin_popcount(p->lates & 0xFFF) >= 4) {
                p->steady = was + 1;
                p->run = 0;
                p->lates = 0;
                p->need = p->since < 90 ? (p->need < 384 ? p->need * 2 : 384) : 24;
                up = 1;
            }
        }
        if (was > 0 && !up) {
            if (slack >= vb + 2000) p->run++;
            else p->run = p->run > 4 ? p->run - 4 : 0;
            if (p->run >= (p->need == 24 && movie_6s ? 8 : p->need)) { p->steady = was - 1; p->run = 0; p->lates = 0; p->since = 0; }
        }
    }
    if (p->steady && nv < base + p->steady) nv = base + p->steady;
    if (movie && nv < 2) nv = 2;  /* movies stay at a steady 30 at 60 too: each of their pictures is a frame of 33 ms */
    if (ff && !movie) nv = 4;
    return nv;
}
#endif
