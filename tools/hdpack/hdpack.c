/* Turns a PPSSPP texture pack (.png or DXT5 .dds) into one file of ETC2 textures the handheld's graphics chip reads.
 * The launcher runs it when the textures folder has a new or changed pack; it also runs on a PC.
 *
 *   hdpack PACK_FOLDER OUT.aether [LARGEST_SIZE [THREADS [STATUS_FILE]]]
 *   hdpack --check PACK_FOLDER OUT.aether [LARGEST_SIZE]     0: up to date, 1: to be converted, 2: no pack it can use
 *
 * Build: gcc -O3 -pthread hdpack.c -lm -o hdpack (stb_image.h is the one of SDL 3.4: src/video/stb_image.h)
 *
 * The result is written to OUT.aether.part, and OUT.aether.list says which pictures are in it already: it can be
 * stopped at any time and goes on from there, and a changed pack converts only the pictures that changed. */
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
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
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
    u8 *o = malloc((size_t)*nw * (size_t)*nh * 4);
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
            b[k] = diff ? c[k] << 3 | c[k] >> 2 : c[k] * 17;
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
    int64_t size, mtime;   /* size -1: not there */
    u64 hash, off;         /* of the file; its place in the result */
    u32 w, h, kind, bytes; /* bytes 0: not a picture we can use */
    int have;
} Pic;
typedef struct { u32 name; int pic; } Tex;
static Pic *g_pic;
static Tex *g_tex;
static int g_npic, g_ntex, g_cap = 512;
static u64 g_ini;
#define MAX_TEX 40000
#define DATA (1u << 20)  /* where the textures start: room for the table of MAX_TEX before it */
static const char *g_dir;
static char g_out[900], g_part[920], g_list[920];
static const char *g_status;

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

static int by_name(const void *a, const void *b) { return strcmp(((const Pic *)a)->name, ((const Pic *)b)->name); }
static int by_tex(const void *a, const void *b) { const u32 x = ((const Tex *)a)->name, y = ((const Tex *)b)->name; return x < y ? -1 : x > y; }
static Pic *find(const char *name) { const Pic k = { .name = (char *)name }; return g_npic ? bsearch(&k, g_pic, (size_t)g_npic, sizeof k, by_name) : NULL; }

static char g_path[1200];
static const char *path_of(const char *name, char *o) { snprintf(o, sizeof g_path, "%s/%s", g_dir, name); return o; }
/* textures.ini: "address, palette and picture = file"; only the last 8 digits, the picture, name a texture here */
static const char *read_ini(void) {
    char l[1200];
    FILE *f = fopen(path_of("textures.ini", g_path), "rb");
    if (!f) return "There is no textures.ini in the texture pack.";
    int quick = 0;
    u32 *name = malloc(MAX_TEX * sizeof *name);
    char **file = malloc(MAX_TEX * sizeof *file);
    int n = 0;
    g_ini = fnv(FNV0, &g_cap, sizeof g_cap);
    while (fgets(l, sizeof l, f)) {
        char key[32], val[768], hash[16];
        g_ini = fnv(g_ini, l, strlen(l));
        if (sscanf(l, " hash = %15[a-z0-9]", hash) == 1) quick = !strcmp(hash, "quick");
        if (sscanf(l, " %31[0-9a-fA-F] = %767[^#\r\n]", key, val) != 2 || strlen(key) != 24) continue;
        size_t k = strlen(val);
        while (k && (val[k - 1] == ' ' || val[k - 1] == '\t')) val[--k] = 0;
        for (char *c = val; *c; c++) if (*c == '\\') *c = '/';
        if (k < 5 || (strcasecmp(val + k - 4, ".dds") && strcasecmp(val + k - 4, ".png")) || val[0] == '/' || strstr(val, "..") || n == MAX_TEX) continue;
        name[n] = (u32)strtoul(key + 16, NULL, 16);
        file[n++] = strdup(val);
    }
    fclose(f);
    if (!quick) return "This texture pack cannot be used: it needs \"hash = quick\".";
    if (!n) return "This texture pack has no .png or .dds textures.";
    /* a name that comes twice: the last one counts, as in PPSSPP */
    Tex *t = malloc((size_t)n * sizeof *t);
    for (int i = 0; i < n; i++) t[i] = (Tex){ name[i], i };
    /* stable: among equal names the order of the file */
    for (int i = 0; i < n; i++) t[i].pic = i;
    qsort(t, (size_t)n, sizeof *t, by_tex);
    g_tex = t;
    for (int i = 0; i < n; ) {
        int j = i, last = t[i].pic;
        while (j < n && t[j].name == t[i].name) { if (t[j].pic > last) last = t[j].pic; j++; }
        g_tex[g_ntex++] = (Tex){ t[i].name, last };
        i = j;
    }
    g_pic = calloc((size_t)g_ntex, sizeof *g_pic);
    for (int i = 0; i < g_ntex; i++) g_pic[i].name = file[g_tex[i].pic];
    qsort(g_pic, (size_t)g_ntex, sizeof *g_pic, by_name);
    for (int i = 0; i < g_ntex; i++) if (!g_npic || strcmp(g_pic[i].name, g_pic[g_npic - 1].name)) g_pic[g_npic++] = g_pic[i];
    for (int i = 0; i < g_ntex; i++) g_tex[i].pic = (int)(find(file[g_tex[i].pic]) - g_pic);
    int there = 0;
    for (int i = 0; i < g_npic; i++) {
        struct stat st;
        if (stat(path_of(g_pic[i].name, g_path), &st) || !S_ISREG(st.st_mode)) g_pic[i].size = -1;
        else { g_pic[i].size = st.st_size; g_pic[i].mtime = st.st_mtime; there++; }
    }
    return there ? NULL : "The pictures named in textures.ini are missing from the texture pack.";
}

/* Which pictures are done: one line each, "size time hash width height kind bytes place name". A line counts only
 * when its data is inside the file. 1: the list belongs to a finished conversion of this very textures.ini. */
static int read_list(int64_t file_size, u64 *end, u64 *dead) {
    char l[1200];
    int done = 0, cap = 0;
    FILE *f = fopen(g_list, "rb");
    if (!f) return 0;
    if (!fgets(l, sizeof l, f) || sscanf(l, "aether-list 1 %d", &cap) != 1 || cap != g_cap) { fclose(f); return 0; }
    u64 used = 0;
    while (fgets(l, sizeof l, f)) {
        Pic p = { 0 };
        int at = 0;
        size_t k = strlen(l);
        if (!k || l[k - 1] != '\n') break;  /* the power went off here */
        l[k - 1] = 0;
        u64 ini;
        if (sscanf(l, "done %" SCNx64, &ini) == 1) { done = ini == g_ini; continue; }
        done = 0;
        if (sscanf(l, "%" SCNd64 " %" SCNd64 " %" SCNx64 " %u %u %u %u %" SCNu64 " %n", &p.size, &p.mtime, &p.hash, &p.w, &p.h, &p.kind, &p.bytes, &p.off, &at) < 8 || !at) continue;
        if (p.bytes && (p.off < DATA || p.off + p.bytes > (u64)file_size)) continue;
        if (p.bytes && p.off + p.bytes > *end) *end = p.off + p.bytes;
        Pic *q = find(l + at);
        if (!q) continue;
        if (q->have) used -= q->bytes;
        q->have = 0;
        if (q->size != p.size) continue;
        q->have = q->mtime == p.mtime ? 1 : 2;  /* 2: only the time differs; the hash decides */
        q->hash = p.hash; q->w = p.w; q->h = p.h; q->kind = p.kind; q->bytes = p.bytes; q->off = p.off;
        used += q->bytes;
    }
    fclose(f);
    *dead = *end > DATA + used ? *end - DATA - used : 0;
    return done;
}

static int g_fd = -1, g_next, g_left, g_new;
static FILE *g_log;
static u64 g_end = DATA, g_todo, g_did;
static int g_error;
static volatile sig_atomic_t g_stop;
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER, g_big = PTHREAD_MUTEX_INITIALIZER;
static void on_stop(int s) { (void)s; g_stop = 1; }

static void list_line(FILE *f, const Pic *p) {
    fprintf(f, "%" PRId64 " %" PRId64 " %" PRIx64 " %u %u %u %u %" PRIu64 " %s\n", p->size, p->mtime, p->hash, p->w, p->h, p->kind, p->bytes, p->off, p->name);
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

static u8 *load(const char *name, const u8 *d, size_t n, int *W, int *H, int *opaque) {
    int w = 0, h = 0, c;
    u8 *a = NULL;
    *opaque = 1;
    if (strcasecmp(name + strlen(name) - 4, ".dds")) {
        a = stbi_load_from_memory(d, (int)n, &w, &h, &c, 4);
        if (a) for (size_t i = 0; i < (size_t)w * (size_t)h; i++) if (a[i * 4 + 3] != 255) { *opaque = 0; break; }
    } else {
        u32 dh[8];
        if (n < 128 || memcmp(d, "DDS ", 4) || memcmp(d + 84, "DXT5", 4)) return NULL;
        memcpy(dh, d, sizeof dh);
        u32 ww = dh[4], hh = dh[3], levels = dh[7] ? dh[7] : 1;
        size_t o = 128;
        if (!ww || !hh || ww > 8192 || hh > 8192) return NULL;
        while ((ww > (u32)g_cap || hh > (u32)g_cap) && levels > 1) { o += (size_t)((ww + 3) / 4) * ((hh + 3) / 4) * 16; ww = ww > 1 ? ww / 2 : 1; hh = hh > 1 ? hh / 2 : 1; levels--; }
        if (o + (size_t)((ww + 3) / 4) * ((hh + 3) / 4) * 16 > n || !(a = malloc((size_t)ww * hh * 4))) return NULL;
        for (u32 y = 0; y < hh; y += 4) for (u32 x = 0; x < ww; x += 4, o += 16) {
            u8 b[16][4];
            dxt5(d + o, b);
            for (u32 i = 0; i < 16; i++) if (y + i / 4 < hh && x + i % 4 < ww) {
                memcpy(a + ((size_t)(y + i / 4) * ww + x + i % 4) * 4, b[i], 4);
                if (b[i][3] != 255) *opaque = 0;
            }
        }
        w = (int)ww; h = (int)hh;
    }
    if (a && (w > 8192 || h > 8192)) { free(a); return NULL; }
    *W = w; *H = h;
    return a;
}
/* all levels of a picture; NULL: not one we can use */
static u8 *convert(Pic *p, const u8 *d, size_t n) {
    int w, h, opaque, levels = 0;
    u8 *a = load(p->name, d, n, &w, &h, &opaque);
    while (a && (w > g_cap || h > g_cap)) { int nw, nh; u8 *q = half(a, w, h, &nw, &nh); free(a); a = q; w = nw; h = nh; }
    if (!a) return NULL;
    const size_t bs = opaque ? 8 : 16;
    size_t total = 0;
    for (int x = w, y = h;; x = x > 1 ? x / 2 : 1, y = y > 1 ? y / 2 : 1) { total += (size_t)((x + 3) / 4) * (size_t)((y + 3) / 4) * bs; levels++; if (x == 1 && y == 1) break; }
    p->w = (u32)w; p->h = (u32)h; p->kind = (opaque ? 1u : 2u) | (u32)levels << 8; p->bytes = (u32)total;
    u8 *out = malloc(total), *q = out;
    for (int l = 0; out && a && l < levels; l++) {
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
        int nw, nh;
        u8 *z = half(a, w, h, &nw, &nh);
        free(a); a = z; w = nw; h = nh;
    }
    if (!a) { free(out); out = NULL; }
    free(a);
    return out;
}
static void *worker(void *u) {
    (void)u;
    char path[sizeof g_path];
    for (;;) {
        pthread_mutex_lock(&g_m);
        while (g_next < g_npic && (g_pic[g_next].have == 1 || g_pic[g_next].size < 0)) g_next++;
        const int at = g_stop || g_error || g_next >= g_npic ? -1 : g_next++;
        pthread_mutex_unlock(&g_m);
        if (at < 0) return NULL;
        Pic *p = &g_pic[at];
        const size_t n = (size_t)p->size;
        u8 *d = n && n < 0x20000000 ? malloc(n) : NULL, *out = NULL;
        const int fd = d ? open(path_of(p->name, path), O_RDONLY | O_CLOEXEC) : -1;
        size_t got = 0;
        for (ssize_t k; fd >= 0 && got < n && (k = read(fd, d + got, n - got)) > 0;) got += (size_t)k;
        if (fd >= 0) close(fd);
        const u64 hash = d && got == n ? fnv(FNV0, d, n) : 0;
        const int same = p->have == 2 && hash && hash == p->hash;
        if (!same) {
            p->hash = hash; p->bytes = 0; p->off = 0;
            if (hash) {
                int w = 0, h = 0;  /* one of the very large ones at a time: they need the memory */
                if (n > 24 && !memcmp(d, "\x89PNG", 4)) { w = d[16] << 24 | d[17] << 16 | d[18] << 8 | d[19]; h = d[20] << 24 | d[21] << 16 | d[22] << 8 | d[23]; }
                const int big = (int64_t)w * h > 2100 * 2100;
                if (big) pthread_mutex_lock(&g_big);
                out = convert(p, d, n);
                if (big) pthread_mutex_unlock(&g_big);
            }
            if (!out) { p->bytes = 0; fprintf(stderr, "left out, not a picture it can read: %s\n", p->name); }
        }
        free(d);
        pthread_mutex_lock(&g_m);
        if (out) {
            p->off = (g_end + 4095) & ~4095ull;
            for (size_t k = 0; k < p->bytes && !g_error;) {
                const ssize_t r = pwrite(g_fd, out + k, p->bytes - k, (off_t)(p->off + k));
                if (r <= 0) g_error = r ? errno : ENOSPC; else k += (size_t)r;
            }
            g_end = p->off + p->bytes;
        }
        if (!g_error) {
            p->have = 1; g_new += !same;
            g_wait[g_nwait++] = at;
            if (g_nwait == 32) list_flush();
            g_did += n; g_left--;
            char pct[16];
            snprintf(pct, sizeof pct, "%d", (int)(g_todo ? g_did * 99 / g_todo : 99));
            status(pct, "Converting the HD textures");
        }
        pthread_mutex_unlock(&g_m);
        free(out);
    }
}

int main(int argc, char **argv) {
    const int check = argc > 1 && !strcmp(argv[1], "--check");
    argv += check; argc -= check;
    if (argc < 3) { fprintf(stderr, "hdpack [--check] PACK_FOLDER OUT.aether [LARGEST_SIZE [THREADS [STATUS_FILE]]]\n"); return 2; }
    g_dir = argv[1];
    snprintf(g_out, sizeof g_out, "%s", argv[2]);
    snprintf(g_part, sizeof g_part, "%s.part", g_out);
    snprintf(g_list, sizeof g_list, "%s.list", g_out);
    if (argc > 3) g_cap = atoi(argv[3]);
    if (g_cap < 4 || g_cap > 2048) g_cap = 512;
    int threads = argc > 4 ? atoi(argv[4]) : (int)sysconf(_SC_NPROCESSORS_ONLN);
    threads = threads < 1 ? 1 : threads > 64 ? 64 : threads;
    if (argc > 5) g_status = argv[5];
    const char *bad = read_ini();
    if (bad) { if (check) { fprintf(stderr, "%s\n", bad); return 2; } return fail(bad); }

    struct stat st;
    u64 dead = 0;
    const int finished = !stat(g_out, &st);
    if (!finished && stat(g_part, &st)) st.st_size = 0;
    int done = read_list(st.st_size, &g_end, &dead) && finished;
    for (int i = 0; i < g_npic; i++) if (g_pic[i].size >= 0 && g_pic[i].have != 1) { done = 0; g_left++; g_todo += (u64)g_pic[i].size; }
    if (check) return !done;
    if (done) { printf("up to date\n"); status("done", "Ready"); return 0; }

    struct sigaction sa = { .sa_handler = on_stop };
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
    status("0", "Converting the HD textures");
    if (finished && rename(g_out, g_part)) return fail("The converted textures could not be saved.");
    if (dead > 256u << 20) {  /* mostly old textures by now: from the start */
        unlink(g_part); unlink(g_list);
        g_end = DATA; g_left = 0; g_todo = 0;
        for (int i = 0; i < g_npic; i++) { g_pic[i].have = 0; if (g_pic[i].size >= 0) { g_left++; g_todo += (u64)g_pic[i].size; } }
    }
    /* the list starts again with what is still good, so it never grows */
    char tmp[940];
    snprintf(tmp, sizeof tmp, "%s.tmp", g_list);
    if ((g_fd = open(g_part, O_RDWR | O_CREAT | O_CLOEXEC, 0644)) < 0 || !(g_log = fopen(tmp, "wb"))) return fail("The converted textures could not be saved.");
    fprintf(g_log, "aether-list 1 %d\n", g_cap);
    for (int i = 0; i < g_npic; i++) if (g_pic[i].have) list_line(g_log, &g_pic[i]);
    if (fflush(g_log) || fdatasync(fileno(g_log)) || rename(tmp, g_list)) return fail("The converted textures could not be saved. Is the card full?");
    for (int i = 0; i < g_npic; i++) if (g_pic[i].size < 0) fprintf(stderr, "left out, not in the pack: %s\n", g_pic[i].name);

    const int all = g_left;
    pthread_t t[64];
    int nt = 0;
    while (nt < threads && !pthread_create(&t[nt], NULL, worker, NULL)) nt++;
    if (!nt) worker(NULL);
    for (int i = 0; i < nt; i++) pthread_join(t[i], NULL);
    if (!g_error) list_flush();
    if (g_error) { fprintf(stderr, "%s\n", strerror(g_error)); return fail(g_error == ENOSPC ? "The card is full. The converted textures need about 200 MB." : "The converted textures could not be saved."); }
    if (g_left) { printf("stopped: %d of %d pictures to go\n", g_left, all); return 143; }

    /* the table of names, then the header: only now is it a texture pack */
    struct { u32 name, kind; uint16_t w, h; u32 bytes; u64 off; } *e = calloc((size_t)g_ntex, 24);
    u32 n = 0;
    for (int i = 0; e && i < g_ntex; i++) {
        const Pic *p = &g_pic[g_tex[i].pic];
        if (p->size < 0 || !p->bytes) continue;
        e[n].name = g_tex[i].name; e[n].kind = p->kind; e[n].w = (uint16_t)p->w; e[n].h = (uint16_t)p->h; e[n].bytes = p->bytes; e[n++].off = p->off;
    }
    if (!n) return fail("No picture of this texture pack could be read.");
    const u32 hd[4] = { 0x31585441, n, 24, 0 };
    if (pwrite(g_fd, e, n * 24, 16) != (ssize_t)(n * 24) || pwrite(g_fd, hd, 16, 0) != 16 || fsync(g_fd)) return fail("The converted textures could not be saved. Is the card full?");
    close(g_fd);
    if (rename(g_part, g_out)) return fail("The converted textures could not be saved.");
    fprintf(g_log, "done %" PRIx64 "\n", g_ini);
    if (fflush(g_log) || fdatasync(fileno(g_log))) return fail("The converted textures could not be saved. Is the card full?");
    fclose(g_log);
    if (!g_status) unlink(g_list);  /* made by hand, to be copied: only the one file */
    printf("%u textures from %d pictures, %d converted now, %d MB\n", n, g_npic, g_new, (int)(g_end >> 20));
    status("done", "Ready");
    return 0;
}
