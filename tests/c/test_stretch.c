/* Drives runtime/gles/rt_stretch.c (linked in by run-stretch.sh) through a fixed script and writes everything
 * stretch_get() returned to argv[1]: full speed, slow frames, a pause, a load, fast-forward, catching up after a
 * jump, callbacks of every size from 1 frame up, and the ring (2^17 frames) wrapped many times. run-stretch.sh
 * compares that output, sample for sample, with the audited revision's rt_stretch.c. argv[2] = "time": also the
 * time spent in stretch_get. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "rt_stretch.h"

static uint32_t lcg = 12345;
static uint32_t rnd(void) { lcg = lcg * 1664525u + 1013904223u; return lcg >> 8; }
static int16_t src[8192 * 2];
static uint64_t made;
static void sound(uint32_t n) {  /* a sweep and some noise, left and right different */
    for (uint32_t i = 0; i < n; i++, made++) {
        const int32_t saw = (int32_t)((made * (40 + (made >> 14) % 300)) & 0xFFFF) - 32768;
        src[i * 2] = (int16_t)(saw / 3 + (int32_t)(rnd() % 2001) - 1000);
        src[i * 2 + 1] = (int16_t)(-saw / 4 + (int32_t)(rnd() % 801) - 400);
    }
}
int main(int argc, char **argv) {
    FILE *o = argc > 1 ? fopen(argv[1], "wb") : NULL;
    if (!o) { fprintf(stderr, "usage: test_stretch OUT [time]\n"); return 2; }
    const int timing = argc > 2 && !strcmp(argv[2], "time");
    stretch_init(5292);
    static int16_t out[8192 * 2];
    double ns = 0;
    uint64_t got = 0;
    /* phase: frames the game makes per 1000 played (1000 = full speed), and for how many callbacks */
    static const struct { int rate, calls; } plan[] = {
        { 1000, 3000 }, { 700, 2500 }, { 0, 300 }, { 1000, 1500 }, { 450, 2000 }, { 0, 40 }, { 1300, 1500 },
        { 3000, 200 }, { 1000, 2000 }, { 0, 1000 }, { 1000, 800 }, { 850, 3000 }, { 1100, 3000 }, { 1000, 6000 },
    };
    uint64_t owed = 0;
    for (size_t ph = 0; ph < sizeof plan / sizeof *plan; ph++) {
        for (int c = 0; c < plan[ph].calls; c++) {
            /* the device asks for 1 to 2048 frames, mostly 256, 512 or 1024 */
            const uint32_t r = rnd() % 100, n = r < 30 ? 256 : r < 55 ? 512 : r < 75 ? 1024 : 1 + rnd() % 2048;
            owed += (uint64_t)n * (uint64_t)plan[ph].rate;
            /* the game writes in pieces of 1 to 4096 frames */
            while (owed >= 1000) {
                uint32_t w = (uint32_t)(owed / 1000);
                if (w > 4096) w = 1 + rnd() % 4096;
                sound(w);
                stretch_put(src, w);
                owed -= (uint64_t)w * 1000;
            }
            struct timespec t0, t1;
            if (timing) clock_gettime(CLOCK_MONOTONIC, &t0);
            stretch_get(out, n);
            if (timing) { clock_gettime(CLOCK_MONOTONIC, &t1); ns += (double)(t1.tv_sec - t0.tv_sec) * 1e9 + (double)(t1.tv_nsec - t0.tv_nsec); }
            fwrite(out, 4, n, o);
            got += n;
        }
    }
    fclose(o);
    StretchStats st;
    stretch_stats(&st);
    printf("stretch: %llu frames played (%.0f s), ring of 131072 frames wrapped %llu times; %llu pieces, %llu spliced, %llu gaps, lowest tempo %.2f\n",
           (unsigned long long)got, got / 44100.0, (unsigned long long)(made / 131072), (unsigned long long)st.sequences,
           (unsigned long long)st.spliced, (unsigned long long)st.gaps, st.min_tempo);
    if (timing) printf("figure stretch_get: %.1f ns per frame\n", ns / (double)got);
    return 0;
}
