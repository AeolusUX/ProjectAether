/* Included after the renderer's command and target declarations. */
enum { PASS_COLOR = 1, PASS_DEPTH = 2, PASS_STENCIL = 4 };

/* Only accept gpu_rect's exact two triangles, including adjacent vertical
 * strips merged into a single draw. Bounds alone cannot prove coverage. */
static unsigned pass_clear(const Cmd *c, const Target *t, uint64_t key,
                           const GpuVertex *vertices, size_t count) {
    if (c->indexed || c->tex || t->ms || c->fu.mode[0] != GPU_F_CLEAR ||
        c->scissor.x || c->scissor.y || c->scissor.w != t->w || c->scissor.h != t->h ||
        !c->count || c->count % 6 || c->first > count || c->count > count - c->first ||
        (key & 1) || (key >> 49) || ((key >> 16) & 7) != 1) return 0;

    unsigned mask = (key >> 12) & 15;
    if (mask && mask != 15) return 0;  /* RGB-only must preserve alpha */
    unsigned bits = (mask ? PASS_COLOR : 0) | (((key >> 19) & 1) ? PASS_DEPTH : 0);
    if ((key >> 20) & 1) {
        /* ALWAYS, REPLACE on pass, every stencil bit writable. */
        if (((key >> 21) & 7) != 1 || ((key >> 30) & 7) != 2 ||
            ((key >> 41) & 255) != 255) return 0;
        bits |= PASS_STENCIL;
    }
    if (!bits) return 0;
    const GpuVertex *v = vertices + c->first;
    float edge = 0;
    for (uint32_t i = 0; i < c->count; i += 6) {
        const GpuVertex *q = v + i;
        float right = q[1].x;
        if (!(right > edge && right <= t->w)) return 0;
        for (int j = 0; j < 6; ++j) {
            float x = (j == 1 || j == 4 || j == 5) ? right : edge;
            float y = (j == 2 || j == 3 || j == 5) ? (float)t->h : 0;
            if (q[j].x != x || q[j].y != y || q[j].w != 1 || q[j].z != 0 ||
                memcmp(q[j].c0, v->c0, 4)) return 0;
        }
        edge = right;
    }
    return edge == t->w ? bits : 0;
}

/* A non-draw ends a pass, but copy/upload/blit commands only touch colour.
 * Never infer that the last use in a submission is the last use in the game. */
static void plan_passes(void) {
    Cmd *previous[MAX_TARGETS] = {0};
    int current = -1;
    for (size_t i = 0; i < g_ncmds; ++i) {
        Cmd *c = &g_cmds[i];
        if (c->kind != CMD_DRAW) { current = -1; continue; }
        if (!drawable(c) || current == c->target) continue;
        current = c->target;
        c->fold = c->discard = 0;
        if (c->fu.mode[0] & GPU_F_CLEAR) {
            ++g_clear_candidates;
            unsigned bits = pass_clear(c, &g_targets[current], g_pipes[c->pipe].key, g_verts, g_nverts);
            if (g_fold) c->fold = bits;
            if (g_discard && previous[current])
                previous[current]->discard = bits & (PASS_DEPTH | PASS_STENCIL);
        }
        previous[current] = c;
    }
}
