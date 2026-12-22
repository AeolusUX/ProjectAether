/* Turns a PPSSPP texture pack (.png or DXT5 .dds) into one file of ETC2 textures the handheld's graphics chip reads.
 * The launcher runs it when the textures folder has a new or changed pack; it also runs on a PC.
 *
 *   hdpack [--verify] PACK_FOLDER OUT.aether [LARGEST_SIZE [THREADS [STATUS_FILE]]]
 *   hdpack --check [--verify] PACK_FOLDER OUT.aether [LARGEST_SIZE]   0: up to date, 1: to be converted, 2: no pack it can use
 *
 * Build: gcc -O3 -pthread hdpack.c -lm -o hdpack (stb_image.h is the one of SDL 3.4: src/video/stb_image.h;
 * texpack.h, next to it, is shared with the game's own reader)
 *
 * OUT.aether stays a working pack the whole time. A changed pack adds its new pictures after the end of OUT.aether,
 * where its table does not look, and writes the new table only at the end. When much of the file is old pictures,
 * or there is no OUT.aether yet, it builds OUT.aether.part instead and renames it over OUT.aether when it is done.
 * OUT.aether.list (and OUT.aether.part.list) say which pictures are in which file already, with the file's
 * generation, which the file's header holds too: it can be stopped at any time and goes on from there.
 * A picture is checked by its size and times; --verify also compares the contents of each (for files restored with
 * their old times, or a card whose times are too coarse to tell).
 * Memory: AETHER_HDPACK_MEMORY_MB (else a share of the handheld's memory) bounds all pictures being worked on at
 * once, their files, decoding and smaller copies together; a picture that alone needs more is left out. */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include "texpack.h"
/* Every allocation for a picture goes through these: a thread may use only what it reserved for the picture it
 * works on (t_cap), so a wrong estimate makes the picture fail rather than the handheld run out of memory. */
static __thread uint64_t t_cap, t_used;
static __thread int t_refused, t_oom;
static void *job_malloc(size_t n) {
    if (n > SIZE_MAX - 16 || t_used + n + 16 > t_cap) { t_refused = 1; return NULL; }
    size_t *p = malloc(n + 16);
    if (!p) { t_oom = 1; return NULL; }
    p[0] = n; t_used += n + 16;
    return (char *)p + 16;
}
static void job_free(void *q) {
    if (!q) return;
    size_t *p = (size_t *)((char *)q - 16);
    t_used -= p[0] + 16;
    free(p);
}
static void *job_realloc(void *q, size_t n) {
    if (!q) return job_malloc(n);
    size_t *p = (size_t *)((char *)q - 16), old = p[0];
    if (n > SIZE_MAX - 16 || (n > old && t_used + (n - old) > t_cap)) { t_refused = 1; return NULL; }
    size_t *r = realloc(p, n + 16);
    if (!r) { t_oom = 1; return NULL; }
    t_used = t_used - old + n; r[0] = n;
    return (char *)r + 16;
}
#define STBI_MALLOC(sz) job_malloc(sz)
#define STBI_REALLOC(p, sz) job_realloc(p, sz)
#define STBI_FREE(p) job_free(p)
/* SDL ships a stb_image.h with its own names for these */
#define SDL_SetError(...) 0
#define stbi__is_16_main(s) 0
#define stbi__info_main(...) 0
#define stbi__load_and_postprocess_16bit(...) 0
#define Uint8 uint8_t
#define Uint16 uint16_t
#define Sint16 int16_t
#define Uint32 uint32_t
#define Sint32 int32_t
#define SDL_MAX_SINT32 0x7FFFFFFF
#define SDL_MIN_SINT32 (-0x7FFFFFFF - 1)
#define SDL_MAX_UINT32 0xFFFFFFFFu
#define SDL_MAX_SINT16 0x7FFF
#define SDL_MIN_SINT16 (-0x8000)
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
static int clamp(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* --- pixels ------------------------------------------------------------------------------- */
static void dxt5(const u8 *b, u8 o[16][4]) {
    int a[8] = { b[0], b[1] }, c[4][3];
    if (a[0] > a[1]) for (int i = 1; i < 7; i++) a[i + 1] = ((7 - i) * a[0] + i * a[1]) / 7;
    else { for (int i = 1; i < 5; i++) a[i + 1] = ((5 - i) * a[0] + i * a[1]) / 5; a[6] = 0; a[7] = 255; }
    u64 ab = 0;
    for (int i = 0; i < 6; i++) ab |= (u64)b[2 + i] << 8 * i;
    const u32 cc[2] = { b[8] | (u32)b[9] << 8, b[10] | (u32)b[11] << 8 }, ci = b[12] | (u32)b[13] << 8 | (u32)b[14] << 16 | (u32)b[15] << 24;
    for (int i = 0; i < 2; i++) {
        const int r = cc[i] >> 11, g = cc[i] >> 5 & 63, l = cc[i] & 31;
        c[i][0] = r << 3 | r >> 2; c[i][1] = g << 2 | g >> 4; c[i][2] = l << 3 | l >> 2;
    }
    for (int k = 0; k < 3; k++) { c[2][k] = (2 * c[0][k] + c[1][k]) / 3; c[3][k] = (c[0][k] + 2 * c[1][k]) / 3; }
    for (int i = 0; i < 16; i++) {
        for (int k = 0; k < 3; k++) o[i][k] = (u8)c[ci >> 2 * i & 3][k];
        o[i][3] = (u8)a[ab >> 3 * i & 7];
    }
}
/* half the size; see-through pixels count less for the colour */
static u8 *half(const u8 *a, int w, int h, int *nw, int *nh) {
    *nw = w > 1 ? w / 2 : 1; *nh = h > 1 ? h / 2 : 1;
    u8 *o = job_malloc((size_t)*nw * (size_t)*nh * 4);
    if (!o) return NULL;
    for (int y = 0; y < *nh; y++) for (int x = 0; x < *nw; x++) {
        int s[3] = { 0 }, W = 0, A = 0;
        for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {
            const int xx = 2 * x + i < w ? 2 * x + i : w - 1, yy = 2 * y + j < h ? 2 * y + j : h - 1;
            const u8 *q = a + ((size_t)yy * (size_t)w + (size_t)xx) * 4;
            const int al = q[3] + 1;
            W += al; A += q[3];
            for (int k = 0; k < 3; k++) s[k] += q[k] * al;
        }
        u8 *d = o + ((size_t)y * (size_t)*nw + (size_t)x) * 4;
        for (int k = 0; k < 3; k++) d[k] = (u8)((s[k] + W / 2) / W);
        d[3] = (u8)((A + 2) / 4);
    }
    return o;
}

/* --- ETC2 colour: 4x4 pixels in two halves, each a colour and one of 8 tables of brightness steps ------------ */
static const int STEP[8][2] = { { 2, 8 }, { 5, 17 }, { 9, 29 }, { 13, 42 }, { 18, 60 }, { 24, 80 }, { 33, 106 }, { 47, 183 } };
typedef struct { int r[8], g[8], b[8], w[8]; } Half;
static int half_error(const Half *p, const int base[3], int limit, int *tab, u32 *sel) {
    int best = limit, far = 0, first = 0;
    /* only the tables whose large step is about as far as the brightest or darkest pixel is from the colour */
    const int mid = 3 * base[0] + 6 * base[1] + base[2];
    for (int i = 0; i < 8; i++) { const int d = abs(3 * p->r[i] + 6 * p->g[i] + p->b[i] - mid); if (d > far) far = d; }
    while (first < 7 && STEP[first][1] * 10 < far) first++;
    const int last = first < 7 ? first + 1 : 7;
    for (int t = first > 2 ? first - 2 : 0; t <= last; t++) {
        const int m[4] = { STEP[t][0], STEP[t][1], -STEP[t][0], -STEP[t][1] };
        int e[4][8], lo[8], sum = 0;
        for (int k = 0; k < 4; k++) {
            const int r = clamp(base[0] + m[k]), g = clamp(base[1] + m[k]), b = clamp(base[2] + m[k]);
            for (int i = 0; i < 8; i++) {
                const int dr = r - p->r[i], dg = g - p->g[i], db = b - p->b[i];
                e[k][i] = (3 * dr * dr + 6 * dg * dg + db * db) * p->w[i];
            }
        }
        for (int i = 0; i < 8; i++) { const int a = e[0][i] < e[1][i] ? e[0][i] : e[1][i], b = e[2][i] < e[3][i] ? e[2][i] : e[3][i]; lo[i] = a < b ? a : b; }
        for (int i = 0; i < 8; i++) sum += lo[i];
        if (sum >= best) continue;
        best = sum; *tab = t; *sel = 0;
        for (int i = 0; i < 8; i++) *sel |= (u32)(e[0][i] == lo[i] ? 0 : e[1][i] == lo[i] ? 1 : e[2][i] == lo[i] ? 2 : 3) << 2 * i;
    }
    return best;
}
#define NONE 0x7FFFFFFF
typedef struct { int q[2][3], tab[2]; u32 sel[2]; int err[2]; } Way;
/* base colours near the average of the half: from..to of the list NEAR */
static void try_half(const Half *p, const float *avg, int diff, int h, int from, int to, Way *w) {
    static const int NEAR[7][3] = { { 0, 0, 0 }, { 1, 1, 1 }, { -1, -1, -1 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, -1, 0 } };
    const int mx = diff ? 31 : 15;
    for (int t = from; t < to && w->err[h]; t++) {
        int c[3], b[3], bad = 0, tab = 0;
        u32 sel = 0;
        for (int k = 0; k < 3; k++) {
            c[k] = (int)(avg[k] * (float)mx / 255 + .5f) + NEAR[t][k];
            if (c[k] < 0 || c[k] > mx) bad = 1;
            if (diff && h) { const int d = c[k] - w->q[0][k]; if (d < -4) c[k] = w->q[0][k] - 4; if (d > 3) c[k] = w->q[0][k] + 3; }
            b[k] = diff ? c[k] * 8 | c[k] >> 2 : c[k] * 17;  /* * 8: the same bits as << 3, also below 0 */
        }
        if (bad) continue;
        const int e = half_error(p, b, w->err[h], &tab, &sel);
        if (e < w->err[h]) { w->err[h] = e; memcpy(w->q[h], c, sizeof c); w->tab[h] = tab; w->sel[h] = sel; }
    }
}
static void etc(const u8 p[16][4], int quick, u8 *o) {
    Half hp[2][2];
    float avg[2][2][3];
    Way best = { .err = { NONE / 2, NONE / 2 } };
    int bf = 0, bd = 0;
    for (int fl = 0; fl < (quick ? 1 : 2); fl++) {
        int n[2] = { 0, 0 };
        for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) {  /* column by column, as ETC counts them */
            const int h = fl ? y >> 1 : x >> 1, i = n[h]++;
            const u8 *q = p[y * 4 + x];
            hp[fl][h].r[i] = q[0]; hp[fl][h].g[i] = q[1]; hp[fl][h].b[i] = q[2]; hp[fl][h].w[i] = q[3] + 1;
        }
        for (int h = 0; h < 2; h++) {
            float s[3] = { 0, 0, 0 }, w = 0;
            for (int i = 0; i < 8; i++) { const float a = (float)hp[fl][h].w[i]; w += a; s[0] += a * (float)hp[fl][h].r[i]; s[1] += a * (float)hp[fl][h].g[i]; s[2] += a * (float)hp[fl][h].b[i]; }
            for (int k = 0; k < 3; k++) avg[fl][h][k] = s[k] / w;
        }
        for (int d = quick; d < 2; d++) {
            Way w = { .err = { NONE, NONE } };
            for (int h = 0; h < 2; h++) try_half(&hp[fl][h], avg[fl][h], d, h, 0, 1, &w);
            if ((int64_t)w.err[0] + w.err[1] < (int64_t)best.err[0] + best.err[1]) { best = w; bf = fl; bd = d; }
        }
    }
    if (!quick) {  /* only the best of the four ways is worked out further */
        Way w = best;
        try_half(&hp[bf][0], avg[bf][0], bd, 0, 1, 7, &w);
        if (bd && memcmp(w.q[0], best.q[0], sizeof w.q[0])) w.err[1] = NONE;  /* the second colour hangs on the first */
        try_half(&hp[bf][1], avg[bf][1], bd, 1, w.err[1] == NONE ? 0 : 1, 7, &w);
        if ((int64_t)w.err[0] + w.err[1] < (int64_t)best.err[0] + best.err[1]) best = w;
    }
    u32 hi = 0, lo = 0;
    for (int k = 0; k < 3; k++) {
        const int s = 24 - 8 * k;
        hi |= bd ? (u32)best.q[0][k] << (s + 3) | (u32)((best.q[1][k] - best.q[0][k]) & 7) << s : (u32)best.q[0][k] << (s + 4) | (u32)best.q[1][k] << s;
    }
    hi |= (u32)best.tab[0] << 5 | (u32)best.tab[1] << 2 | (u32)bd << 1 | (u32)bf;
    int n[2] = { 0, 0 };
    for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) {
        const int h = bf ? y >> 1 : x >> 1, bit = x * 4 + y;
        const u32 k = best.sel[h] >> 2 * n[h]++ & 3;
        lo |= (k >> 1) << (16 + bit) | (k & 1) << bit;
    }
    for (int i = 0; i < 4; i++) { o[i] = (u8)(hi >> (24 - 8 * i)); o[4 + i] = (u8)(lo >> (24 - 8 * i)); }
}

/* --- EAC: the see-through part ----------------------------------------------------------------- */
static const signed char EA[16][8] = {
    { -3, -6, -9, -15, 2, 5, 8, 14 }, { -3, -7, -10, -13, 2, 6, 9, 12 }, { -2, -5, -8, -13, 1, 4, 7, 12 }, { -2, -4, -6, -13, 1, 3, 5, 12 },
    { -3, -6, -8, -12, 2, 5, 7, 11 }, { -3, -7, -9, -11, 2, 6, 8, 10 }, { -4, -7, -8, -11, 3, 6, 7, 10 }, { -3, -5, -8, -11, 2, 4, 7, 10 },
    { -2, -6, -8, -10, 1, 5, 7, 9 }, { -2, -5, -8, -10, 1, 4, 7, 9 }, { -2, -4, -8, -10, 1, 3, 7, 9 }, { -2, -5, -7, -10, 1, 4, 6, 9 },
    { -3, -4, -7, -10, 2, 3, 6, 9 }, { -1, -2, -3, -10, 0, 1, 2, 9 }, { -4, -6, -8, -9, 3, 5, 7, 8 }, { -3, -5, -7, -9, 2, 4, 6, 8 } };
static int eac_error(const int16_t a[16], int base, int mul, int t) {
    int16_t lo[16];
    int e = 0;
    for (int i = 0; i < 16; i++) lo[i] = 0x7FFF;
    for (int k = 0; k < 8; k++) {
        const int16_t v = (int16_t)clamp(base + EA[t][k] * mul);
        for (int i = 0; i < 16; i++) { int16_t d = (int16_t)(v - a[i]); d = (int16_t)(d < 0 ? -d : d); lo[i] = d < lo[i] ? d : lo[i]; }
    }
    for (int i = 0; i < 16; i++) e += lo[i] * lo[i];
    return e;
}
static void eac(const u8 p[16][4], int mn, int mx, u8 *o) {
    u64 v = 0;
    if (mn == mx) {
        o[0] = (u8)mn; o[1] = 0x10 | 13;  /* table 13 has a 0 at place 4 */
        for (int i = 0; i < 16; i++) v = v << 3 | 4;
        for (int i = 0; i < 6; i++) o[2 + i] = (u8)(v >> (40 - 8 * i));
        return;
    }
    int16_t a[16];
    for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) a[x * 4 + y] = p[y * 4 + x][3];
    int top[3] = { 0, 0, 0 }, te[3] = { NONE, NONE, NONE }, best = NONE, bb = 0, bm = 1, bt = 0;
    for (int t = 0; t < 16; t++) {
        const int r = EA[t][7] - EA[t][3];
        int m = (mx - mn + r / 2) / r;
        m = m < 1 ? 1 : m > 15 ? 15 : m;
        int e = eac_error(a, clamp(mn - EA[t][3] * m), m, t), at = t;
        for (int k = 0; k < 3; k++) if (e < te[k]) { const int x = te[k], y = top[k]; te[k] = e; top[k] = at; e = x; at = y; }
    }
    for (int j = 0; j < 3 && best; j++) {  /* the three best tables, a little around it */
        const int t = top[j], r = EA[t][7] - EA[t][3], m0 = (mx - mn + r - 1) / r;
        for (int m = m0 > 1 ? m0 - 1 : 1; m <= m0 + 1 && m < 16; m++) for (int s = -1; s <= 1; s++) {
            const int b = clamp(mn - EA[t][3] * m + s * m / 2), e = eac_error(a, b, m, t);
            if (e < best) { best = e; bb = b; bm = m; bt = t; }
        }
    }
    for (int i = 0; i < 16; i++) {
        int be = NONE, bk = 0;
        for (int k = 0; k < 8; k++) { const int d = abs(clamp(bb + EA[bt][k] * bm) - a[i]); if (d < be) be = d, bk = k; }
        v = v << 3 | (u64)bk;
    }
    o[0] = (u8)bb; o[1] = (u8)(bm << 4 | bt);
    for (int i = 0; i < 6; i++) o[2 + i] = (u8)(v >> (40 - 8 * i));
}

/* --- the pack ----------------------------------------------------------------------------------- */
typedef struct {  /* a picture file; several textures may use the same one */
    char *name;
    int64_t size, mtime, ctime;  /* size -1: not there; -2: there, but a link or not a file, so not used */
    int64_t jm, jc;              /* the times its record in the list has */
    u64 hash, off;               /* of the file; its place in the result */
    u32 w, h, kind, bytes;       /* bytes 0: left out; kind 3 then: too large for the memory (w: the memory in MB) */
    int have;                    /* 1 done, 2 done if its contents are the same, 0 to do */
} Pic;
typedef struct { u32 name; int pic; } Tex;
static Pic *g_pic;
static Tex *g_tex;
static int g_npic, g_ntex, g_cap = 512, g_verify;
static u64 g_ini, g_state;
#define MAGIC 0x31585441u
#define DATA (1u << 20)                    /* where the textures start: room for the table before it */
#define MAX_TEX ((DATA - 16) / 24)         /* textures the table has room for */
#define KIND_BIG 3u
static const char *g_dir;
static int g_root = -1;
static char g_out[900], g_part[920], g_lout[920], g_lpart[940];
static const char *g_status;
static u64 g_budget;                       /* bytes of pictures being worked on at once */

static u64 fnv(u64 h, const void *p, size_t n) { const u8 *b = p; for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull; return h; }
#define FNV0 0xCBF29CE484222325ull
static void status(const char *what, const char *t) {
    char tmp[1000];
    if (!g_status) return;
    snprintf(tmp, sizeof tmp, "%s.tmp", g_status);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "%s\t%s\n", what, t);
    if (!fclose(f)) rename(tmp, g_status);
}
static int fail(const char *t) { fprintf(stderr, "%s\n", t); status("failed", t); return 1; }
/* the first 100 notes in full, the rest counted */
static int g_noted, g_unshown;
static void note(const char *what, const char *name) {
    if (g_noted++ < 100) fprintf(stderr, "left out, %s: %s\n", what, name);
    else g_unshown++;
}

static int by_name(const void *a, const void *b) { return strcmp(((const Pic *)a)->name, ((const Pic *)b)->name); }
static int by_tex(const void *a, const void *b) {
    const Tex *x = a, *y = b;
    return x->name != y->name ? (x->name < y->name ? -1 : 1) : (x->pic > y->pic) - (x->pic < y->pic);
}
static Pic *find(const char *name) { const Pic k = { .name = (char *)name }; return g_npic ? bsearch(&k, g_pic, (size_t)g_npic, sizeof k, by_name) : NULL; }
static int64_t ns(struct timespec t) { return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec; }

/* textures.ini: "address, palette and picture = file"; only the last 8 digits, the picture, name a texture here */
static const char *read_ini(void) {
    static char msg[300];
    char l[TP_LINE];
    if ((g_root = open(g_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC)) < 0) return "The texture pack's folder could not be opened.";
    const int fd = tp_open(g_root, "textures.ini");
    FILE *f = fd >= 0 ? fdopen(fd, "rb") : NULL;
    if (!f) { if (fd >= 0) close(fd); return "There is no textures.ini in the texture pack."; }
    TpIni st = { 0 };
    u32 *name = NULL;
    char **file = NULL;
    int n = 0, cap = 0;
    g_ini = fnv(FNV0, &g_cap, sizeof g_cap);
    while (tp_getline(f, l, sizeof l, &st)) {
        g_ini = fnv(g_ini, l, strlen(l));
        u32 nm;
        char *v;
        if (!tp_ini_line(&st, l, &nm, &v)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 1024;
            u32 *a = realloc(name, (size_t)cap * sizeof *a);
            if (a) name = a;
            char **b = a ? realloc(file, (size_t)cap * sizeof *b) : NULL;
            if (b) file = b;
            if (!a || !b) { fclose(f); return "Not enough memory for the texture pack."; }
        }
        name[n] = nm;
        if (!(file[n++] = strdup(v))) { fclose(f); return "Not enough memory for the texture pack."; }
    }
    const int bad_read = ferror(f);
    fclose(f);
    if (bad_read) return "The texture pack's textures.ini could not be read.";
    if (st.bad) fprintf(stderr, "textures.ini: %u lines left out (too long or not understood)\n", st.bad);
    if (st.over) fprintf(stderr, "textures.ini: %u textures past the first %d left out\n", st.over, TP_MAX_LINES);
    const char *why = tp_ini_problem(&st, (unsigned)n);
    if (why) return why;
    /* a name that comes twice: the last one counts, as in PPSSPP (sorted stably by the line it is on) */
    Tex *t = malloc((size_t)n * sizeof *t);
    if (!t) return "Not enough memory for the texture pack.";
    for (int i = 0; i < n; i++) t[i] = (Tex){ name[i], i };
    qsort(t, (size_t)n, sizeof *t, by_tex);
    g_tex = t;
    for (int i = 0; i < n;) {
        int j = i, last = t[i].pic;
        while (j < n && t[j].name == t[i].name) { if (t[j].pic > last) last = t[j].pic; j++; }
        g_tex[g_ntex++] = (Tex){ t[i].name, last };
        i = j;
    }
    if (g_ntex > (int)MAX_TEX) {
        snprintf(msg, sizeof msg, "This texture pack has %d textures: at most %u fit in one converted pack.", g_ntex, (unsigned)MAX_TEX);
        return msg;
    }
    if (!(g_pic = calloc((size_t)g_ntex, sizeof *g_pic))) return "Not enough memory for the texture pack.";
    for (int i = 0; i < g_ntex; i++) g_pic[i].name = file[g_tex[i].pic];
    qsort(g_pic, (size_t)g_ntex, sizeof *g_pic, by_name);
    for (int i = 0; i < g_ntex; i++) if (!g_npic || strcmp(g_pic[i].name, g_pic[g_npic - 1].name)) g_pic[g_npic++] = g_pic[i];
    for (int i = 0; i < g_ntex; i++) g_tex[i].pic = (int)(find(file[g_tex[i].pic]) - g_pic);
    free(name); free(file);
    int there = 0;
    g_state = FNV0;
    for (int i = 0; i < g_npic; i++) {
        Pic *p = &g_pic[i];
        struct stat s;
        if (tp_stat(g_root, p->name, &s)) {
            if (errno != ENOENT && errno != ENOTDIR && errno != ELOOP && errno != EACCES) {
                snprintf(msg, sizeof msg, "A picture of the texture pack could not be looked at (%s): %.200s", strerror(errno), p->name);
                return msg;
            }
            p->size = errno == ENOENT || errno == ENOTDIR ? -1 : -2;
        } else if (!S_ISREG(s.st_mode)) p->size = -2;
        else { p->size = s.st_size; p->mtime = ns(s.st_mtim); p->ctime = ns(s.st_ctim); there++; }
        /* what the pack looks like now: a picture gone, back, or changed makes it different */
        g_state = fnv(g_state, p->name, strlen(p->name) + 1);
        g_state = fnv(g_state, &p->size, sizeof p->size);
        g_state = fnv(g_state, &p->mtime, sizeof p->mtime);
        g_state = fnv(g_state, &p->ctime, sizeof p->ctime);
    }
    return there ? NULL : "The pictures named in textures.ini are missing from the texture pack.";
}

/* --- the lists ---------------------------------------------------------------------------------
 * "aether-list 2 LARGEST_SIZE GENERATION", then one line for each picture that is done,
 * "size mtime ctime hash width height kind bytes place name" (times in ns), and "done INI STATE" once the file
 * has its table. The first version ("aether-list 1", times in seconds, no generation) is still read. */
typedef struct { int ok, ver, cap, done; u32 gen; } Head;
static Head list_head(const char *path) {
    Head h = { 0 };
    char l[200];
    FILE *f = fopen(path, "rb");
    if (!f) return h;
    if (fgets(l, sizeof l, f)) {
        if (sscanf(l, "aether-list 2 %d %" SCNx32, &h.cap, &h.gen) == 2) h.ok = 1, h.ver = 2;
        else if (sscanf(l, "aether-list 1 %d", &h.cap) == 1) h.ok = 1, h.ver = 1;
    }
    fclose(f);
    return h;
}
/* the entries of the list at PATH for a file of FILE_SIZE bytes; returns 1 when the last line says its table is
 * there for this textures.ini and these pictures. *end: where its last picture ends */
static int list_read(const char *path, const Head *hd, u64 file_size, u64 *end) {
    char l[TP_LINE + 200];
    int done = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (!fgets(l, sizeof l, f)) { fclose(f); return 0; }
    const u32 big_mb = (u32)(g_budget >> 20);
    while (fgets(l, sizeof l, f)) {
        Pic p = { 0 };
        int at = 0, got;
        size_t k = strlen(l);
        if (!k || l[k - 1] != '\n') break;  /* the power went off here */
        l[k - 1] = 0;
        u64 ini, state;
        if (hd->ver == 2 && sscanf(l, "done %" SCNx64 " %" SCNx64, &ini, &state) == 2) { done = ini == g_ini && state == g_state; continue; }
        if (!strncmp(l, "done ", 5)) { done = 0; continue; }  /* the first version's: without the pictures' state */
        done = 0;
        if (hd->ver == 2)
            got = sscanf(l, "%" SCNd64 " %" SCNd64 " %" SCNd64 " %" SCNx64 " %u %u %u %u %" SCNu64 " %n",
                         &p.size, &p.mtime, &p.ctime, &p.hash, &p.w, &p.h, &p.kind, &p.bytes, &p.off, &at) >= 9;
        else
            got = sscanf(l, "%" SCNd64 " %" SCNd64 " %" SCNx64 " %u %u %u %u %" SCNu64 " %n",
                         &p.size, &p.mtime, &p.hash, &p.w, &p.h, &p.kind, &p.bytes, &p.off, &at) >= 8;
        if (!got || !at || p.size < 0) continue;
        if (p.bytes) {  /* only what is really there, of the size its picture needs */
            const u32 levels = p.kind >> 8, a = p.kind & 255;
            if ((a != 1 && a != 2) || !p.w || !p.h || p.w > (u32)g_cap || p.h > (u32)g_cap || levels != tp_levels(p.w, p.h) ||
                p.bytes != tp_etc_bytes(p.w, p.h, levels, a == 2) || p.off < DATA || p.off > file_size || p.bytes > file_size - p.off) continue;
        } else if (p.kind && p.kind != KIND_BIG) continue;
        Pic *q = find(l + at);
        if (!q) continue;
        q->have = 0;
        if (q->size != p.size) continue;
        if (hd->ver == 1) {
            /* seconds only; a picture left out then may have failed to read: it is tried again */
            if (!p.bytes || q->mtime / 1000000000 != p.mtime) continue;
            q->have = 1; q->jm = q->mtime; q->jc = q->ctime;
        } else {
            if (!p.bytes && p.kind == KIND_BIG && p.w < big_mb) continue;  /* more memory now: tried again */
            q->have = q->mtime == p.mtime && q->ctime == p.ctime ? 1 : 2;  /* 2: a time differs; the contents decide */
            q->jm = p.mtime; q->jc = p.ctime;
        }
        q->hash = p.hash; q->w = p.w; q->h = p.h; q->kind = p.kind; q->bytes = p.bytes; q->off = p.off;
        if (p.bytes && p.off + p.bytes > *end) *end = p.off + p.bytes;
    }
    fclose(f);
    return done;
}

static int g_fd = -1, g_next, g_left, g_new;
static FILE *g_log;
static u64 g_end = DATA, g_todo, g_did;
static int g_error, g_pct = -1;
static char g_error_name[300];
static volatile sig_atomic_t g_stop;
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER, g_mem = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_mem_c = PTHREAD_COND_INITIALIZER;
static u64 g_reserved;
static void on_stop(int s) { (void)s; g_stop = 1; }
/* for tests/hdpack only: AETHER_HDPACK_TEST_CRASH=POINT ends the program there at once, as a power cut would;
 * AETHER_HDPACK_TEST_FAIL=read:NAME or alloc:NAME makes that picture fail to read, or to get memory */
static void crash_point(const char *point) {
    const char *e = getenv("AETHER_HDPACK_TEST_CRASH");
    if (e && !strcmp(e, point)) _exit(99);
}
static int test_fail(const char *what, const char *name) {
    const char *e = getenv("AETHER_HDPACK_TEST_FAIL");
    const size_t k = strlen(what);
    return e && !strncmp(e, what, k) && e[k] == ':' && !strcmp(e + k + 1, name);
}

static void list_line(FILE *f, const Pic *p) {
    fprintf(f, "%" PRId64 " %" PRId64 " %" PRId64 " %" PRIx64 " %u %u %u %u %" PRIu64 " %s\n",
            p->size, p->jm, p->jc, p->hash, p->w, p->h, p->kind, p->bytes, p->off, p->name);
}
/* the textures written so far are safely on the card before the list names them */
static int g_wait[64], g_nwait;
static void list_flush(void) {
    if (!g_nwait) return;
    if (fdatasync(g_fd)) { g_error = errno; return; }
    for (int i = 0; i < g_nwait; i++) list_line(g_log, &g_pic[g_wait[i]]);
    g_nwait = 0;
    if (fflush(g_log) || fdatasync(fileno(g_log))) g_error = errno;
}
static int pwrite_all(int fd, const void *d, size_t n, u64 off) {
    for (size_t k = 0; k < n;) {
        const ssize_t r = pwrite(fd, (const char *)d + k, n - k, (off_t)(off + k));
        if (r > 0) k += (size_t)r;
        else if (r < 0 && errno == EINTR) continue;
        else { if (!r) errno = ENOSPC; return -1; }
    }
    return 0;
}
static int sync_dir_of(const char *path) {  /* a folder that cannot be synced (some file systems) is fine */
    char d[1000];
    snprintf(d, sizeof d, "%s", path);
    char *s = strrchr(d, '/');
    if (s) { if (s == d) s[1] = 0; else *s = 0; } else strcpy(d, ".");
    const int fd = open(d, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return 0;
    const int r = fsync(fd), e = errno;
    close(fd);
    return r && e != EINVAL && e != EROFS && e != ENOTSUP ? -1 : 0;
}

/* --- memory: what is reserved for the pictures being worked on --------------------------------- */
static int reserve(u64 n) {  /* 1: reserved; 0: more than the whole budget; -1: stopped while waiting */
    if (n > g_budget) return 0;
    pthread_mutex_lock(&g_mem);
    while (g_reserved + n > g_budget && !g_stop && !__atomic_load_n(&g_error, __ATOMIC_RELAXED)) {
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_nsec += 200000000;
        if (t.tv_nsec >= 1000000000) { t.tv_sec++; t.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&g_mem_c, &g_mem, &t);
    }
    const int ok = g_reserved + n <= g_budget;
    if (ok) g_reserved += n;
    pthread_mutex_unlock(&g_mem);
    return ok ? 1 : -1;
}
static void release(u64 n) {
    if (!n) return;
    pthread_mutex_lock(&g_mem);
    g_reserved -= n;
    pthread_cond_broadcast(&g_mem_c);
    pthread_mutex_unlock(&g_mem);
}

/* all levels of a picture from its pixels (which it frees); NULL: out of its memory */
static u8 *convert(Pic *p, u8 *a, int w, int h, int opaque) {
    while (a && (w > g_cap || h > g_cap)) { int nw, nh; u8 *q = half(a, w, h, &nw, &nh); job_free(a); a = q; w = nw; h = nh; }
    if (!a) return NULL;
    const size_t bs = opaque ? 8 : 16;
    const u32 levels = tp_levels((u32)w, (u32)h);
    const size_t total = (size_t)tp_etc_bytes((u32)w, (u32)h, levels, !opaque);
    p->w = (u32)w; p->h = (u32)h; p->kind = (opaque ? 1u : 2u) | levels << 8; p->bytes = (u32)total;
    u8 *out = job_malloc(total), *q = out;
    for (u32 l = 0; out && a && l < levels; l++) {
        for (int y = 0; y < h; y += 4) for (int x = 0; x < w; x += 4, q += bs) {
            u8 b[16][4];
            int mn = 255, mx = 0;
            for (int i = 0; i < 16; i++) {
                const int xx = x + i % 4 < w ? x + i % 4 : w - 1, yy = y + i / 4 < h ? y + i / 4 : h - 1;
                memcpy(b[i], a + ((size_t)yy * (size_t)w + (size_t)xx) * 4, 4);
                if (b[i][3] < mn) mn = b[i][3];
                if (b[i][3] > mx) mx = b[i][3];
            }
            if (!opaque) eac(b, mn, mx, q);
            etc(b, !mx, opaque ? q : q + 8);  /* nothing to see: its colour only blends into the edge next to it */
        }
        if (l + 1 == levels) break;
        int nw, nh;
        u8 *z = half(a, w, h, &nw, &nh);
        job_free(a); a = z; w = nw; h = nh;
    }
    if (!a) { job_free(out); out = NULL; }
    job_free(a);
    return out;
}

enum { J_OK, J_OMIT, J_BIG, J_RETRY, J_STOP };
static const int64_t MB = 1 << 20;
/* One picture: its header first, then the memory it needs, then the file, the pixels and the ETC2 levels.
 * *out: those levels (NULL when its contents are the same as before: *same). *res: the memory reserved, released
 * by the caller once *out is freed. *why: the reason for J_OMIT, *err: the errno of J_RETRY. */
static int job(Pic *p, u8 **out, int *same, u64 *res, const char **why, int *err) {
    *out = NULL; *same = 0; *res = 0; *err = 0;
    const int fd = tp_open(g_root, p->name);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) { *why = "not in the pack"; return J_OMIT; }
        if (errno == ELOOP || errno == EACCES) { *why = "a link or not readable"; return J_OMIT; }
        *err = errno; return J_RETRY;
    }
    struct stat st;
    u8 head[128];
    int r = J_OMIT;
    u8 *d = NULL, *a = NULL;
    if (fstat(fd, &st)) { *err = errno; close(fd); return J_RETRY; }
    if (st.st_size != p->size || ns(st.st_mtim) != p->mtime) { close(fd); *err = EAGAIN; *why = "changed while converting"; return J_RETRY; }
    const u64 n = (u64)st.st_size, wide = (u64)g_cap * (u64)g_cap;
    const int dds = !strcasecmp(p->name + strlen(p->name) - 4, ".dds");
    u32 w = 0, h = 0, depth = 0, ch = 0;
    u64 from = 0, bytes = n, est;
    *why = dds ? "not a DXT5 .dds it can read" : "not a .png it can read";
    if (n < (dds ? 128u : 33u) || tp_pread_all(fd, head, dds ? 128 : 33, 0)) {
        if (n >= (dds ? 128u : 33u)) { *err = errno; r = J_RETRY; }
        goto end;
    }
    const u64 enc = wide * 4 * 2 + wide * 2 + MB;  /* the largest level, a smaller copy and the ETC2 levels */
    if (dds) {
        if (!tp_dds_level(head, n, (u32)g_cap, &from, &bytes, &w, &h)) goto end;
        const u64 px = (u64)w * h * 4;
        est = (bytes + px > px + px / 4 ? bytes + px : px + px / 4) + enc;
    } else {
        if (!tp_png_header(head, n, &w, &h, &depth, &ch)) goto end;
        const u64 px = (u64)w * h * 4, raw = (u64)h * (1 + ((u64)w * ch * depth + 7) / 8), o = px * (depth == 16 ? 2 : 1);
        u64 dec = 3 * n + raw;  /* stb_image: the compressed data growing, the rows, the picture, a converted copy */
        if (raw + o > dec) dec = raw + o;
        if (o + px > dec) dec = o + px;
        est = n + dec + enc;
    }
    if ((r = reserve(est)) <= 0) { r = r ? J_STOP : J_BIG; goto end; }
    *res = est;
    t_cap = est; t_used = 0; t_refused = t_oom = 0;
    r = J_OMIT;
    if (!(d = job_malloc(dds ? (size_t)bytes : (size_t)n))) goto nomem;
    if (test_fail("read", p->name)) { *err = EIO; r = J_RETRY; goto end; }
    if (tp_pread_all(fd, d, dds ? (size_t)bytes : (size_t)n, from)) { *err = errno; r = J_RETRY; goto end; }
    if (test_fail("alloc", p->name)) { t_oom = 1; goto nomem; }
    /* a .dds counts by its header and the level it uses */
    const u64 hash = dds ? fnv(fnv(FNV0, head, 128), d, (size_t)bytes) : fnv(FNV0, d, (size_t)n);
    if (p->have == 2 && hash == p->hash) { *same = 1; r = J_OK; goto end; }
    p->hash = hash;
    int opaque = 1, iw = (int)w, ih = (int)h;
    if (dds) {
        if (!(a = job_malloc((size_t)w * h * 4))) goto nomem;
        const u8 *o = d;
        for (u32 y = 0; y < h; y += 4) for (u32 x = 0; x < w; x += 4, o += 16) {
            u8 b[16][4];
            dxt5(o, b);
            for (u32 i = 0; i < 16; i++) if (y + i / 4 < h && x + i % 4 < w) {
                memcpy(a + ((size_t)(y + i / 4) * w + x + i % 4) * 4, b[i], 4);
                if (b[i][3] != 255) opaque = 0;
            }
        }
    } else {
        int c;
        a = stbi_load_from_memory(d, (int)n, &iw, &ih, &c, 4);
        if (!a) { if (t_refused || t_oom) goto nomem; goto end; }
        if ((u32)iw != w || (u32)ih != h) goto end;
        for (size_t i = 0; i < (size_t)iw * (size_t)ih; i++) if (a[i * 4 + 3] != 255) { opaque = 0; break; }
    }
    job_free(d); d = NULL;
    *out = convert(p, a, iw, ih, opaque);
    a = NULL;
    if (!*out) goto nomem;
    r = J_OK;
    goto end;
nomem:
    /* over what it reserved: the estimate was too low for this one, which is then too large for this memory */
    if (t_oom && !t_refused) { *err = ENOMEM; r = J_RETRY; } else r = J_BIG;
end:
    job_free(a); job_free(d);
    close(fd);
    return r;
}
static void progress(void) {  /* when the percentage changes */
    const int pct = (int)(g_todo ? g_did * 99 / g_todo : 99);
    if (pct == g_pct) return;
    g_pct = pct;
    char t[16];
    snprintf(t, sizeof t, "%d", pct);
    status(t, "Converting the HD textures");
}
static void *worker(void *u) {
    (void)u;
    for (;;) {
        pthread_mutex_lock(&g_m);
        while (g_next < g_npic && (g_pic[g_next].have == 1 || g_pic[g_next].size < 0)) g_next++;
        const int at = g_stop || g_error || g_next >= g_npic ? -1 : g_next++;
        pthread_mutex_unlock(&g_m);
        if (at < 0) return NULL;
        Pic *p = &g_pic[at];
        u8 *out = NULL;
        int same, err;
        u64 res;
        const char *why = NULL;
        const int r = job(p, &out, &same, &res, &why, &err);
        pthread_mutex_lock(&g_m);
        if (r == J_RETRY && !g_error && !g_stop) {
            g_error = err ? err : EIO;
            snprintf(g_error_name, sizeof g_error_name, "%s%s%s", p->name, why ? ": " : "", why ? why : "");
        }
        if (r == J_OK && out && !g_error) {
            p->off = (g_end + 4095) & ~4095ull;
            if (pwrite_all(g_fd, out, p->bytes, p->off)) g_error = errno;
            else g_end = p->off + p->bytes;
        }
        if (r == J_OMIT || r == J_BIG) {
            p->bytes = 0; p->off = 0; p->h = 0;
            p->kind = r == J_BIG ? KIND_BIG : 0;
            p->w = r == J_BIG ? (u32)(g_budget >> 20) : 0;
            if (r == J_BIG) p->hash = 0;
            note(r == J_BIG ? "too large for this handheld's memory (convert the pack on a PC)" : why, p->name);
        }
        if ((r == J_OK || r == J_OMIT || r == J_BIG) && !g_error) {
            p->jm = p->mtime; p->jc = p->ctime;
            p->have = 1; g_new += !same;
            g_wait[g_nwait++] = at;
            if (g_nwait == 32) list_flush();
            g_did += (u64)p->size; g_left--;
            progress();
        }
        pthread_mutex_unlock(&g_m);
        t_cap = res;  /* its own allocator frees what it made */
        job_free(out);
        release(res);
    }
}

static int read_head(const char *path, u32 hd[4], u64 *size) {
    struct stat st;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    memset(hd, 0, 16);
    if (fd < 0) return 0;
    const int ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && !tp_pread_all(fd, hd, 16, 0);
    *size = ok ? (u64)st.st_size : 0;
    close(fd);
    return ok;
}
static u32 new_generation(void) {
    u32 g = 0;
    const int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { if (read(fd, &g, sizeof g) != sizeof g) g = 0; close(fd); }
    if (!g) g = (u32)time(NULL) ^ (u32)getpid() << 16;
    return g ? g : 1;
}
/* memory for the pictures worked on at once: AETHER_HDPACK_MEMORY_MB, else by the handheld's memory */
static u64 memory_budget(void) {
    const char *e = getenv("AETHER_HDPACK_MEMORY_MB");
    if (e && atoll(e) > 0) return (u64)atoll(e) << 20;
    u64 total = 0;
    FILE *f = fopen("/proc/meminfo", "r");
    char l[200];
    while (f && fgets(l, sizeof l, f)) { unsigned long long kb; if (sscanf(l, "MemTotal: %llu kB", &kb) == 1) total = (u64)kb << 10; }
    if (f) fclose(f);
    if (!total) return 224ull << 20;
    if (total <= (1280ull << 20)) return 224ull << 20;   /* 1 GB handhelds */
    if (total <= (2560ull << 20)) return 448ull << 20;   /* 2 GB */
    const u64 q = total / 4;
    return q > (4ull << 30) ? 4ull << 30 : q;             /* a PC */
}
static int allowed_cpus(void) {
    cpu_set_t s;
    CPU_ZERO(&s);
    if (!sched_getaffinity(0, sizeof s, &s) && CPU_COUNT(&s) > 0) return CPU_COUNT(&s);
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}

int main(int argc, char **argv) {
    int check = 0;
    while (argc > 1 && argv[1][0] == '-' && argv[1][1] == '-') {
        if (!strcmp(argv[1], "--check")) check = 1;
        else if (!strcmp(argv[1], "--verify")) g_verify = 1;
        else break;
        argv++; argc--;
    }
    if (argc < 3) { fprintf(stderr, "hdpack [--check] [--verify] PACK_FOLDER OUT.aether [LARGEST_SIZE [THREADS [STATUS_FILE]]]\n"); return 2; }
    g_dir = argv[1];
    if (snprintf(g_out, sizeof g_out, "%s", argv[2]) >= (int)sizeof g_out) { fprintf(stderr, "The output path is too long.\n"); return 2; }
    snprintf(g_part, sizeof g_part, "%s.part", g_out);
    snprintf(g_lout, sizeof g_lout, "%s.list", g_out);
    snprintf(g_lpart, sizeof g_lpart, "%s.list", g_part);
    if (argc > 3) g_cap = atoi(argv[3]);
    if (g_cap < 4 || g_cap > 2048) g_cap = 512;
    g_budget = memory_budget();
    int threads = argc > 4 ? atoi(argv[4]) : allowed_cpus();
    const int cpus = allowed_cpus(), by_memory = g_budget >= (1ull << 30) ? 64 : g_budget >= (384ull << 20) ? 3 : 2;
    if (threads > cpus) threads = cpus;
    if (threads > by_memory) threads = by_memory;
    threads = threads < 1 ? 1 : threads > 64 ? 64 : threads;
    if (argc > 5) g_status = argv[5];
    const char *bad = read_ini();
    if (bad) { if (check) { fprintf(stderr, "%s\n", bad); return 2; } return fail(bad); }

    /* which file is worked on, and which list says what is in it. OUT.aether is never the only copy given up */
    u32 ho[4], hp[4];
    u64 so = 0, sp = 0;
    const int have_out = read_head(g_out, ho, &so), have_part = read_head(g_part, hp, &sp);
    const int out_valid = have_out && ho[0] == MAGIC && ho[2] == 24 && ho[1] && ho[1] <= MAX_TEX;
    Head jo = list_head(g_lout), jp = list_head(g_lpart);
    enum { IN_PLACE, PART_RESUME, PART_NEW } mode = PART_NEW;
    const char *list = g_lpart;
    Head use = { 0 };
    u64 fsize = 0;
    if (have_part && jp.ok && jp.ver == 2 && jp.cap == g_cap && jp.gen && hp[3] == jp.gen) { mode = PART_RESUME; use = jp; fsize = sp; }
    else {
        /* the part was renamed over OUT.aether before its list was: that list is OUT.aether's */
        if (!have_part && jp.ok && jp.ver == 2 && jp.cap == g_cap && jp.gen && have_out && ho[3] == jp.gen) {
            if (!check && rename(g_lpart, g_lout)) return fail("The converted textures' list could not be saved.");
            jo = jp;
            if (check) { list = g_lpart; use = jp; mode = IN_PLACE; fsize = so; }
        }
        if (mode != IN_PLACE && have_out && jo.ok && jo.cap == g_cap &&
            ((jo.ver == 2 && jo.gen && ho[3] == jo.gen) || (jo.ver == 1 && ho[3] == 0 && out_valid))) { mode = IN_PLACE; use = jo; list = g_lout; fsize = so; }
        else if (mode != IN_PLACE && jo.ok && jo.ver == 1 && jo.cap == g_cap && have_part && !have_out) { mode = PART_RESUME; use = jo; list = g_lout; fsize = sp; }
    }
    int done = 0;
    if (mode != PART_NEW) done = list_read(list, &use, fsize, &g_end) && mode == IN_PLACE && out_valid;
    for (int i = 0; i < g_npic; i++) {
        Pic *p = &g_pic[i];
        if (p->size < 0) continue;
        if (g_verify && p->have == 1) p->have = 2, done = 0;
        if (p->have != 1) { done = 0; g_left++; g_todo += (u64)p->size; }
    }
    if (check) return !done;
    if (done) { printf("up to date\n"); status("done", "Ready"); return 0; }

    struct sigaction sa = { .sa_handler = on_stop };
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
    status("0", "Converting the HD textures");
    u32 gen = use.gen;
    u64 used = 0;
    for (int i = 0; i < g_npic; i++) if (g_pic[i].have && g_pic[i].bytes) used += g_pic[i].bytes;
    /* mostly old pictures by now: their live ones are copied into a new file, if the card has room for it */
    if (mode == IN_PLACE && fsize > DATA + used + (256ull << 20)) {
        struct statvfs v;
        if (!statvfs(g_out, &v) && (u64)v.f_bavail * v.f_frsize > used + DATA + (64ull << 20)) mode = PART_NEW;
        else fprintf(stderr, "Not enough room to make the converted pack smaller: adding to it\n");
    }
    int copy_from = -1;
    if (mode == PART_NEW) {
        if (have_out && use.ok && list == g_lout && out_valid) copy_from = open(g_out, O_RDONLY | O_CLOEXEC);
        if (copy_from < 0) for (int i = 0; i < g_npic; i++) if (g_pic[i].have) {
            if (g_pic[i].have == 1 && g_pic[i].size >= 0) { g_left++; g_todo += (u64)g_pic[i].size; }
            g_pic[i].have = 0; g_pic[i].bytes = 0;
        }
        unlink(g_part); unlink(g_lpart);
        gen = new_generation();
        const u32 h0[4] = { 0, 0, 24, gen };
        if ((g_fd = open(g_part, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) < 0 || pwrite_all(g_fd, h0, 16, 0) || fsync(g_fd))
            return fail("The converted textures could not be saved. Is the card full?");
        g_end = DATA;
        list = g_lpart;
        if (copy_from >= 0) {  /* the pictures that stay, from the old file: nothing to decode again */
            u8 *buf = NULL;
            int ok = 1;
            for (int i = 0; ok && i < g_npic && !g_stop; i++) {
                Pic *p = &g_pic[i];
                if (!p->have || !p->bytes) continue;  /* also those whose contents decide: they may stay */
                u8 *b = realloc(buf, p->bytes);
                if (!b) { ok = 0; break; }
                buf = b;
                const u64 to = (g_end + 4095) & ~4095ull;
                if (tp_pread_all(copy_from, buf, p->bytes, p->off) || pwrite_all(g_fd, buf, p->bytes, to)) { ok = 0; break; }
                p->off = to; g_end = to + p->bytes;
            }
            free(buf);
            close(copy_from);
            if (!ok || g_stop || fdatasync(g_fd)) {
                close(g_fd); g_fd = -1; unlink(g_part);
                if (g_stop) { printf("stopped\n"); return 143; }
                return fail("The converted textures could not be made smaller. Is the card full?");
            }
        }
    } else {
        const char *file = mode == IN_PLACE ? g_out : g_part;
        if ((g_fd = open(file, O_RDWR | O_CLOEXEC)) < 0) return fail("The converted textures could not be opened.");
        if (mode == IN_PLACE) {
            if (g_end < fsize) g_end = fsize;  /* new pictures only after everything the file's table may name */
        } else if (use.ver == 1) {             /* an update of the first version, cut off: its file gets a generation */
            gen = new_generation();
            const u32 h0[4] = { 0, 0, 24, gen };
            if (pwrite_all(g_fd, h0, 16, 0) || fsync(g_fd)) return fail("The converted textures could not be saved. Is the card full?");
            list = g_lpart;
        }
    }
    if (mode == IN_PLACE) gen = ho[3];
    if (mode == IN_PLACE && use.ver == 1) {
        /* the first version's pack has no generation: it gets one before the new list names it, so the two
         * stay a pair. The game does not read this word, and the pack stays a valid pack meanwhile. */
        gen = new_generation();
        if (pwrite_all(g_fd, &gen, 4, 12) || fsync(g_fd)) return fail("The converted textures could not be saved. Is the card full?");
    }
    /* the list starts again with what is still good, so it never grows */
    char tmp[960];
    snprintf(tmp, sizeof tmp, "%s.tmp", list);
    if (!(g_log = fopen(tmp, "wb"))) return fail("The converted textures could not be saved.");
    fprintf(g_log, "aether-list 2 %d %" PRIx32 "\n", g_cap, gen);
    for (int i = 0; i < g_npic; i++) if (g_pic[i].have) list_line(g_log, &g_pic[i]);
    if (fflush(g_log) || fdatasync(fileno(g_log)) || rename(tmp, list) || sync_dir_of(list))
        return fail("The converted textures could not be saved. Is the card full?");
    for (int i = 0; i < g_npic; i++) if (g_pic[i].size < 0) note(g_pic[i].size == -1 ? "not in the pack" : "a link or not a file", g_pic[i].name);

    const int all = g_left;
    fprintf(stderr, "%d pictures to convert, %d at a time, %llu MB of memory for them\n", all, threads, (unsigned long long)(g_budget >> 20));
    pthread_t t[64];
    int nt = 0;
    while (nt < threads && !pthread_create(&t[nt], NULL, worker, NULL)) nt++;
    if (!nt) worker(NULL);
    for (int i = 0; i < nt; i++) pthread_join(t[i], NULL);
    if (!g_error) list_flush();
    crash_point("after-sync");
    if (g_unshown) fprintf(stderr, "... and %d more left out\n", g_unshown);
    if (g_error) {
        fprintf(stderr, "%s%s%s\n", strerror(g_error), g_error_name[0] ? ": " : "", g_error_name);
        if (g_error == ENOSPC) return fail("The card is full. The converted textures need about 200 MB.");
        if (g_error_name[0]) { static char m[400]; snprintf(m, sizeof m, "A picture of the pack could not be read: %.300s", g_error_name); return fail(m); }
        return fail("The converted textures could not be saved.");
    }
    if (g_left) { printf("stopped: %d of %d pictures to go\n", g_left, all); return 143; }

    /* the table of names, then the header: only now is it a texture pack */
    struct { u32 name, kind; uint16_t w, h; u32 bytes; u64 off; } *e = calloc((size_t)g_ntex, 24);
    u32 n = 0;
    for (int i = 0; e && i < g_ntex; i++) {
        const Pic *p = &g_pic[g_tex[i].pic];
        if (p->size < 0 || !p->bytes) continue;
        e[n].name = g_tex[i].name; e[n].kind = p->kind; e[n].w = (uint16_t)p->w; e[n].h = (uint16_t)p->h; e[n].bytes = p->bytes; e[n++].off = p->off;
    }
    if (!e) return fail("Not enough memory for the texture pack.");
    if (!n) return fail("No picture of this texture pack could be read.");
    const u32 hd[4] = { MAGIC, n, 24, gen }, zero = 0;
    if (mode == IN_PLACE) {
        /* not a pack while its table changes: a cut here leaves a file the next launch finishes, never a wrong table */
        if (fdatasync(g_fd) || pwrite_all(g_fd, &zero, 4, 0) || fdatasync(g_fd))
            return fail("The converted textures could not be saved. Is the card full?");
        crash_point("header-zero");
    }
    if (pwrite_all(g_fd, e, (size_t)n * 24, 16) || fdatasync(g_fd)) return fail("The converted textures could not be saved. Is the card full?");
    crash_point("index");
    if (pwrite_all(g_fd, hd, 16, 0) || fsync(g_fd)) return fail("The converted textures could not be saved. Is the card full?");
    crash_point("header");
    if (close(g_fd)) return fail("The converted textures could not be saved.");
    g_fd = -1;
    if (mode != IN_PLACE) {
        if (rename(g_part, g_out) || sync_dir_of(g_out)) return fail("The converted textures could not be saved.");
        crash_point("rename");
        if (rename(g_lpart, g_lout) || sync_dir_of(g_lout)) return fail("The converted textures' list could not be saved.");
    }
    fprintf(g_log, "done %" PRIx64 " %" PRIx64 "\n", g_ini, g_state);
    if (fflush(g_log) || fdatasync(fileno(g_log))) return fail("The converted textures could not be saved. Is the card full?");
    fclose(g_log);
    if (!g_status) unlink(g_lout);  /* made by hand, to be copied: only the one file */
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    printf("%u textures from %d pictures, %d converted now, %d MB, peak memory %ld MB\n", n, g_npic, g_new, (int)(g_end >> 20), ru.ru_maxrss >> 10);
    status("done", "Ready");
    return 0;
}
