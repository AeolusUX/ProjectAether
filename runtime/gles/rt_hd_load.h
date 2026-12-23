/* The half of rt_gpu_gles.c's texture pack loader that needs no GL: finding and opening the pack, its table, the
 * queue between the drawing thread and the reading thread, the readers with their limits, and which loaded
 * textures to let go. Included once by rt_gpu_gles.c, and by tests/c/test_hd_load.c on a PC.
 *
 * The including file first declares HD_PNG_DECODE: uint8_t *HD_PNG_DECODE(const void *png, size_t n,
 * uint32_t *w, uint32_t *h), which returns the picture as malloc'd RGBA rows of w * 4 bytes, or NULL.
 *
 * Limits (the handhelds have 1 or 2 GB, shared with the GPU):
 *   - a picture of a pack as it is is decoded only when its header says at most HD_RAW_SIDE pixels a side, and
 *     made HD_SIDE pixels at most before its smaller levels are made;
 *   - the textures read and not yet copied by GL (here, and what gl_proxy.c still holds) are kept near
 *     HD_PENDING_LIMIT bytes: the reading thread waits while they are over it;
 *   - GL keeps the loaded ones near HD_RESIDENT_SOFT bytes, and lets go of those not drawn in this or the last
 *     frame when they are over HD_RESIDENT_HARD;
 *   - a texture that fails to read is asked for again later, less and less often, and given up after HD_FAILS
 *     tries; one that is not a picture it can use is given up at once. */
#ifndef AETHER_RT_HD_LOAD_H
#define AETHER_RT_HD_LOAD_H
#include <dirent.h>
#include <pthread.h>
#include <sys/mman.h>
#include <time.h>
#include "../../tools/hdpack/texpack.h"

#define HD_SIDE 512
#define HD_RAW_SIDE 4096
#define HD_RAW_FILE ((uint64_t)64 << 20)
#define HD_Q 256
#define HD_PENDING_LIMIT ((size_t)32 << 20)
#define HD_RESIDENT_SOFT ((size_t)96 << 20)
#define HD_RESIDENT_HARD ((size_t)128 << 20)
#define HD_FAILS 6
#define HD_MAX_TEX 100000

enum { HD_RGBA8, HD_ETC2_RGB, HD_ETC2_RGBA };   /* the formats of a job's data */
enum { HD_OK, HD_TRANSIENT, HD_BAD };           /* how a job ended: read, may work later, never will */

typedef struct { uint32_t name, kind; uint16_t w, h; uint32_t size; uint64_t off; } HdTex;  /* kind: 1 no alpha, 2 alpha; levels << 8 */
struct HdJob { int at, fail; void *data; size_t bytes; int w, h, nl, bs, fmt; };
/* of each texture of the pack, what GL has of it */
typedef struct { unsigned tex; int levels, asked; uint32_t bytes; uint64_t used, retry_at; uint8_t bad, fails; } HdGl;

typedef struct {
    HdTex *dir;                     /* sorted by name */
    uint32_t n;
    char **file;                    /* a pack as it is: each texture's picture, inside the folder root */
    int root;
    int fd;                         /* a .aether file */
    const uint8_t *map;             /* mapped, to see which of it is in memory (not read through) */
    uint64_t size, warm_to;
    uint64_t warmed;                /* read through up to here (atomic) */
    struct HdJob q[HD_Q];
    unsigned in, read, out;         /* asked for, read, taken: q[out..read) are read, q[read..in) asked for */
    size_t pending, peak;           /* bytes read and not yet taken; the most there were */
    unsigned long long waits;       /* times the reading thread waited for GL */
    size_t (*owed)(void);           /* bytes taken and not yet copied by GL */
    int stop;
    pthread_mutex_t m;
    pthread_cond_t c;
} HdPack;

static uint8_t *HD_PNG_DECODE(const void *png, size_t n, uint32_t *w, uint32_t *h);

static void hd_pack_init(HdPack *p) {
    memset(p, 0, sizeof *p);
    p->root = p->fd = -1;
    pthread_mutex_init(&p->m, NULL);
    pthread_cond_init(&p->c, NULL);
}

/* --- pictures to textures --- */
static size_t hd_chain(uint32_t w, uint32_t h, int *nl) {  /* bytes of all levels of RGBA */
    size_t all = 0;
    for (*nl = 0;; w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1) { all += (size_t)w * h * 4; ++*nl; if (w == 1 && h == 1) return all; }
}
/* the next smaller level of s (x * y) into q, weighted by alpha. q may be s: each pixel is written after the
 * four it comes from are read, and before any later one's are */
static void hd_half(const uint8_t *s, uint8_t *q, uint32_t *x_, uint32_t *y_) {
    const uint32_t x = *x_, y = *y_, nx = x > 1 ? x / 2 : 1, ny = y > 1 ? y / 2 : 1, dx = x > 1, dy = y > 1;
    for (uint32_t v = 0; v < ny; v++) for (uint32_t u = 0; u < nx; u++) {
        const uint8_t *p[4] = { s + ((size_t)(v << dy) * x + (u << dx)) * 4 };
        p[1] = p[0] + 4 * dx; p[2] = p[0] + (size_t)4 * x * dy; p[3] = p[2] + 4 * dx;
        uint32_t sum[4] = { 0 };
        for (int i = 0; i < 4; i++) { const uint32_t al = p[i][3] + 1u; for (int k = 0; k < 3; k++) sum[k] += p[i][k] * al; sum[3] += al; }
        uint8_t t[4];
        for (int k = 0; k < 3; k++) t[k] = (uint8_t)(sum[k] / sum[3]);
        t[3] = (uint8_t)((sum[3] - 4 + 2) / 4);
        memcpy(q + ((size_t)v * nx + u) * 4, t, 4);
    }
    *x_ = nx; *y_ = ny;
}
/* px: w x h RGBA from malloc. Made at most HD_SIDE pixels a side first, then given all its smaller levels: the
 * same levels as making them all and dropping the larger ones, without the memory for those. Takes px. */
static void hd_finish(struct HdJob *j, uint8_t *px, uint32_t w, uint32_t h) {
    while (w > HD_SIDE || h > HD_SIDE) hd_half(px, px, &w, &h);
    int nl;
    const size_t all = hd_chain(w, h, &nl);
    uint8_t *out = realloc(px, all);
    if (!out) { free(px); j->fail = HD_TRANSIENT; return; }
    uint8_t *s = out;
    for (uint32_t x = w, y = h; x > 1 || y > 1;) { uint8_t *q = s + (size_t)x * y * 4; hd_half(s, q, &x, &y); s = q; }
    j->w = (int)w; j->h = (int)h; j->nl = nl; j->bs = 0; j->fmt = HD_RGBA8;
    j->data = out; j->bytes = all; j->fail = HD_OK;
}
static void hd_dxt5(const uint8_t *b, uint8_t o[16][4]) {
    int a[8] = { b[0], b[1] }, c[4][3];
    if (a[0] > a[1]) for (int i = 1; i < 7; i++) a[i + 1] = ((7 - i) * a[0] + i * a[1]) / 7;
    else { for (int i = 1; i < 5; i++) a[i + 1] = ((5 - i) * a[0] + i * a[1]) / 5; a[6] = 0; a[7] = 255; }
    uint64_t ab = 0;
    for (int i = 0; i < 6; i++) ab |= (uint64_t)b[2 + i] << 8 * i;
    for (int i = 0; i < 2; i++) {
        const int v = b[8 + 2 * i] | b[9 + 2 * i] << 8, r = v >> 11, g = v >> 5 & 63, l = v & 31;
        c[i][0] = r << 3 | r >> 2; c[i][1] = g << 2 | g >> 4; c[i][2] = l << 3 | l >> 2;
    }
    for (int k = 0; k < 3; k++) { c[2][k] = (2 * c[0][k] + c[1][k]) / 3; c[3][k] = (c[0][k] + 2 * c[1][k]) / 3; }
    for (int i = 0; i < 16; i++) {
        const int q = b[12 + i / 4] >> 2 * (i & 3) & 3;
        for (int k = 0; k < 3; k++) o[i][k] = (uint8_t)c[q][k];
        o[i][3] = (uint8_t)a[ab >> 3 * i & 7];
    }
}
/* an error of reading: it may work later (a slow or busy card, memory), or the file is not what it should be */
static int hd_errno_kind(int e) { return e == EIO || e == EINTR || e == EAGAIN || e == ENOMEM || e == EBUSY ? HD_TRANSIENT : HD_BAD; }
/* a picture of a pack as it is: its header checked before anything is decoded */
static void hd_read_raw(const HdPack *p, struct HdJob *j) {
    const char *name = p->file[j->at];
    const int dds = !strcasecmp(name + strlen(name) - 4, ".dds");
    uint8_t head[128], *in = NULL, *px = NULL;
    struct stat st;
    j->fail = HD_BAD;
    const int fd = tp_open(p->root, name);
    if (fd < 0) { j->fail = hd_errno_kind(errno); return; }
    if (fstat(fd, &st)) { j->fail = hd_errno_kind(errno); goto end; }
    const uint64_t n = (uint64_t)st.st_size;
    if (!S_ISREG(st.st_mode) || n < (dds ? 128u : 33u) || n > HD_RAW_FILE) goto end;
    if (tp_pread_all(fd, head, dds ? 128 : 33, 0)) { j->fail = hd_errno_kind(errno); goto end; }
    if (dds) {
        uint64_t off, bytes;
        uint32_t w, h;
        if (!tp_dds_level(head, n, HD_SIDE, &off, &bytes, &w, &h) || w > HD_RAW_SIDE || h > HD_RAW_SIDE) goto end;
        if (!(in = malloc(bytes)) || !(px = malloc((size_t)w * h * 4))) { j->fail = HD_TRANSIENT; goto end; }
        if (tp_pread_all(fd, in, bytes, off)) { j->fail = hd_errno_kind(errno); goto end; }
        const uint8_t *b = in;
        for (uint32_t y = 0; y < h; y += 4) for (uint32_t x = 0; x < w; x += 4, b += 16) {
            uint8_t o[16][4];
            hd_dxt5(b, o);
            for (uint32_t i = 0; i < 16; i++) if (x + (i & 3) < w && y + (i >> 2) < h) memcpy(px + ((size_t)(y + (i >> 2)) * w + x + (i & 3)) * 4, o[i], 4);
        }
        hd_finish(j, px, w, h);
        px = NULL;
    } else {
        uint32_t w, h, depth, ch, dw = 0, dh = 0;
        if (!tp_png_header(head, n, &w, &h, &depth, &ch) || w > HD_RAW_SIDE || h > HD_RAW_SIDE) goto end;
        if (!(in = malloc(n))) { j->fail = HD_TRANSIENT; goto end; }
        if (tp_pread_all(fd, in, n, 0)) { j->fail = hd_errno_kind(errno); goto end; }
        px = HD_PNG_DECODE(in, n, &dw, &dh);
        free(in); in = NULL;
        /* not decoded after a good header: memory, or a damaged file. Tried again a few times, not more */
        if (!px) { j->fail = HD_TRANSIENT; goto end; }
        if (dw != w || dh != h) goto end;
        hd_finish(j, px, w, h);
        px = NULL;
    }
end:
    free(in); free(px);
    close(fd);
}
static void hd_read_packed(const HdPack *p, struct HdJob *j) {
    const HdTex *t = &p->dir[j->at];
    uint8_t *d = malloc(t->size);
    if (!d) { j->fail = HD_TRANSIENT; return; }
    if (tp_pread_all(p->fd, d, t->size, t->off)) { j->fail = hd_errno_kind(errno); free(d); return; }
    const int alpha = (t->kind & 255) != 1;
    j->w = t->w; j->h = t->h; j->nl = (int)(t->kind >> 8); j->bs = alpha ? 16 : 8;
    j->fmt = alpha ? HD_ETC2_RGBA : HD_ETC2_RGB;
    j->data = d; j->bytes = t->size; j->fail = HD_OK;
}
static void hd_read_job(const HdPack *p, struct HdJob *j) {
    if (p->file) hd_read_raw(p, j); else hd_read_packed(p, j);
}
/* the bytes a job will hold once read: what the reading thread makes room for before it reads */
static size_t hd_estimate(const HdPack *p, int at) {
    int nl;
    return p->file ? hd_chain(HD_SIDE, HD_SIDE, &nl) : p->dir[at].size;
}
/* all of off .. off + size of a .aether is in memory, so reading it now does not wait for the card */
static int hd_resident(const HdPack *p, uint64_t off, uint64_t size) {
    if (!p->map || off + size > p->size || off + size > __atomic_load_n(&p->warmed, __ATOMIC_ACQUIRE)) return 0;
    const uint64_t pg = (uint64_t)sysconf(_SC_PAGESIZE), e = off + size;
    unsigned char v[64];
    for (uint64_t at = off / pg * pg; at < e; at += 64 * pg) {
        const uint64_t len = e - at < 64 * pg ? e - at : 64 * pg;
        if (mincore((void *)(p->map + at), (size_t)len, v)) return 0;
        for (uint64_t i = 0; i < (len + pg - 1) / pg; i++) if (!(v[i] & 1)) return 0;
    }
    return 1;
}

/* --- the queue --- */
/* the drawing thread asks for texture AT; 0: the queue is full (it asks again at a later draw) */
static int hd_q_ask(HdPack *p, int at) {
    int ok = 0;
    pthread_mutex_lock(&p->m);
    if (p->in - p->out < HD_Q) {
        p->q[p->in % HD_Q] = (struct HdJob){ .at = at };
        p->in++;
        ok = 1;
        pthread_cond_signal(&p->c);
    }
    pthread_mutex_unlock(&p->m);
    return ok;
}
/* the drawing thread takes the next one read, or 0 when none is: it never looks at a slot still being read */
static int hd_q_take(HdPack *p, struct HdJob *j) {
    pthread_mutex_lock(&p->m);
    if (p->out == p->read) { pthread_mutex_unlock(&p->m); return 0; }
    struct HdJob *s = &p->q[p->out % HD_Q];
    *j = *s;
    s->data = NULL;
    p->pending -= j->bytes;
    p->out++;
    pthread_cond_signal(&p->c);
    pthread_mutex_unlock(&p->m);
    return 1;
}
/* the reading thread: what is asked for, in order. With nothing asked for, on through a .aether up to warm_to,
 * so the system keeps that part in memory. Each job is read outside the lock into a job of its own, and only
 * then put in its slot and counted as read. */
static void hd_worker(HdPack *p) {
    enum { STEP = 1 << 20 };
    char *buf = p->file || !p->warm_to ? NULL : malloc(STEP);
    uint64_t at = 0;
    pthread_mutex_lock(&p->m);
    for (;;) {
        while (!p->stop && p->read == p->in) {
            if (!buf) { pthread_cond_wait(&p->c, &p->m); continue; }
            pthread_mutex_unlock(&p->m);
            const uint64_t n = p->warm_to - at < STEP ? p->warm_to - at : STEP;
            const ssize_t r = n ? pread(p->fd, buf, (size_t)n, (off_t)at) : 0;
            if (r > 0) { at += (uint64_t)r; __atomic_store_n(&p->warmed, at, __ATOMIC_RELEASE); }
            else if (!(r < 0 && errno == EINTR)) {
                free(buf); buf = NULL;
                printf("[gpu] texture pack: read ahead, %llu MB\n", (unsigned long long)(at >> 20));
            }
            pthread_mutex_lock(&p->m);
        }
        if (p->stop) break;
        const unsigned k = p->read;
        const int tex = p->q[k % HD_Q].at;
        const size_t est = hd_estimate(p, tex);
        for (;;) {  /* room for it: GL copies and frees what it was given at the next frames */
            const size_t held = p->pending + (p->owed ? p->owed() : 0);
            if (p->stop || !held || held + est <= HD_PENDING_LIMIT) break;
            p->waits++;
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 5000000;
            if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&p->c, &p->m, &ts);
        }
        if (p->stop) break;
        pthread_mutex_unlock(&p->m);
        struct HdJob j = { .at = tex };
        hd_read_job(p, &j);
        pthread_mutex_lock(&p->m);
        p->q[k % HD_Q] = j;
        p->pending += j.bytes;
        if (p->pending > p->peak) p->peak = p->pending;
        p->read = k + 1;
    }
    pthread_mutex_unlock(&p->m);
    free(buf);
}

/* --- after a job --- */
static int hd_may_ask(const HdGl *g, uint64_t frame) { return !g->asked && !g->tex && !g->bad && frame >= g->retry_at; }
/* a job that brought nothing: asked for again after 60, 120, 240 ... frames, not at every draw */
static void hd_note_fail(HdGl *g, int fail, uint64_t frame) {
    g->asked = 0;
    if (fail == HD_BAD || ++g->fails >= HD_FAILS) { g->bad = 1; return; }
    g->retry_at = frame + (30ull << g->fails);
}
typedef struct { uint64_t used; uint32_t at; } HdOld;
static int hd_by_used(const void *a, const void *b) {
    const HdOld *x = a, *y = b;
    return x->used != y->used ? (x->used < y->used ? -1 : 1) : (x->at > y->at) - (x->at < y->at);
}
/* Over HD_RESIDENT_SOFT bytes (when SOFT_PASS): those not drawn for 600 frames go. Over HD_RESIDENT_HARD, or when
 * NEED more must fit under it: the least recently drawn of those not drawn in this or the last frame go, until
 * under HD_RESIDENT_SOFT. drop(at) lets go of its GL texture; the entry is then cleared. How many went. */
static unsigned hd_evict_pick(HdGl *g, uint32_t n, uint64_t frame, size_t *bytes, size_t need, int soft_pass, void (*drop)(uint32_t)) {
    unsigned gone = 0;
    if (soft_pass && *bytes >= HD_RESIDENT_SOFT)
        for (uint32_t i = 0; i < n; i++) {
            if (!g[i].tex || frame - g[i].used < 600) continue;
            drop(i); *bytes -= g[i].bytes; g[i] = (HdGl){ .bad = g[i].bad, .fails = g[i].fails }; gone++;
        }
    if (*bytes + need <= HD_RESIDENT_HARD) return gone;
    HdOld *o = malloc((size_t)n * sizeof *o);
    uint32_t k = 0;
    for (uint32_t i = 0; o && i < n; i++) if (g[i].tex && frame - g[i].used >= 2) o[k++] = (HdOld){ g[i].used, i };
    if (o) qsort(o, k, sizeof *o, hd_by_used);
    for (uint32_t i = 0; o && i < k && *bytes + need > HD_RESIDENT_SOFT; i++) {
        HdGl *e = &g[o[i].at];
        drop(o[i].at); *bytes -= e->bytes; *e = (HdGl){ .bad = e->bad, .fails = e->fails }; gone++;
    }
    free(o);
    return gone;
}

/* --- opening a pack --- */
static int hd_by_name(const void *a, const void *b) {  /* the same name twice: the later line first */
    const HdTex *x = a, *y = b;
    return x->name != y->name ? (x->name < y->name ? -1 : 1) : (x->off < y->off) - (x->off > y->off);
}
/* its table, from its header and the file's size: textures of a size this renderer takes, each inside the file */
static int hd_check_dir(const HdTex *d, uint32_t n, uint64_t file_size) {
    for (uint32_t i = 0; i < n; i++) {
        const HdTex *t = &d[i];
        const uint32_t nl = t->kind >> 8, a = t->kind & 255;
        if ((a != 1 && a != 2) || nl < 1 || nl > 12 || !t->w || !t->h || t->w > 2048 || t->h > 2048) return 0;
        if (t->size != tp_etc_bytes(t->w, t->h, nl, a == 2) || t->off > file_size || t->size > file_size - t->off) return 0;
        if (i && t->name <= d[i - 1].name) return 0;
    }
    return 1;
}
static int hd_open_packed(HdPack *p, const char *path) {
    uint32_t hd[4];
    struct stat st;
    if ((p->fd = open(path, O_RDONLY | O_CLOEXEC)) < 0) return 0;
    if (fstat(p->fd, &st) || !S_ISREG(st.st_mode) || tp_pread_all(p->fd, hd, 16, 0) || hd[0] != 0x31585441 ||
        hd[2] != sizeof(HdTex) || !hd[1] || hd[1] > HD_MAX_TEX)
        goto bad;
    p->size = (uint64_t)st.st_size;
    const size_t dir = (size_t)hd[1] * sizeof(HdTex);
    if (!(p->dir = malloc(dir)) || tp_pread_all(p->fd, p->dir, dir, 16) || !hd_check_dir(p->dir, hd[1], p->size)) goto bad;
    p->n = hd[1];
    void *m = mmap(NULL, (size_t)p->size, PROT_READ, MAP_SHARED, p->fd, 0);
    p->map = m == MAP_FAILED ? NULL : m;
    /* read through as far as a quarter of the memory, so it does not push the game's own files out;
     * AETHER_HD_WARM=0: never (only what is asked for), =1: all of it */
    const long pages = sysconf(_SC_PHYS_PAGES), pg = sysconf(_SC_PAGESIZE);
    const uint64_t mem = pages > 0 && pg > 0 ? (uint64_t)pages * (uint64_t)pg : 0;
    const char *w = getenv("AETHER_HD_WARM");
    p->warm_to = w && !strcmp(w, "0") ? 0 : (w && !strcmp(w, "1")) || !mem || p->size < mem / 4 ? p->size : mem / 4;
    return 1;
bad:
    fprintf(stderr, "[gpu] %s is not a texture pack this game can use\n", path);
    free(p->dir); p->dir = NULL;
    close(p->fd); p->fd = -1;
    return 0;
}
/* a pack as it is: -1 no textures.ini, 0 one that cannot be used, 1 its textures */
static int hd_open_ini(HdPack *p, const char *dir) {
    const int root = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root < 0) return -1;
    const int fd = tp_open(root, "textures.ini");
    FILE *f = fd < 0 ? NULL : fdopen(fd, "r");
    if (!f) { if (fd >= 0) close(fd); close(root); return -1; }
    TpIni st = { 0 };
    char l[TP_LINE], *file, **names = NULL;
    HdTex *d = NULL;
    uint32_t name, n = 0, cap = 0, m = 0;
    int ok = 1;
    while (ok && tp_getline(f, l, sizeof l, &st)) {
        if (!tp_ini_line(&st, l, &name, &file)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 1024;
            HdTex *d2 = realloc(d, cap * sizeof *d);
            char **n2 = d2 ? realloc(names, cap * sizeof *names) : NULL;
            if (d2) d = d2;
            if (n2) names = n2;
            if (!d2 || !n2) { ok = 0; break; }
        }
        if (!(names[n] = strdup(file))) { ok = 0; break; }
        d[n] = (HdTex){ .name = name, .off = n };
        n++;
    }
    fclose(f);
    const char *problem = ok ? tp_ini_problem(&st, n) : "not enough memory for its textures.ini";
    if (problem) {
        fprintf(stderr, "[gpu] %s/textures.ini: %s\n", dir, problem);
        for (uint32_t i = 0; i < n; i++) free(names[i]);
        free(names); free(d); close(root);
        return 0;
    }
    if (st.bad || st.over) fprintf(stderr, "[gpu] %s/textures.ini: %u lines left out\n", dir, st.bad + st.over);
    qsort(d, n, sizeof *d, hd_by_name);
    char **byat = malloc(n * sizeof *byat);
    if (!byat) { for (uint32_t i = 0; i < n; i++) free(names[i]); free(names); free(d); close(root); return 0; }
    for (uint32_t i = 0; i < n; i++) {
        if (!m || d[m - 1].name != d[i].name) { byat[m] = names[d[i].off]; d[m++] = d[i]; }
        else free(names[d[i].off]);
    }
    free(names);
    p->dir = d; p->n = m; p->file = byat; p->root = root;
    return 1;
}
/* the releases the ports play: the US ones and the European ones (docs/regions.md) */
static int hd_game_id_ok(const char *id) {
    static const char *const ids[] = { "UCUS98653", "UCES00842", "UCUS98737", "UCES01401", "UCES01473" };
    for (size_t i = 0; id && i < sizeof ids / sizeof *ids; i++) if (!strcmp(id, ids[i])) return 1;
    return 0;
}
static int hd_by_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
/* the .aether files of DIR, sorted: the first is the one used. How many; *first: its path (malloc'd) */
static int hd_find_aether(const char *dir, char **first) {
    DIR *dp = opendir(dir);
    char **names = NULL;
    int n = 0, cap = 0;
    *first = NULL;
    if (!dp) return 0;
    for (struct dirent *e; (e = readdir(dp));) {
        const size_t k = strlen(e->d_name);
        if (k <= 7 || e->d_name[0] == '.' || strcasecmp(e->d_name + k - 7, ".aether")) continue;
        if (n == cap) { char **g = realloc(names, (size_t)(cap = cap ? cap * 2 : 8) * sizeof *g); if (!g) break; names = g; }
        if (!(names[n] = strdup(e->d_name))) break;
        n++;
    }
    closedir(dp);
    if (n) {
        qsort(names, (size_t)n, sizeof *names, hd_by_str);
        const size_t k = strlen(dir) + strlen(names[0]) + 2;
        if ((*first = malloc(k))) snprintf(*first, k, "%s/%s", dir, names[0]);
        if (n > 1) fprintf(stderr, "[gpu] %d .aether files in %s: using %s, the first by name\n", n, dir, names[0]);
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
    return n;
}
/* PATH: a .aether file, or a folder with one (the first by name) or with textures.ini. In a folder with
 * neither, its subfolder named GAME_ID, when that is one of the releases above. 1: a pack is open; *used: what */
static int hd_pack_open(HdPack *p, const char *path, const char *game_id, char *used, size_t used_n) {
    struct stat st;
    if (used_n) used[0] = 0;
    if (!path || !*path || stat(path, &st)) return 0;
    if (!S_ISDIR(st.st_mode)) { snprintf(used, used_n, "%s", path); return hd_open_packed(p, path); }
    char *a = NULL;
    if (hd_find_aether(path, &a)) {
        const int r = a && hd_open_packed(p, a);
        if (a) snprintf(used, used_n, "%s", a);
        free(a);
        return r;
    }
    const int r = hd_open_ini(p, path);
    if (r >= 0) { snprintf(used, used_n, "%s", path); return r; }
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (!hd_game_id_ok(game_id) || !strcmp(base, game_id)) return 0;  /* never the same folder twice */
    char sub[1024];
    if (snprintf(sub, sizeof sub, "%s/%s", path, game_id) >= (int)sizeof sub || stat(sub, &st) || !S_ISDIR(st.st_mode)) return 0;
    if (hd_find_aether(sub, &a)) {
        const int r2 = a && hd_open_packed(p, a);
        if (a) snprintf(used, used_n, "%s", a);
        free(a);
        return r2;
    }
    snprintf(used, used_n, "%s", sub);
    return hd_open_ini(p, sub) > 0;
}
#endif
