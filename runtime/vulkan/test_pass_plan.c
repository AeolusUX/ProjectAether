/* Host-only unit test. Compile with section GC to discard SDL entry points. */
#include <assert.h>
#include "rt_gpu_hw.c"

static void rect(GpuVertex *v, int left, int right) {
    const int x[] = {left,right,left,left,right,right}, y[] = {0,0,272,272,0,272};
    for (int i = 0; i < 6; ++i)
        v[i] = (GpuVertex){.x=x[i], .y=y[i], .w=1, .c0={11,22,33,44}};
}

int main(void) {
    GpuVertex vertices[12];
    rect(vertices, 0, 240);
    rect(vertices+6, 240, 480);
    Target target = {.w=480, .h=272};
    Cmd clear = {.kind=CMD_DRAW, .scissor={0,0,480,272}, .count=12, .stencil_ref=44};
    clear.fu.mode[0] = GPU_F_CLEAR;
    uint64_t depth = (1u<<16) | (1u<<19);
    uint64_t full = depth | (15u<<12) | (3u<<20) | (2ull<<30) | (255ull<<41);
#define CHECK(k) pass_clear(&clear,&target,(k),vertices,12)
    assert(CHECK(full)==7 && CHECK(depth)==PASS_DEPTH);
    assert(!CHECK(full ^ (8u<<12)) && !CHECK(full ^ (1ull<<41)));
    assert(!CHECK(full | 1) && !CHECK(full ^ (1u<<16)) && !CHECK(full | (1ull<<49)));
    clear.scissor.w--;
    assert(!CHECK(full));
    clear.scissor.w++;
    clear.indexed=true;
    assert(!CHECK(full));
    clear.indexed=false;
    clear.fu.mode[0] |= GPU_F_ZRANGE;
    assert(!CHECK(full));
    clear.fu.mode[0] = GPU_F_CLEAR;
    clear.count=6;
    assert(!CHECK(full));
    clear.count=12;
    vertices[7].z=1;
    assert(!CHECK(full));
    vertices[7].z=0;
    vertices[11].c0[0]++;
    assert(!CHECK(full));
    rect(vertices+6,241,480);
    assert(!CHECK(full));
    rect(vertices+6,240,480);
    vertices[3].x=1;
    assert(!CHECK(full));
    rect(vertices,0,240);
    clear.first=1;
    assert(!CHECK(full));
    clear.first=0;
    target.ms=(void*)1;
    assert(!CHECK(full));
    target.ms=NULL;

    Cmd draw=clear;
    draw.fu.mode[0]=0;
    Cmd other=draw;
    other.target=1;
    Cmd copy={.kind=CMD_COPY};
    Cmd list[]={draw,clear,other,copy,clear,copy,draw};
    g_cmds=list;
    g_ncmds=sizeof(list)/sizeof(*list);
    g_targets[0]=g_targets[1]=target;
    g_pipes[0].p=(void*)1;
    g_pipes[0].key=full;
    g_verts=vertices;
    g_nverts=12;
    g_fold=g_discard=true;
    plan_passes();
    assert(list[0].discard==6 && !list[1].fold && !list[2].discard);
    assert(list[4].fold==7 && !list[4].discard && !list[6].discard);
    g_discard=false;
    plan_passes();
    assert(!list[0].discard && list[4].fold==7);
    g_discard=true;
    g_fold=false;
    g_pipes[0].key=depth;
    plan_passes();
    assert(list[0].discard==PASS_DEPTH && !list[4].fold);
    list[4].scissor.h=271;
    plan_passes();
    assert(!list[0].discard);
    puts("Vulkan pass planner tests passed");
    return 0;
}
