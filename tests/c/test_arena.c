/* runtime/gles/rt_gpu_arena.h with a stand-in GL that records every object and binding: each part of the
 * arena failing in turn (P08) leaves no buffer, vertex array, texture or mapping behind and the bindings as they
 * were, and the batches then go the old way; a fence that could not show its frame done turns the arena off at
 * the next frame, on the thread that owns it (B11). No GPU is used. */
#define _GNU_SOURCE
#include <GLES3/gl32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- the stand-in GL ------------------------------------------------------------------------------------------- */
enum { MAXN = 256 };
static int live_buf[MAXN], live_vao[MAXN], live_tex[MAXN], mapped[MAXN];
static GLuint next_name = 1, bound_array, bound_texbuf, bound_vao, bound_tex_buffer;
static int fail_map_array, fail_map_texbuf, fail_storage, fail_texrange, fail_gen_vao;
static GLenum pending_error;
static int calls_unmap_wrong;  /* glUnmapBuffer with a buffer bound that is not mapped */
static size_t mapped_bytes;
static void *maps[MAXN];
static void gen(GLsizei n, GLuint *out, int *live) { for (GLsizei i = 0; i < n; i++) { out[i] = next_name++; live[out[i]] = 1; } }
static void del(GLsizei n, const GLuint *in, int *live) { for (GLsizei i = 0; i < n; i++) if (in[i]) live[in[i]] = 0; }
void glGenBuffers(GLsizei n, GLuint *b) { gen(n, b, live_buf); }
void glDeleteBuffers(GLsizei n, const GLuint *b) {
    for (GLsizei i = 0; i < n; i++) {
        if (b[i] && mapped[b[i]]) { mapped[b[i]] = 0; free(maps[b[i]]); maps[b[i]] = NULL; }  /* GL unmaps a deleted buffer */
        if (b[i] == bound_array) bound_array = 0;
        if (b[i] == bound_texbuf) bound_texbuf = 0;
    }
    del(n, b, live_buf);
}
void glGenVertexArrays(GLsizei n, GLuint *v) { if (fail_gen_vao) { pending_error = GL_OUT_OF_MEMORY; for (GLsizei i = 0; i < n; i++) v[i] = 0; return; } gen(n, v, live_vao); }
void glDeleteVertexArrays(GLsizei n, const GLuint *v) { for (GLsizei i = 0; i < n; i++) if (v[i] == bound_vao) bound_vao = 0; del(n, v, live_vao); }
void glGenTextures(GLsizei n, GLuint *t) { gen(n, t, live_tex); }
void glDeleteTextures(GLsizei n, const GLuint *t) { for (GLsizei i = 0; i < n; i++) if (t[i] == bound_tex_buffer) bound_tex_buffer = 0; del(n, t, live_tex); }
void glBindBuffer(GLenum target, GLuint b) { if (target == GL_ARRAY_BUFFER) bound_array = b; else if (target == GL_TEXTURE_BUFFER) bound_texbuf = b; }
void glBindVertexArray(GLuint v) { bound_vao = v; }
void glBindTexture(GLenum target, GLuint t) { if (target == GL_TEXTURE_BUFFER) bound_tex_buffer = t; }
static GLuint bound(GLenum target) { return target == GL_ARRAY_BUFFER ? bound_array : target == GL_TEXTURE_BUFFER ? bound_texbuf : 0; }
void *glMapBufferRange(GLenum target, GLintptr off, GLsizeiptr len, GLbitfield fl) {
    (void)off; (void)fl;
    if ((target == GL_ARRAY_BUFFER && fail_map_array) || (target == GL_TEXTURE_BUFFER && fail_map_texbuf)) { pending_error = GL_OUT_OF_MEMORY; return NULL; }
    GLuint b = bound(target);
    maps[b] = calloc(1, (size_t)len);
    mapped[b] = 1;
    mapped_bytes += (size_t)len;
    return maps[b];
}
GLboolean glUnmapBuffer(GLenum target) {
    GLuint b = bound(target);
    if (!b || !mapped[b]) { calls_unmap_wrong++; pending_error = GL_INVALID_OPERATION; return GL_FALSE; }
    mapped[b] = 0; free(maps[b]); maps[b] = NULL;
    return GL_TRUE;
}
void glTexBufferRange(GLenum t, GLenum f, GLuint b, GLintptr o, GLsizeiptr s) { (void)t; (void)f; (void)b; (void)o; (void)s; if (fail_texrange) pending_error = GL_INVALID_VALUE; }
GLenum glGetError(void) { GLenum e = pending_error; pending_error = GL_NO_ERROR; return e; }
void glGetIntegerv(GLenum p, GLint *v) {
    *v = p == GL_VERTEX_ARRAY_BINDING ? (GLint)bound_vao : p == GL_ARRAY_BUFFER_BINDING ? (GLint)bound_array
       : p == GL_TEXTURE_BUFFER_BINDING ? (GLint)bound_texbuf : p == GL_TEXTURE_BINDING_BUFFER ? (GLint)bound_tex_buffer : 0;
}
static void storage(GLenum t, GLsizeiptr s, const void *d, GLbitfield f) { (void)t; (void)s; (void)d; (void)f; if (fail_storage) pending_error = GL_OUT_OF_MEMORY; }
static int layouts;
static void layout(void) { layouts++; }

/* gl_proxy.c's fences, as the arena sees them */
static int fence_lost, fences_set, fence_waits;
void px_fence(int i) { (void)i; fences_set++; }
void px_fence_wait(int i) { (void)i; fence_waits++; }
int px_fence_lost(void) { return fence_lost; }

#include "rt_gpu_arena.h"

static int g_pass, g_fail;
#define CHECK(what, cond) do { if (cond) { g_pass++; printf("ok   %s\n", what); } else { g_fail++; printf("FAIL %s (line %d)\n", what, __LINE__); } } while (0)
static int count(const int *a) { int n = 0; for (int i = 0; i < MAXN; i++) n += a[i]; return n; }
static void reset(void) {
    for (int i = 0; i < MAXN; i++) if (maps[i]) { free(maps[i]); maps[i] = NULL; }
    memset(live_buf, 0, sizeof live_buf); memset(live_vao, 0, sizeof live_vao); memset(live_tex, 0, sizeof live_tex); memset(mapped, 0, sizeof mapped);
    fail_map_array = fail_map_texbuf = fail_storage = fail_texrange = fail_gen_vao = 0;
    pending_error = GL_NO_ERROR; calls_unmap_wrong = 0; mapped_bytes = 0; fence_lost = 0;
    g_ar = g_arp = NULL; g_ar_bo = g_arp_bo = g_ar_hw_vao = g_ar_sw_vao = 0; memset(g_arp_tex, 0, sizeof g_arp_tex);
    g_ar_mapped = g_arp_mapped = 0; g_ar_seg = 0; g_ar_pos = 0; next_name = 50;
    /* what the renderer has bound before: its own buffers */
    bound_vao = 40; bound_array = 41; bound_texbuf = 42; bound_tex_buffer = 43;
    live_vao[40] = live_buf[41] = live_buf[42] = live_tex[43] = 1;
}
static int nothing_left(void) {
    return count(live_buf) == 2 && count(live_vao) == 1 && count(live_tex) == 1 && count(mapped) == 0 && !g_ar && !g_arp
        && !g_ar_bo && !g_arp_bo && !g_ar_hw_vao && !g_ar_sw_vao && !g_arp_tex[0] && !g_arp_tex[7] && !g_ar_mapped && !g_arp_mapped;
}
static int bindings_kept(void) { return bound_vao == 40 && bound_array == 41 && bound_texbuf == 42 && bound_tex_buffer == 43; }

static void failing(const char *name, int *knob) {
    reset(); *knob = 1;
    ar_init(storage, layout, layout);
    char m[160];
    snprintf(m, sizeof m, "P08 %s: no buffer, vertex array, texture or mapping left, every handle cleared", name);
    CHECK(m, nothing_left());
    snprintf(m, sizeof m, "P08 %s: only mapped buffers unmapped, each with itself bound; no GL error left", name);
    CHECK(m, calls_unmap_wrong == 0 && pending_error == GL_NO_ERROR);
    snprintf(m, sizeof m, "P08 %s: the renderer's bindings as they were", name);
    CHECK(m, bindings_kept());
    snprintf(m, sizeof m, "P08 %s: the batches go the old way", name);
    char v[64] = { 1 };
    CHECK(m, ar_put(v, sizeof v, 4) == -1);
}

int main(void) {
    reset();
    ar_init(storage, layout, layout);
    CHECK("arena: made: 32 MiB mapped in two buffers, both layouts set", g_ar && g_arp && mapped_bytes == ((size_t)32 << 20) && count(mapped) == 2 && layouts == 2);
    CHECK("arena: 8 parameter windows and 2 vertex arrays", count(live_tex) == 1 + AR_SEGS * AR_WINS && count(live_vao) == 1 + 2);
    char v[64]; memset(v, 7, sizeof v);
    ptrdiff_t o = ar_put(v, sizeof v, 32);
    CHECK("arena: a batch goes into it", o == 0 && !memcmp(g_ar, v, sizeof v));
    ar_next_frame();
    CHECK("arena: the next frame fences this quarter and waits for the next one's fence", fences_set == 1 && fence_waits == 1 && g_ar_seg == 1 && g_ar);
    CHECK("arena: and starts at its beginning", ar_put(v, sizeof v, 32) == (ptrdiff_t)AR_SEG);
    fence_lost = 1;
    ar_next_frame();
    CHECK("B11: a fence that failed turns the arena off at the next frame, by its owner", !g_ar && !g_arp && ar_put(v, sizeof v, 4) == -1);
    ar_next_frame();
    CHECK("B11: after that no fences are set or waited for", fences_set == 2 && fence_waits == 2);
    ar_release();
    CHECK("arena: released at the end like after a failure", nothing_left() && calls_unmap_wrong == 0);

    failing("the vertex buffer does not map", &fail_map_array);
    failing("the parameter buffer does not map", &fail_map_texbuf);
    failing("the storage cannot be made", &fail_storage);
    failing("a parameter window fails", &fail_texrange);
    failing("a vertex array cannot be made", &fail_gen_vao);
    reset();
    ar_init(NULL, layout, layout);
    CHECK("P08 no glBufferStorageEXT: nothing is made", nothing_left() && bindings_kept());

    printf("arena: %d passed, %d failed\n", g_pass, g_fail);
    reset();
    return g_fail != 0;
}
