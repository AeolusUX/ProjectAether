/* runtime/gles/rt_hd_load.h on a PC, without GL: the queue, the readers and their limits, retries, letting go,
 * and which pack is opened. Fixtures from tests/c/run-hd-load.sh (synthetic pictures, no game data). ARG: their folder */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
static uint8_t *test_png(const void *png, size_t n, uint32_t *w, uint32_t *h);
#define HD_PNG_DECODE test_png
#include "../../runtime/gles/rt_hd_load.h"

#include <math.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-value"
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
#include "../../tools/hdpack/stb_image.h"
#pragma GCC diagnostic pop

static int g_decodes;
static uint8_t *test_png(const void *png, size_t n, uint32_t *w, uint32_t *h) {
    int x, y, c;
    g_decodes++;
    uint8_t *d = stbi_load_from_memory(png, (int)n, &x, &y, &c, 4);
    if (d) { *w = (uint32_t)x; *h = (uint32_t)y; }
    return d;
}

static int g_fail, g_pass;
#define CHECK(what, cond) do { if (cond) g_pass++; else { g_fail++; printf("FAIL %s (line %d)\n", what, __LINE__); } } while (0)

/* the way the audited revision made a texture's levels: all of them at full size, then the larger dropped */
static uint8_t *ref_chain(const uint8_t *px, uint32_t w, uint32_t h, int *nl_out, uint32_t *ow, uint32_t *oh, size_t *bytes) {
    int nl;
    const size_t all = hd_chain(w, h, &nl);
    uint8_t *out = malloc(all);
    memcpy(out, px, (size_t)w * h * 4);
    uint8_t *s = out;
    for (uint32_t x = w, y = h; x > 1 || y > 1;) { uint8_t *q = s + (size_t)x * y * 4; hd_half(s, q, &x, &y); s = q; }
    size_t skip = 0;
    for (; w > 512 || h > 512; nl--) { skip += (size_t)w * h * 4; w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1; }
    memmove(out, out + skip, all - skip);
    *nl_out = nl; *ow = w; *oh = h; *bytes = all - skip;
    return out;
}
static void same_levels(uint32_t w, uint32_t h, unsigned seed) {
    uint8_t *px = malloc((size_t)w * h * 4);
    srand(seed);
    for (size_t i = 0; i < (size_t)w * h * 4; i++) px[i] = (uint8_t)rand();
    int nl; uint32_t rw, rh; size_t rb;
    uint8_t *ref = ref_chain(px, w, h, &nl, &rw, &rh, &rb);
    struct HdJob j = { 0 };
    hd_finish(&j, px, w, h);
    char what[80];
    snprintf(what, sizeof what, "levels made smaller first are the same as before: %ux%u", w, h);
    CHECK(what, j.data && j.w == (int)rw && j.h == (int)rh && j.nl == nl && j.bytes == rb && !memcmp(j.data, ref, rb));
    free(ref); free(j.data);
}

/* --- the queue, with a stand-in for GL that copies a while after it is given a texture --- */
static size_t g_owed;
static size_t owed(void) { return __atomic_load_n(&g_owed, __ATOMIC_ACQUIRE); }
static void *run_worker(void *p) { hd_worker(p); return NULL; }
static void stop_worker(HdPack *p, pthread_t t) {
    pthread_mutex_lock(&p->m); p->stop = 1; pthread_cond_broadcast(&p->c); pthread_mutex_unlock(&p->m);
    pthread_join(t, NULL);
    p->stop = 0;
}
static unsigned read_of(HdPack *p) { pthread_mutex_lock(&p->m); const unsigned r = p->read; pthread_mutex_unlock(&p->m); return r; }
static void sleep_ms(int ms) { struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&ts, NULL); }

static void queue_tests(HdPack *p, const char *what, unsigned start, int jobs, size_t biggest) {
    p->in = p->read = p->out = start;
    pthread_t t;
    pthread_create(&t, NULL, run_worker, p);
    int asked = 0, taken = 0, order_ok = 1, bound_ok = 1, data_ok = 1;
    size_t gl[8] = { 0 };  /* what GL holds, frame by frame: freed three frames later */
    for (int frame = 0; taken < jobs && frame < 200000; frame++) {
        while (asked < jobs && hd_q_ask(p, asked % (int)p->n)) asked++;
        __atomic_sub_fetch(&g_owed, gl[frame % 3], __ATOMIC_RELEASE);
        gl[frame % 3] = 0;
        struct HdJob j;
        for (int k = 0; k < 2 && hd_q_take(p, &j); k++) {
            if (j.at != taken % (int)p->n) order_ok = 0;
            if (!j.data || j.fail != HD_OK) data_ok = 0;
            pthread_mutex_lock(&p->m);
            if (p->pending + owed() > HD_PENDING_LIMIT + biggest) bound_ok = 0;
            pthread_mutex_unlock(&p->m);
            __atomic_add_fetch(&g_owed, j.bytes, __ATOMIC_RELEASE);
            gl[frame % 3] += j.bytes;
            free(j.data);
            taken++;
        }
        if (frame % 4 == 0) sleep_ms(1);
    }
    stop_worker(p, t);
    for (int i = 0; i < 3; i++) __atomic_sub_fetch(&g_owed, gl[i], __ATOMIC_RELEASE);
    char m[160];
    snprintf(m, sizeof m, "%s: every job taken once, in order (%d of %d)", what, taken, jobs); CHECK(m, taken == jobs && order_ok);
    snprintf(m, sizeof m, "%s: each one read", what); CHECK(m, data_ok);
    snprintf(m, sizeof m, "%s: read and not yet copied stays within %zu MB and one texture (peak %zu KB read and not taken)", what, HD_PENDING_LIMIT >> 20, p->peak >> 10);
    CHECK(m, bound_ok);
    printf("figure %s: %d jobs, the reader waited %llu times, at most %zu KB read and not yet taken\n", what, jobs, p->waits, p->peak >> 10);
}

static unsigned g_dropped[64], g_ndropped;
static void drop(uint32_t at) { if (g_ndropped < 64) g_dropped[g_ndropped++] = at; }

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "test_hd_load FIXTURES\n"); return 2; }
    const char *F = argv[1];
    char path[1024], used[1024];

    /* P02: levels made after making the picture smaller, the same bytes as before */
    same_levels(1024, 768, 1); same_levels(2048, 2048, 2); same_levels(700, 300, 3); same_levels(513, 1, 4);
    same_levels(1, 2048, 5); same_levels(3, 5, 6); same_levels(1, 1, 7); same_levels(512, 512, 8);

    /* a pack as it is */
    HdPack r;
    hd_pack_init(&r);
    snprintf(path, sizeof path, "%s/raw", F);
    CHECK("raw: opens its textures.ini", hd_pack_open(&r, path, "UCUS98653", used, sizeof used) == 1 && r.file && r.n > 0);
    int at_ok = -1, at_k4 = -1, at_big = -1, at_link = -1, at_mips = -1, at_flat = -1, at_cut = -1, at_missing = -1, at_out = -1, at_sub = -1;
    for (uint32_t i = 0; i < r.n; i++) {
        const char *n = r.file[i];
        if (!strcmp(n, "ok.png")) at_ok = (int)i;
        else if (!strcmp(n, "k4.png")) at_k4 = (int)i;
        else if (!strcmp(n, "big.png")) at_big = (int)i;
        else if (!strcmp(n, "link.png")) at_link = (int)i;
        else if (!strcmp(n, "mips.dds")) at_mips = (int)i;
        else if (!strcmp(n, "flat.dds")) at_flat = (int)i;
        else if (!strcmp(n, "cut.png")) at_cut = (int)i;
        else if (!strcmp(n, "missing.png")) at_missing = (int)i;
        else if (!strcmp(n, "../out.png")) at_out = (int)i;
        else if (!strcmp(n, "sub/ok.png")) at_sub = (int)i;
    }
    CHECK("raw: a path out of the pack is not a texture", at_out < 0);
    CHECK("raw: every other line is there", at_ok >= 0 && at_k4 >= 0 && at_big >= 0 && at_link >= 0 && at_mips >= 0 && at_flat >= 0 && at_cut >= 0 && at_missing >= 0 && at_sub >= 0);
    CHECK("raw: the later of two lines for a name counts", r.dir[0].name == 0x00000001 && !strcmp(r.file[0], "ok.png"));
    struct HdJob j;
    int nl;
    if (at_ok >= 0) {
        j = (struct HdJob){ .at = at_ok }; hd_read_job(&r, &j);
        CHECK("raw: a 256x256 .png", j.fail == HD_OK && j.w == 256 && j.h == 256 && j.nl == 9 && j.bytes == hd_chain(256, 256, &nl));
        free(j.data);
    }
    if (at_k4 >= 0) {
        g_decodes = 0;
        j = (struct HdJob){ .at = at_k4 }; hd_read_job(&r, &j);
        CHECK("raw: a 4096x4096 .png ends as 512x512 with its levels", j.fail == HD_OK && j.w == 512 && j.h == 512 && j.bytes == hd_chain(512, 512, &nl) && g_decodes == 1);
        free(j.data);
    }
    if (at_big >= 0) {
        g_decodes = 0;
        j = (struct HdJob){ .at = at_big }; hd_read_job(&r, &j);
        CHECK("raw: a .png whose header says 8192x8192 is never decoded, and given up", j.fail == HD_BAD && !j.data && g_decodes == 0);
    }
    if (at_link >= 0) { j = (struct HdJob){ .at = at_link }; hd_read_job(&r, &j); CHECK("raw: a linked picture is not read", j.fail == HD_BAD && !j.data); }
    if (at_sub >= 0) { j = (struct HdJob){ .at = at_sub }; hd_read_job(&r, &j); CHECK("raw: nor one behind a linked folder", j.fail == HD_BAD && !j.data); }
    if (at_missing >= 0) { j = (struct HdJob){ .at = at_missing }; hd_read_job(&r, &j); CHECK("raw: a missing picture is given up", j.fail == HD_BAD && !j.data); }
    if (at_mips >= 0) {
        j = (struct HdJob){ .at = at_mips }; hd_read_job(&r, &j);
        CHECK("raw: a 2048x2048 .dds with levels: from its 512 level", j.fail == HD_OK && j.w == 512 && j.nl == 10);
        free(j.data);
    }
    if (at_flat >= 0) { j = (struct HdJob){ .at = at_flat }; hd_read_job(&r, &j); CHECK("raw: a .dds whose level is past its end is given up", j.fail == HD_BAD && !j.data); }
    if (at_cut >= 0) {
        j = (struct HdJob){ .at = at_cut }; hd_read_job(&r, &j);
        CHECK("raw: a cut .png with a good header may be tried again", j.fail == HD_TRANSIENT && !j.data);
        HdGl g = { 0 };
        uint64_t frame = 100, last = 0;
        int tries = 0, growing = 1;
        while (!g.bad && tries < 20) {
            if (!hd_may_ask(&g, frame)) { frame++; continue; }
            tries++;
            g.asked = 1;
            CHECK("retry: not asked for again while asked", !hd_may_ask(&g, frame));
            hd_note_fail(&g, HD_TRANSIENT, frame);
            if (g.retry_at - frame <= last && !g.bad) growing = 0;
            last = g.retry_at - frame;
        }
        CHECK("retry: given up after HD_FAILS tries", g.bad && tries == HD_FAILS);
        CHECK("retry: each wait longer than the last", growing);
        CHECK("retry: given up means never asked again", !hd_may_ask(&g, frame + 1000000));
    }
    HdGl gb = { 0 };
    hd_note_fail(&gb, HD_BAD, 5);
    CHECK("retry: a bad picture is given up at once", gb.bad);
    HdPack rq;
    hd_pack_init(&rq);
    snprintf(path, sizeof path, "%s/rawq", F);
    rq.owed = owed;
    CHECK("raw: a pack of 512x512 pictures opens", hd_pack_open(&rq, path, NULL, used, sizeof used) == 1);
    if (rq.n) queue_tests(&rq, "raw queue", 0, 120, hd_chain(512, 512, &nl));
    if (rq.n) {  /* nothing taken for a while: the reader stops near the limit instead of reading all 120 (168 MB) */
        const size_t one = hd_chain(512, 512, &nl);
        rq.in = rq.read = rq.out = 0; rq.waits = 0; rq.peak = 0;
        pthread_t t;
        pthread_create(&t, NULL, run_worker, &rq);
        for (int i = 0; i < 120; i++) hd_q_ask(&rq, i % (int)rq.n);
        for (int i = 0; i < 300; i++) {  /* until it waits (slower under a sanitizer), then a while more */
            pthread_mutex_lock(&rq.m); const unsigned long long w = rq.waits; pthread_mutex_unlock(&rq.m);
            if (w) break;
            sleep_ms(100);
        }
        sleep_ms(500);
        pthread_mutex_lock(&rq.m);
        const unsigned got = rq.read - rq.out;
        const size_t pend = rq.pending;
        pthread_mutex_unlock(&rq.m);
        CHECK("raw: not taken, the reader waits near the limit", pend <= HD_PENDING_LIMIT + one && got < 120 && rq.waits > 0);
        printf("figure raw, nothing taken: %u of 120 read, %zu KB held, %llu waits\n", got, pend >> 10, rq.waits);
        /* what GL still holds counts too */
        struct HdJob x;
        __atomic_store_n(&g_owed, HD_PENDING_LIMIT, __ATOMIC_RELEASE);  /* as if all of it went on to GL */
        while (hd_q_take(&rq, &x)) free(x.data);
        sleep_ms(100);  /* a read under way when it was taken ends */
        pthread_mutex_lock(&rq.m); const unsigned r0 = rq.read; pthread_mutex_unlock(&rq.m);
        sleep_ms(300);
        pthread_mutex_lock(&rq.m); const unsigned r1 = rq.read; pthread_mutex_unlock(&rq.m);
        CHECK("raw: while GL holds the limit, nothing more is read", r1 == r0);
        __atomic_store_n(&g_owed, 0, __ATOMIC_RELEASE);
        for (int i = 0; i < 3000 && read_of(&rq) == r1; i++) sleep_ms(1);
        CHECK("raw: once GL has copied it, reading goes on", read_of(&rq) != r1);
        stop_worker(&rq, t);
        while (hd_q_take(&rq, &x)) free(x.data);
    }

    /* a .aether */
    HdPack a;
    hd_pack_init(&a);
    snprintf(path, sizeof path, "%s/p.aether", F);
    setenv("AETHER_HD_WARM", "0", 1);
    CHECK("packed: opens", hd_pack_open(&a, path, NULL, used, sizeof used) == 1 && !a.file && a.n > 0 && a.map);
    CHECK("packed: AETHER_HD_WARM=0 reads nothing ahead", a.warm_to == 0);
    size_t biggest = 0;
    for (uint32_t i = 0; i < a.n; i++) if (a.dir[i].size > biggest) biggest = a.dir[i].size;
    j = (struct HdJob){ .at = 0 }; hd_read_job(&a, &j);
    CHECK("packed: a texture, as the file has it", j.fail == HD_OK && j.bytes == a.dir[0].size && !memcmp(j.data, a.map + a.dir[0].off, j.bytes));
    free(j.data);
    CHECK("packed: not in memory until read through", !hd_resident(&a, a.dir[0].off, a.dir[0].size));
    a.warmed = a.size;
    CHECK("packed: in memory once read through (a file in RAM)", hd_resident(&a, a.dir[0].off, a.dir[0].size));
    a.owed = owed;
    queue_tests(&a, "packed queue", 0, 3000, biggest);
    queue_tests(&a, "packed queue past the counters' wrap", 0xFFFFFFFFu - 300, 1000, biggest);
    pthread_t t;
    a.in = a.read = a.out = 0;
    struct HdJob e;
    CHECK("queue: nothing to take before anything is read", !hd_q_take(&a, &e));
    int n = 0;
    while (hd_q_ask(&a, 0)) n++;
    CHECK("queue: full at HD_Q asked for and not taken", n == HD_Q);
    pthread_create(&t, NULL, run_worker, &a);
    for (int i = 0; i < 2000 && read_of(&a) != a.in; i++) sleep_ms(1);
    CHECK("queue: still full once read, until taken", !hd_q_ask(&a, 0));
    while (hd_q_take(&a, &e)) free(e.data);
    stop_worker(&a, t);
    setenv("AETHER_HD_WARM", "1", 1);
    HdPack a2; hd_pack_init(&a2);
    CHECK("packed: AETHER_HD_WARM=1 reads all of it ahead", hd_pack_open(&a2, path, NULL, used, sizeof used) && a2.warm_to == a2.size);
    unsetenv("AETHER_HD_WARM");
    /* a failed read: the file cut after it was opened */
    snprintf(path, sizeof path, "%s/cut.aether", F);
    HdPack c; hd_pack_init(&c);
    CHECK("packed: a copy opens", hd_pack_open(&c, path, NULL, used, sizeof used) == 1);
    if (c.n) {
        uint32_t far = 0;
        for (uint32_t i = 0; i < c.n; i++) if (c.dir[i].off > c.dir[far].off) far = i;
        if (truncate(path, (off_t)c.dir[far].off)) perror("truncate");
        j = (struct HdJob){ .at = (int)far }; hd_read_job(&c, &j);
        CHECK("packed: a read past a cut file may be tried again", j.fail == HD_TRANSIENT && !j.data);
    }
    snprintf(path, sizeof path, "%s/bad.aether", F);
    HdPack b; hd_pack_init(&b);
    CHECK("packed: a table not sorted by name is not opened", !hd_pack_open(&b, path, NULL, used, sizeof used));

    /* B09: which pack */
    HdPack s; hd_pack_init(&s);
    snprintf(path, sizeof path, "%s/sel", F);
    CHECK("select: of two .aether files, the first by name", hd_pack_open(&s, path, "UCUS98653", used, sizeof used) && strstr(used, "/sel/a.aether"));
    HdPack s2; hd_pack_init(&s2);
    snprintf(path, sizeof path, "%s/nest", F);
    CHECK("select: GoS's folder inside, for UCUS98737", hd_pack_open(&s2, path, "UCUS98737", used, sizeof used) == 1 && strstr(used, "/nest/UCUS98737"));
    HdPack s3; hd_pack_init(&s3);
    CHECK("select: not for CoO, whose folder is not there", !hd_pack_open(&s3, path, "UCUS98653", used, sizeof used));
    HdPack s4; hd_pack_init(&s4);
    CHECK("select: not for an id the ports don't play", !hd_pack_open(&s4, path, "ULUS10000", used, sizeof used));
    HdPack s4e; hd_pack_init(&s4e);
    snprintf(path, sizeof path, "%s/nest3", F);
    CHECK("select: the European GoS's folder inside, for UCES01401", hd_pack_open(&s4e, path, "UCES01401", used, sizeof used) == 1 && strstr(used, "/nest3/UCES01401/a.aether"));
    HdPack s4f; hd_pack_init(&s4f);
    CHECK("select: not the European GoS's folder for v1.01 (UCES01473)", !hd_pack_open(&s4f, path, "UCES01473", used, sizeof used));
    snprintf(path, sizeof path, "%s/nest", F);
    HdPack s5; hd_pack_init(&s5);
    snprintf(path, sizeof path, "%s/UCUS98653", F);
    CHECK("select: a folder named after the game is not looked in twice", !hd_pack_open(&s5, path, "UCUS98653", used, sizeof used) && !strstr(used, "UCUS98653/UCUS98653"));
    HdPack s6; hd_pack_init(&s6);
    snprintf(path, sizeof path, "%s/nest2", F);
    CHECK("select: a .aether in the game's folder", hd_pack_open(&s6, path, "UCUS98653", used, sizeof used) == 1 && strstr(used, "/nest2/UCUS98653/a.aether") && !s6.file);
    HdPack s7; hd_pack_init(&s7);
    CHECK("select: nothing set, nothing opened", !hd_pack_open(&s7, NULL, "UCUS98653", used, sizeof used) && !hd_pack_open(&s7, "", "UCUS98653", used, sizeof used));
    HdPack s8; hd_pack_init(&s8);
    snprintf(path, sizeof path, "%s/noquick", F);
    CHECK("select: a textures.ini without hash = quick is not used", !hd_pack_open(&s8, path, "UCUS98653", used, sizeof used));

    /* letting go */
    HdGl g[8] = { 0 };
    size_t bytes = 0;
    const uint64_t frame = 10000;
    const uint64_t used_at[8] = { frame, frame - 1, frame - 2, frame - 700, frame - 5, frame - 3, frame - 4, frame - 650 };
    for (int i = 0; i < 8; i++) { g[i].tex = (unsigned)i + 1; g[i].bytes = 20u << 20; g[i].used = used_at[i]; bytes += g[i].bytes; }
    g_ndropped = 0;
    hd_evict_pick(g, 8, frame, &bytes, 0, 1, drop);
    CHECK("evict: over 96 MB, those not drawn for 600 frames go", g_ndropped == 2 && !g[3].tex && !g[7].tex && bytes == (size_t)120 << 20);
    g_ndropped = 0;
    hd_evict_pick(g, 8, frame, &bytes, 30u << 20, 0, drop);
    CHECK("evict: for more over 128 MB, the least recently drawn go first", g_ndropped >= 1 && g_dropped[0] == 4);
    CHECK("evict: never those drawn in this frame or the last", g[0].tex && g[1].tex);
    CHECK("evict: until under 96 MB with the new one", bytes + (30u << 20) <= HD_RESIDENT_SOFT || (g[2].tex == 0 && g[4].tex == 0 && g[5].tex == 0 && g[6].tex == 0));
    HdGl h2[2] = { { .tex = 1, .bytes = 200u << 20, .used = frame }, { .tex = 2, .bytes = 1, .used = frame - 1 } };
    size_t b2 = (200u << 20) + 1;
    g_ndropped = 0;
    hd_evict_pick(h2, 2, frame, &b2, 0, 1, drop);
    CHECK("evict: over the limit with only textures in use, none go", g_ndropped == 0 && h2[0].tex && h2[1].tex);

    printf("hd_load: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
