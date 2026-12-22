/* The arena of rt_gpu_gles.c (included there once): vertices, indices and parameter blocks of the batches go
 * straight into buffers that stay mapped (GL_EXT_buffer_storage). A batch used to fill three buffers of its own
 * with glBufferData, which cost the GL thread about 10 ms a frame in fights and one more copy. A quarter of each
 * buffer holds one frame, with a fence: the quarter is written again only when its fence says the GPU is done
 * with it (gl_proxy.c). A batch that does not fit goes the old way. BIFROST_NO_ARENA=1: all of them.
 *
 * Kept apart so that tests/c/test_arena.c can build it with a stand-in GL: the includer has the GL and SDL
 * headers, and px_fence, px_fence_wait and px_fence_lost (gl_proxy_present.h). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AR_SEGS 4
#define AR_SEG ((size_t)6 << 20)
#define AR_WIN 65536u  /* texels in a parameter window: what GLES 3.2 guarantees for a texture buffer */
#define AR_WINS 2      /* windows per frame */
#define AR_PSIZE ((size_t)AR_SEGS * AR_WINS * AR_WIN * 16)
static uint8_t *g_ar, *g_arp;
static GLuint g_ar_bo, g_arp_bo, g_ar_hw_vao, g_ar_sw_vao, g_arp_tex[AR_SEGS * AR_WINS];
static int g_ar_mapped, g_arp_mapped;  /* each buffer's own mapping, also when the other one failed */
static int g_ar_seg, g_arp_win;
static size_t g_ar_pos;       /* in the frame's quarter */
static uint32_t g_arp_pos;    /* in the window */
static unsigned long long g_ar_miss;

/* offset in the buffer, a multiple of `align` (the vertex size: GL counts whole vertices), or -1 */
static ptrdiff_t ar_put(const void *data, size_t size, size_t align) {
    if (!g_ar) return -1;
    size_t end = (size_t)(g_ar_seg + 1) * AR_SEG, o = (size_t)g_ar_seg * AR_SEG + g_ar_pos;
    o = (o + align - 1) / align * align;
    if (o + size > end) { g_ar_miss++; return -1; }
    memcpy(g_ar + o, data, size);
    g_ar_pos = o + size - (size_t)g_ar_seg * AR_SEG;
    return (ptrdiff_t)o;
}

/* At the end of a frame, on the thread that records the GL calls (the arena's owner). The next quarter is used
 * once its fence is done. When a fence could not show that (it was not made, its wait failed, or it took too
 * long and the GL thread waited for the whole GPU instead), the arena is turned off here, by its owner, between
 * two frames: every later batch uploads buffers of its own. The mappings stay until the context goes. */
static void ar_next_frame(void) {
    if (!g_ar) return;
    px_fence(g_ar_seg);
    g_ar_seg = (g_ar_seg + 1) % AR_SEGS;
    px_fence_wait(g_ar_seg);
    g_ar_pos = 0;
    g_arp_win = 0;
    g_arp_pos = 0;
    if (px_fence_lost()) {
        g_ar = g_arp = NULL;
        fprintf(stderr, "[gpu] the mapped buffers are off from here on: every batch uploads buffers of its own\n");
    }
}

/* the bindings the arena changes: vertex array, array buffer, texture buffer, buffer texture */
static void ar_bindings(GLint b[4]) {
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &b[0]);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &b[1]);
    glGetIntegerv(GL_TEXTURE_BUFFER_BINDING, &b[2]);
    glGetIntegerv(GL_TEXTURE_BINDING_BUFFER, &b[3]);
}
/* On the context's thread: everything ar_init made, unmapped with its own buffer bound, deleted, and the handles
 * cleared; then the bindings in b (taken before) put back, but for names of the arena's own. */
static void ar_free(const GLint b[4]) {
    GLint vao = b[0], array = b[1], texbuf = b[2], tex = b[3];
    if (g_ar_mapped) { glBindBuffer(GL_ARRAY_BUFFER, g_ar_bo); glUnmapBuffer(GL_ARRAY_BUFFER); }
    if (g_arp_mapped) { glBindBuffer(GL_TEXTURE_BUFFER, g_arp_bo); glUnmapBuffer(GL_TEXTURE_BUFFER); }
    g_ar_mapped = g_arp_mapped = 0;
    g_ar = g_arp = NULL;
    const GLuint vaos[2] = { g_ar_hw_vao, g_ar_sw_vao }, bufs[2] = { g_ar_bo, g_arp_bo };
    for (int i = 0; i < 2; i++) {  /* a deleted name that was bound reads back as 0: restore only the others */
        if ((GLuint)vao == vaos[i]) vao = 0;
        if ((GLuint)array == bufs[i]) array = 0;
        if ((GLuint)texbuf == bufs[i]) texbuf = 0;
    }
    for (int i = 0; i < AR_SEGS * AR_WINS; i++) if ((GLuint)tex == g_arp_tex[i]) tex = 0;
    if (g_ar_hw_vao || g_ar_sw_vao) { glBindVertexArray(0); glDeleteVertexArrays(2, vaos); }
    int texs = 0;
    for (int i = 0; i < AR_SEGS * AR_WINS; i++) texs |= g_arp_tex[i] != 0;
    if (texs) glDeleteTextures(AR_SEGS * AR_WINS, g_arp_tex);
    if (g_ar_bo || g_arp_bo) glDeleteBuffers(2, bufs);
    g_ar_hw_vao = g_ar_sw_vao = g_ar_bo = g_arp_bo = 0;
    memset(g_arp_tex, 0, sizeof(g_arp_tex));
    glBindVertexArray((GLuint)vao);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)array);
    glBindBuffer(GL_TEXTURE_BUFFER, (GLuint)texbuf);
    glBindTexture(GL_TEXTURE_BUFFER, (GLuint)tex);
}
/* at the end, or when the arena is not wanted any more: the bindings as they are now are kept */
static void ar_release(void) {
    GLint b[4] = { 0, 0, 0, 0 };
    ar_bindings(b);
    ar_free(b);
}

#ifndef GL_MAP_PERSISTENT_BIT_EXT
#define GL_MAP_PERSISTENT_BIT_EXT 0x0040
#define GL_MAP_COHERENT_BIT_EXT 0x0080
#endif
typedef void (*BufferStorageFn)(GLenum, GLsizeiptr, const void *, GLbitfield);
/* during start-up, when the GL context is still this thread's; hw and sw set the vertex layouts of a vertex
 * array. Any part that fails leaves nothing behind: the batches then upload buffers of their own. */
static void ar_init(BufferStorageFn storage, void (*hw)(void), void (*sw)(void)) {
    if (!storage) return;
    const GLbitfield fl = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
    while (glGetError() != GL_NO_ERROR) {}  /* only this one's errors count below */
    GLint was[4] = { 0, 0, 0, 0 };
    ar_bindings(was);
    glGenBuffers(1, &g_ar_bo);
    glGenBuffers(1, &g_arp_bo);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, g_ar_bo);
    storage(GL_ARRAY_BUFFER, (GLsizeiptr)(AR_SEGS * AR_SEG), NULL, fl);
    uint8_t *a = glMapBufferRange(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(AR_SEGS * AR_SEG), fl);
    g_ar_mapped = a != NULL;
    glBindBuffer(GL_TEXTURE_BUFFER, g_arp_bo);
    storage(GL_TEXTURE_BUFFER, (GLsizeiptr)AR_PSIZE, NULL, fl);
    uint8_t *p = glMapBufferRange(GL_TEXTURE_BUFFER, 0, (GLsizeiptr)AR_PSIZE, fl);
    g_arp_mapped = p != NULL;
    glGenTextures(AR_SEGS * AR_WINS, g_arp_tex);
    for (int i = 0; i < AR_SEGS * AR_WINS; i++) {
        glBindTexture(GL_TEXTURE_BUFFER, g_arp_tex[i]);
        glTexBufferRange(GL_TEXTURE_BUFFER, GL_RGBA32F, g_arp_bo, (GLintptr)((size_t)i * AR_WIN * 16), (GLsizeiptr)AR_WIN * 16);
    }
    glBindTexture(GL_TEXTURE_BUFFER, 0);
    glBindBuffer(GL_TEXTURE_BUFFER, 0);
    glGenVertexArrays(1, &g_ar_hw_vao);
    glBindVertexArray(g_ar_hw_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_ar_bo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_ar_bo);
    hw();
    glGenVertexArrays(1, &g_ar_sw_vao);
    glBindVertexArray(g_ar_sw_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_ar_bo);
    sw();
    glBindVertexArray(0);
    int bad = !a || !p;
    for (GLenum e; (e = glGetError()) != GL_NO_ERROR;) bad = 1;
    if (bad) {
        ar_free(was);
        while (glGetError() != GL_NO_ERROR) {}
        fprintf(stderr, "[gpu] no arena: every batch uploads buffers of its own\n");
        return;
    }
    g_ar = a;
    g_arp = p;
    printf("[gpu] batches go into mapped buffers (%zu MB)\n", (AR_SEGS * AR_SEG + AR_PSIZE) >> 20);
}
