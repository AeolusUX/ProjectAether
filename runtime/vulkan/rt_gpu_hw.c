/* Hardware renderer on SDL3 GPU (Vulkan / Direct3D 12).
 *
 * rt_gesoft.c decodes, transforms, lights, clips and assembles the primitives exactly as for
 * the software renderer and hands finished triangles (PSP screen space) to rt_gpu_draw. Work
 * is recorded during the frame and submitted at the flip: one copy pass (vertices, new
 * textures), then the recorded commands in order (render passes, and copy passes for
 * render-to-texture snapshots and memory uploads), then the displayed framebuffer is drawn
 * into the window (runtime/shaders/post.hlsl).
 *
 * Framebuffers: a GPU render target (RGBA8) stands for a VRAM area of a given pitch and pixel
 * size. A draw to an address inside an existing target (the games draw into parts of a scratch
 * buffer by moving the framebuffer pointer) renders into that target at the matching offset.
 * A texture whose address, pitch and pixel size fall in what the GPU drew comes from the
 * target: the region is copied into a snapshot texture at that point of the command stream,
 * which is what the PSP reads from VRAM at that moment (also when a draw samples its own
 * target). Each target has its own depth-stencil buffer: the PSP keeps the stencil in the
 * alpha channel of the colour buffer, so it belongs with the colour target. A new target starts
 * from what is in memory; block transfers between targets are GPU copies, transfers into a
 * target are uploaded, and a target read directly (transfer source, CLUT) is read back into
 * PSP memory.
 *
 * Graphics options (docs/dev-history/phase13-graphics.md): a target's textures can be a multiple of its
 * size in PSP pixels (--res-scale). Everything recorded stays in PSP pixels (vertices, scissors,
 * rectangles) and is scaled when it runs: the viewport, scissors, snapshots and copies; memory
 * uploaded into a scaled target goes through a 1x staging texture that is scaled into it, and
 * the CPU reads a target back at 1x (point-sampled data, or box-filtered pictures). With
 * multisampling (--msaa) a target draws into a multisampled colour texture that is resolved into
 * its colour texture only when something reads that before the next pass (planned per frame,
 * plan_resolves); copies and uploads into the colour texture are copied back into the
 * multisampled one (unresolve).
 *
 * Not yet: CLUT textures indexing a target, logic ops, double blend factors. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "psp_rt.h"
#include "rt_frames.h"
#include "rt_ge.h"
#include "rt_ge_internal.h"
#include "rt_gpu.h"
#include "rt_gpu_hw.h"
#include "rt_host.h"
#include "rt_xbrz.h"

GpuOptions rt_gpu_opt;

/* --res-scale N and the other graphics options (options parsing for rt_main.c) */
int rt_gpu_option(int argc, char **argv, int *i) {
    const char *a = argv[*i], *v = *i + 1 < argc ? argv[*i + 1] : NULL;
    GpuOptions *o = &rt_gpu_opt;
    if (!strcmp(a, "--fxaa")) { o->fxaa = 1; return 1; }
    if (!strcmp(a, "--vsync")) { o->vsync = 1; return 1; }
    if (!strcmp(a, "--crt")) { o->crt = 1; return 1; }
    if (!strcmp(a, "--show-fps")) { o->show_fps = 1; return 1; }
    if (!strcmp(a, "--show-input")) { o->show_input = 1; return 1; }
    if (!strcmp(a, "--hud-edges")) { o->hud_edges = 1; return 1; }
    if (!strcmp(a, "--hdr")) {
        o->hdr = 1;
        if (v && (!strcmp(v, "scrgb") || !strcmp(v, "hdr10") || !strcmp(v, "auto"))) {
            o->hdr = !strcmp(v, "scrgb") ? 2 : !strcmp(v, "hdr10") ? 3 : 1;
            (*i)++;
        }
        return 1;
    }
    if (!v) return 0;
    if (!strcmp(a, "--res-scale")) o->res_scale = atoi(v);
    else if (!strcmp(a, "--fx-scale")) o->fx_scale = atoi(v);
    else if (!strcmp(a, "--msaa")) o->msaa = atoi(v);
    else if (!strcmp(a, "--aniso")) o->aniso = atoi(v);
    else if (!strcmp(a, "--lod-bias")) o->lod_bias = (float)atof(v);
    else if (!strcmp(a, "--paper-white")) o->paper_white = (float)atof(v);
    else if (!strcmp(a, "--peak-nits")) o->peak_nits = (float)atof(v);
    else if (!strcmp(a, "--sharpen")) o->sharpen = (float)atof(v);
    else if (!strcmp(a, "--fps")) o->fps = (float)atof(v);
    else if (!strcmp(a, "--texture-dump")) o->texture_dump = v;
    else if (!strcmp(a, "--texture-pack")) o->texture_pack = v;
    else if (!strcmp(a, "--tex-upscale")) o->tex_upscale = atoi(v) < 1 ? 1 : atoi(v) > 4 ? 4 : atoi(v);
    else if (!strcmp(a, "--gpu-power")) o->low_power = !strcmp(v, "low");
    else if (!strcmp(a, "--aspect")) {  /* W:H or a number */
        const char *colon = strchr(v, ':');
        double w = atof(v), h = colon ? atof(colon + 1) : 1.0;
        o->aspect = h > 0 && w / h >= 1.0 && w / h <= 4.0 ? (float)(w / h) : 0.0f;
    }
    else return 0;
    (*i)++;
    return 1;
}

#ifdef GOW_HAVE_SDL
#include <SDL3/SDL.h>
#include <pthread.h>

#include "gpu_shaders.h"
#include "ge_hw_spirv.h"
#include "ge_direct_spirv.h"
#include "subtle_glow_spirv.h"

#define DISP_W 480
#define DISP_H 272
#define MAX_TARGETS 64
#define MAX_PIPELINES 512
#define MAX_SAMPLERS 1024
#define MAX_SNAPS 512
#define TEX_SLOTS 16384  /* power of two */
#define F_SRCFIX 128u
#define F_TEXOPAQUE 256u
#define F_CLAMP_S 1024u
#define F_CLAMP_T 2048u
#define VRAM_LO 0x04000000u
#define VRAM_HI 0x04200000u

typedef struct {
    uint32_t addr, pitch;      /* base address, bytes per row */
    int bpp, fmt, w, h;        /* bytes per pixel, PSP pixel format, size in pixels */
    int s;                     /* scale: the textures are w*s x h*s */
    int ux0, uy0, ux1, uy1;    /* area drawn (or uploaded by transfers): [ux0, ux1) x [uy0, uy1) */
    SDL_GPUTexture *tex, *ds;  /* colour (resolved, when multisampled), depth-stencil */
    SDL_GPUTexture *ms;        /* multisampled colour, or NULL */
    int ds_init;
    uint64_t seq;              /* order of the latest write (the most recent target wins) */
    uint32_t version;          /* changes with every write (snapshot validity) */
    uint64_t drawn_frame;      /* frame of the latest GPU draw */
    uint64_t mem_hash;         /* display area of PSP memory when last uploaded */
    int8_t stencil_count;      /* -1 when arbitrary values are possible */
    uint8_t stencil_values[7]; /* possible nonzero values, including earlier frames */
    int stencil_dirty;         /* stencil written since its values were last copied into the alpha channel */
    int want_s;                /* scale to change to after the frame (0: none) */
} Target;
typedef struct { uint64_t key; SDL_GPUTexture *tex; int w, h; uint64_t used; int levels, replaced, scaled, lod_shift; } TexEntry;
typedef struct { uint64_t key; SDL_GPUGraphicsPipeline *p; } Pipe;
typedef struct { uint32_t key; SDL_GPUSampler *s; } Samp;
/* pooled textures: render-to-texture snapshots, staging for scaled uploads */
typedef struct { SDL_GPUTexture *tex; int w, h, busy, target, x, y; uint32_t version; uint64_t used; } Snap;

/* layout of FragmentUniforms in ge.hlsl */
typedef struct { uint32_t mode[4]; float env[4], fogcol[4], fixa[4], zrange[4], region[4]; } FragU;
/* layout of PostUniforms in post.hlsl */
typedef struct { float src[4], size[4]; uint32_t mode[4]; float p0[4], p1[4]; } PostU;
enum { P_COPY, P_BOX, P_FXAA, P_CAS, P_PRESENT };

enum { CMD_DRAW, CMD_COPY, CMD_UPLOAD, CMD_BLIT, CMD_UNRESOLVE, CMD_GLOW };
typedef struct {
    int kind, target, pipe;
    bool indexed;
    uint8_t fold, discard;  /* attachment masks on pass starts */
    int src_target;                /* copy, blit: the target whose colour texture is read, or -1 */
    int resolve;                   /* first draw of a pass (multisampling): resolve when the pass ends */
    SDL_GPUSampler *sampler;
    SDL_Rect scissor;              /* draw, unresolve: in PSP pixels of the target */
    SDL_FColor blend_const;
    SDL_GPUTexture *tex;           /* draw: texture; copy, blit: source */
    SDL_GPUTexture *dst;           /* copy, upload, blit: destination */
    int sx, sy, sw, sh, dx, dy, w, h;  /* copy, upload, blit: rectangles in texels */
    SDL_GPUFilter filter;          /* blit */
    uint32_t first, count, offset; /* offset: upload byte offset or indexed draw base vertex */
    int stencil, stencil_ref;
    FragU fu;
} Cmd;

typedef struct { SDL_GPUTexture *tex; uint32_t offset; int w, h, level; } Upload;

static SDL_GPUDevice *g_dev;
static bool g_mali_compat;
static FILE *g_probe;
static SDL_Window *g_win;
static SDL_GPUShader *g_vs, *g_fs, *g_post_vs, *g_post_fs, *g_hw_vs, *g_direct_fs;
static uint64_t g_direct_draws, g_direct_self, g_direct_bounds, g_direct_repeat;
static SDL_GPUTextureFormat g_dsfmt, g_swfmt;
static SDL_GPUSampleCount g_sc = SDL_GPU_SAMPLECOUNT_1;
static int g_scale = 1, g_fx_scale = 1, g_samples = 1;
static int g_hdr_out;  /* 0 SDR, 1 scRGB, 2 HDR10 */
static float g_paper = 200.0f, g_peak = 1000.0f;
static Samp g_samps[MAX_SAMPLERS];
static int g_nsamps;
static int g_samp_overflow, g_samp_failed, g_aniso_failed;  /* sampler problems, reported once and at exit */
static SDL_GPUSampler *g_point, *g_linear;  /* full-screen passes */
static SDL_GPUTexture *g_white;  /* bound for untextured draws */
static Target g_targets[MAX_TARGETS];
static int g_ntargets;
static uint64_t g_seq;
static Snap g_snaps[MAX_SNAPS];
static int g_nsnaps;
static Pipe g_pipes[MAX_PIPELINES];
static int g_npipes;
static struct { SDL_GPUTextureFormat fmt; int samples; SDL_GPUGraphicsPipeline *p; } g_ppipes[8];
static int g_nppipes;
static TexEntry *g_tex;
static size_t g_tex_count;
static GpuVertex *g_verts;
static size_t g_nverts, g_vcap;
static GpuHwVertex *g_hwverts;
static uint32_t *g_hwindices;
static float *g_hwparams;
static size_t g_nhwverts, g_hwvcap, g_nhwindices, g_hwicap, g_nhwparams, g_hwpcap;
static uint32_t g_last_hwblock;
static uint32_t g_last_hwsize;
static uint64_t g_last_revision, g_param_hits, g_state_hits;
static int g_state_reuse;
static int g_last_ox, g_last_oy, g_verify_params;
static uint64_t g_hwdraws, g_hwvertices, g_hwindex_count, g_hwblocks;
static SDL_GPUBuffer *g_hw_vbuf, *g_hw_ibuf, *g_hw_pbuf;
static uint32_t g_hw_vsize, g_hw_isize, g_hw_psize;
static Cmd *g_cmds;
static size_t g_ncmds, g_ccap;
static Upload *g_ups;
static size_t g_nups, g_upcap;
static uint8_t *g_upbytes;
static size_t g_upsize, g_upbcap;
static uint32_t *g_dl;
static size_t g_dlcap;
static SDL_GPUBuffer *g_vbuf;
static uint32_t g_vbuf_size;
static SDL_GPUTransferBuffer *g_tbuf;
static uint32_t g_tbuf_size, g_voff;
static SDL_GPUTexture *g_rb, *g_post[2];  /* 1x readback staging; post-processing at the internal resolution */
static int g_rb_w, g_rb_h, g_post_w, g_post_h;
static SDL_GPUTexture *g_release[64];     /* released once the frame that still uses them is submitted */
static int g_nrelease;
static uint32_t g_disp[16];               /* framebuffer addresses shown so far */
static int g_ndisp;
static uint64_t g_frame;
static int g_xfer_gpu;  /* the block transfer in progress was made on the GPU */
static struct {
    uint64_t frames, draws, merged, verts, passes, uploads, upload_bytes, pipelines, targets, snapshots, target_uploads, gpu_copies,
        readbacks, submits, resolves, fills, gpu_wait_ns, gpu_wait_max, acquire_ns, acquire_max, acquire_slow, msaa_resolves,
        unresolves, blits, snap_bytes, dumped, replaced, pack_loads, upscaled, upscale_ns;
} g_st;

static void grow(void **p, size_t *cap, size_t need, size_t elem) {
    if (need <= *cap) return;
    size_t n = *cap ? *cap : 1024;
    while (n < need) n *= 2;
    *p = realloc(*p, n * elem);
    *cap = n;
}

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

int rt_gpu_active(void) { return g_dev != NULL; }
int rt_gpu_scale(void) { return g_dev ? g_scale : 1; }
int rt_gpu_capture_full(void) { return g_dev && (g_scale > 1 || rt_gpu_opt.fxaa || rt_gpu_opt.sharpen > 0); }

/* --aspect: the window shows the 480x272 picture stretched to W:H, so the 3D view is drawn that
 * much narrower (a wider field of view: rt_gesoft.c scales clip x), and the HUD is drawn narrower
 * around the centre to keep its shape (pillarboxed, rt_gpu_draw) */
float rt_gpu_aspect_squeeze(void) {
    float a = rt_gpu_opt.aspect;
    return g_dev && a > 0 && (a < 1.76f || a > 1.77f) ? ((float)DISP_W / DISP_H) / a : 1.0f;
}

int rt_gpu_shown_fb(uint32_t addr) {
    for (int i = 0; i < g_ndisp; i++) if (g_disp[i] == addr) return 1;
    return 0;
}

/* --- PSP pixels (as the software renderer packs and expands them) ------------------------- */
static uint32_t pixel_in(const uint8_t *p, int fmt) {
    uint32_t v = (uint32_t)p[0] | (uint32_t)p[1] << 8, r, g, b, a;
    switch (fmt) {
    case 0:
        r = v & 31; g = (v >> 5) & 63; b = (v >> 11) & 31;
        return ((r << 3) | (r >> 2)) | ((g << 2) | (g >> 4)) << 8 | ((b << 3) | (b >> 2)) << 16 | 0xFF000000u;
    case 1:
        r = v & 31; g = (v >> 5) & 31; b = (v >> 10) & 31; a = v >> 15;
        return ((r << 3) | (r >> 2)) | ((g << 3) | (g >> 2)) << 8 | ((b << 3) | (b >> 2)) << 16 | (a ? 0xFF000000u : 0);
    case 2:
        r = v & 15; g = (v >> 4) & 15; b = (v >> 8) & 15; a = v >> 12;
        return r * 17 | (g * 17) << 8 | (b * 17) << 16 | (a * 17) << 24;
    default: { uint32_t c; memcpy(&c, p, 4); return c; }
    }
}

static void pixel_out(uint8_t *p, uint32_t c, int fmt) {
    uint32_t v;
    switch (fmt) {
    case 0: v = ((c >> 3) & 0x1F) | (((c >> 10) & 0x3F) << 5) | (((c >> 19) & 0x1F) << 11); break;
    case 1: v = ((c >> 3) & 0x1F) | (((c >> 11) & 0x1F) << 5) | (((c >> 19) & 0x1F) << 10) | ((c >> 31) << 15); break;
    case 2: v = ((c >> 4) & 0xF) | (((c >> 12) & 0xF) << 4) | (((c >> 20) & 0xF) << 8) | (((c >> 28) & 0xF) << 12); break;
    default: memcpy(p, &c, 4); return;
    }
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/* --- device ------------------------------------------------------------------------- */
static SDL_GPUShader *make_shader(SDL_GPUShaderFormat fmt, SDL_GPUShaderStage stage, const unsigned char *spv, size_t nspv,
                                  const unsigned char *dxil, size_t ndxil, int samplers, int uniforms) {
    SDL_GPUShaderCreateInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.code = fmt == SDL_GPU_SHADERFORMAT_SPIRV ? spv : dxil;
    ci.code_size = fmt == SDL_GPU_SHADERFORMAT_SPIRV ? nspv : ndxil;
    ci.entrypoint = stage == SDL_GPU_SHADERSTAGE_VERTEX ? "vs_main" : "fs_main";
    ci.format = fmt;
    ci.stage = stage;
    ci.num_samplers = (Uint32)samplers;
    ci.num_uniform_buffers = (Uint32)uniforms;
    SDL_GPUShader *s = SDL_CreateGPUShader(g_dev, &ci);
    if (!s) fprintf(stderr, "[gpu] shader: %s\n", SDL_GetError());
    return s;
}

static SDL_GPUTexture *make_texture(SDL_GPUTextureFormat fmt, SDL_GPUTextureUsageFlags usage, int w, int h, int levels,
                                    SDL_GPUSampleCount sc) {
    SDL_GPUTextureCreateInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.type = SDL_GPU_TEXTURETYPE_2D;
    ci.format = fmt;
    ci.usage = usage;
    ci.width = (Uint32)w;
    ci.height = (Uint32)h;
    ci.layer_count_or_depth = 1;
    ci.num_levels = (Uint32)levels;
    ci.sample_count = sc;
    return SDL_CreateGPUTexture(g_dev, &ci);
}

static SDL_GPUSampler *make_sampler(SDL_GPUFilter f) {
    SDL_GPUSamplerCreateInfo si;
    memset(&si, 0, sizeof(si));
    si.min_filter = si.mag_filter = f;
    si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    si.address_mode_u = si.address_mode_v = si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    return SDL_CreateGPUSampler(g_dev, &si);
}

/* swapchain: present mode, and HDR when asked for and the display shows it */
static void setup_swapchain(void) {
    SDL_GPUPresentMode pm = rt_gpu_opt.vsync ? SDL_GPU_PRESENTMODE_VSYNC
                          : SDL_WindowSupportsGPUPresentMode(g_dev, g_win, SDL_GPU_PRESENTMODE_MAILBOX) ? SDL_GPU_PRESENTMODE_MAILBOX
                          : SDL_WindowSupportsGPUPresentMode(g_dev, g_win, SDL_GPU_PRESENTMODE_IMMEDIATE) ? SDL_GPU_PRESENTMODE_IMMEDIATE
                          : SDL_GPU_PRESENTMODE_VSYNC;
    SDL_PropertiesID props = SDL_GetWindowProperties(g_win);
    int hdr_on = SDL_GetBooleanProperty(props, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
    float white = SDL_GetFloatProperty(props, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 1.0f);
    float headroom = SDL_GetFloatProperty(props, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f);
    int can10 = SDL_WindowSupportsGPUSwapchainComposition(g_dev, g_win, SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084);
    int canx = SDL_WindowSupportsGPUSwapchainComposition(g_dev, g_win, SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR);
    printf("[gpu] display: HDR %s (SDR white %.0f nits, headroom %.2fx); swapchains: HDR10 %s, scRGB %s\n", hdr_on ? "on" : "off",
           white * 80.0f, headroom, can10 ? "yes" : "no", canx ? "yes" : "no");
    SDL_GPUSwapchainComposition comp = SDL_GPU_SWAPCHAINCOMPOSITION_SDR;
    g_hdr_out = 0;
    /* --hdr (auto) only when HDR is on for this display: Direct3D 12 offers an HDR10 swapchain on SDR
     * displays too, and HDR10 on an SDR display looks grey and washed out (issue #28); --hdr hdr10 or
     * scrgb asks for that output whatever the display says */
    if (rt_gpu_opt.hdr == 1 && !hdr_on)
        printf("[gpu] HDR is off for this display (Windows display settings): SDR\n");
    else if (rt_gpu_opt.hdr) {
        int want10 = rt_gpu_opt.hdr == 3 || rt_gpu_opt.hdr == 1, wantx = rt_gpu_opt.hdr == 2 || rt_gpu_opt.hdr == 1;
        if (want10 && can10) { comp = SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084; g_hdr_out = 2; }
        else if (wantx && canx) { comp = SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR; g_hdr_out = 1; }
        else printf("[gpu] HDR output is not available on this display (is HDR on in the system's display settings?): SDR\n");
    }
    if (!SDL_SetGPUSwapchainParameters(g_dev, g_win, comp, pm)) {
        fprintf(stderr, "[gpu] swapchain: %s; SDR\n", SDL_GetError());
        g_hdr_out = 0;
        SDL_SetGPUSwapchainParameters(g_dev, g_win, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, pm);
    }
    g_swfmt = SDL_GetGPUSwapchainTextureFormat(g_dev, g_win);
    g_paper = rt_gpu_opt.paper_white > 0 ? rt_gpu_opt.paper_white : hdr_on && white > 1.0f ? white * 80.0f : 200.0f;
    g_peak = rt_gpu_opt.peak_nits > 0 ? rt_gpu_opt.peak_nits : hdr_on && headroom > 1.0f ? white * 80.0f * headroom : 1000.0f;
    if (g_peak < g_paper) g_peak = g_paper;
    printf("[gpu] present mode: %s, output %s", pm == SDL_GPU_PRESENTMODE_MAILBOX ? "mailbox" : pm == SDL_GPU_PRESENTMODE_IMMEDIATE ? "immediate" : "vsync",
           g_hdr_out == 2 ? "HDR10 (ST 2084)" : g_hdr_out == 1 ? "scRGB" : "SDR");
    if (g_hdr_out) printf(" (paper white %.0f nits, peak %.0f nits)", g_paper, g_peak);
    printf("\n");
}

static void pack_index(void);

/* rt_gpu_init failed after the device was made: drop it, so that rt_gpu_active() says no and the
 * software renderer can take over (rt_host_init) */
static int drop_device(void) {
    SDL_DestroyGPUDevice(g_dev);
    g_dev = NULL;
    g_win = NULL;
    return 0;
}

static bool init_glow(void);
static bool g_subtle;
static unsigned g_effect_mask;
static uint64_t g_blur_draws_removed, g_glow_draws_removed;

int rt_gpu_reduce_effect(unsigned effect) { return (g_effect_mask & effect) != 0; }

static bool g_sparse_stencil, g_idx16, g_use16, g_index_overflow;
static unsigned long long g_sparse_resolves, g_quads_saved, g_i16_bytes, g_i16_fallback;
static bool g_fold, g_discard, g_copy_probe;
static unsigned long long g_clear_candidates, g_folded, g_depth_discards, g_stencil_discards;
static unsigned long long g_copy_bytes, g_aligned_bytes, g_split_bytes;

static bool vk_enabled(const char *name) {
    const char *v = getenv(name);
    return v && !strcmp(v, "1");
}

int rt_gpu_init(void *window, const char *driver) {
    g_sparse_stencil = vk_enabled("GOW_VK_SPARSE_STENCIL");
    g_idx16 = vk_enabled("GOW_VK_IDX16");
    g_sparse_resolves = g_quads_saved = g_i16_bytes = g_i16_fallback = 0;
    g_use16 = g_index_overflow = false;
    g_fold = vk_enabled("GOW_VK_CLEAR_LOAD");
    g_discard = vk_enabled("GOW_VK_DS_DISCARD");
    g_copy_probe = vk_enabled("GOW_VK_COPY_PROBE");
    g_clear_candidates = g_folded = g_depth_discards = g_stencil_discards = 0;
    g_copy_bytes = g_aligned_bytes = g_split_bytes = 0;
    const char *effects = getenv("GOW_VK_EFFECT_MASK");
    if (effects) {
        char *end;
        const unsigned long mask = strtoul(effects, &end, 10);
        if (!*effects || *end || mask > 15) {
            fprintf(stderr, "[gpu] GOW_VK_EFFECT_MASK must be an integer from 0 to 15\n");
            return 0;
        }
        g_effect_mask = (unsigned)mask;
    }
    printf("[gpu] effect reduction mask=%u\n", g_effect_mask);
    if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "[gpu] SDL_Init: %s\n", SDL_GetError()); return 0; }
    /* SDL picks the fast (discrete) GPU of a PC with two; --gpu-power low asks for the integrated one */
    SDL_PropertiesID dp = SDL_CreateProperties();
    SDL_SetBooleanProperty(dp, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
    SDL_SetBooleanProperty(dp, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, true);
    SDL_SetBooleanProperty(dp, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, getenv("RT_GPU_DEBUG") != NULL);
    SDL_SetBooleanProperty(dp, SDL_PROP_GPU_DEVICE_CREATE_PREFERLOWPOWER_BOOLEAN, rt_gpu_opt.low_power != 0);
    if (driver) SDL_SetStringProperty(dp, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, driver);
    g_mali_compat = driver && !strcmp(driver, "vulkan") && getenv("GOW_R36S_VULKAN");
    if (g_mali_compat) {
        SDL_SetBooleanProperty(dp, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, false);
        SDL_SetBooleanProperty(dp, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false);
        SDL_SetBooleanProperty(dp, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_REQUIRE_HARDWARE_ACCELERATION_BOOLEAN, true);
    }
    g_dev = SDL_CreateGPUDeviceWithProperties(dp);
    SDL_DestroyProperties(dp);
    if (!g_dev) { fprintf(stderr, "[gpu] SDL_CreateGPUDevice: %s\n", SDL_GetError()); return 0; }
    SDL_GPUShaderFormat fmts = SDL_GetGPUShaderFormats(g_dev);
    SDL_GPUShaderFormat use = (fmts & SDL_GPU_SHADERFORMAT_SPIRV) ? SDL_GPU_SHADERFORMAT_SPIRV : SDL_GPU_SHADERFORMAT_DXIL;
    g_vs = make_shader(use, SDL_GPU_SHADERSTAGE_VERTEX, ge_vs_spirv, sizeof(ge_vs_spirv), ge_vs_dxil, sizeof(ge_vs_dxil), 0, 1);
    g_fs = make_shader(use, SDL_GPU_SHADERSTAGE_FRAGMENT, ge_fs_spirv, sizeof(ge_fs_spirv), ge_fs_dxil, sizeof(ge_fs_dxil), 1, 1);
    g_post_vs = make_shader(use, SDL_GPU_SHADERSTAGE_VERTEX, post_vs_spirv, sizeof(post_vs_spirv), post_vs_dxil, sizeof(post_vs_dxil), 0, 0);
    g_post_fs = make_shader(use, SDL_GPU_SHADERSTAGE_FRAGMENT, post_fs_spirv, sizeof(post_fs_spirv), post_fs_dxil, sizeof(post_fs_dxil), 1, 1);
    if (!g_vs || !g_fs || !g_post_vs || !g_post_fs) return drop_device();
    const char *direct = getenv("GOW_M5_DIRECT_TARGET");
    const char *state = getenv("GOW_M6_STATE");
    g_state_reuse = state && !strcmp(state, "1");
    const char *verify = getenv("GOW_M6_VERIFY");
    g_verify_params = verify && !strcmp(verify, "1");
    if (direct && !strcmp(direct, "1") && use == SDL_GPU_SHADERFORMAT_SPIRV) {
        const SDL_GPUShaderCreateInfo info = {
            .code = ge_direct_spirv, .code_size = sizeof(ge_direct_spirv), .entrypoint = "main",
            .format = use, .stage = SDL_GPU_SHADERSTAGE_FRAGMENT, .num_samplers = 1, .num_uniform_buffers = 1
        };
        g_direct_fs = SDL_CreateGPUShader(g_dev, &info);
        if (!g_direct_fs) { fprintf(stderr, "[gpu] direct target shader: %s\n", SDL_GetError()); return drop_device(); }
    }
    const char *hw = getenv("GOW_M4_HW_VERTEX");
    if (hw && !strcmp(hw, "1") && use == SDL_GPU_SHADERFORMAT_SPIRV) {
        const SDL_GPUShaderCreateInfo info = {
            .code = ge_hw_spirv, .code_size = sizeof(ge_hw_spirv), .entrypoint = "main",
            .format = use, .stage = SDL_GPU_SHADERSTAGE_VERTEX,
            .num_uniform_buffers = 1, .num_storage_buffers = 1
        };
        g_hw_vs = SDL_CreateGPUShader(g_dev, &info);
        if (!g_hw_vs) { fprintf(stderr, "[gpu] hardware vertex shader: %s\n", SDL_GetError()); return drop_device(); }
        puts("[gpu] GPU transform, skinning and lighting enabled for eligible draws");
    }
    g_dsfmt = SDL_GPUTextureSupportsFormat(g_dev, SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT, SDL_GPU_TEXTURETYPE_2D,
                                           SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)
                  ? SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT
                  : SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT;
    /* graphics options */
    GpuOptions *o = &rt_gpu_opt;
    g_scale = o->res_scale < 1 ? 1 : o->res_scale > 8 ? 8 : o->res_scale;
    g_fx_scale = o->fx_scale < 1 ? g_scale : o->fx_scale > 8 ? 8 : o->fx_scale;
    g_samples = 1;
    for (int n = 8; n > 1; n /= 2) {
        SDL_GPUSampleCount sc = n == 8 ? SDL_GPU_SAMPLECOUNT_8 : n == 4 ? SDL_GPU_SAMPLECOUNT_4 : SDL_GPU_SAMPLECOUNT_2;
        if (o->msaa >= n && SDL_GPUTextureSupportsSampleCount(g_dev, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, sc) &&
            SDL_GPUTextureSupportsSampleCount(g_dev, g_dsfmt, sc)) {
            g_samples = n;
            g_sc = sc;
            break;
        }
    }
    if (o->msaa > 1 && g_samples != o->msaa) printf("[gpu] %dx MSAA is not supported here: %dx\n", o->msaa, g_samples);
    g_point = make_sampler(SDL_GPU_FILTER_NEAREST);
    g_linear = make_sampler(SDL_GPU_FILTER_LINEAR);
    g_tex = calloc(TEX_SLOTS, sizeof(TexEntry));
    {
        g_white = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, 1, 1, 1, SDL_GPU_SAMPLECOUNT_1);
        static const uint32_t white = 0xFFFFFFFFu;
        size_t off = (g_upsize + 511) & ~(size_t)511;
        grow((void **)&g_upbytes, &g_upbcap, off + 4, 1);
        memcpy(g_upbytes + off, &white, 4);
        g_upsize = off + 4;
        grow((void **)&g_ups, &g_upcap, g_nups + 1, sizeof(Upload));
        memset(&g_ups[g_nups], 0, sizeof(Upload));
        g_ups[g_nups].tex = g_white; g_ups[g_nups].offset = (uint32_t)off; g_ups[g_nups].w = g_ups[g_nups].h = 1;
        g_nups++;
    }
    if (window) {
        g_win = window;
        if (!SDL_ClaimWindowForGPUDevice(g_dev, g_win)) { fprintf(stderr, "[gpu] claim window: %s\n", SDL_GetError()); return drop_device(); }
        setup_swapchain();
    }
    g_subtle = vk_enabled("GOW_VK_SUBTLE_GLOW") && !(g_effect_mask & GPU_NO_GLOW) &&
               use == SDL_GPU_SHADERFORMAT_SPIRV && g_scale == 1 && g_samples == 1;
    if (g_subtle && !init_glow()) {
        fprintf(stderr, "[gpu] subtle glow unavailable, keeping original passes: %s\n", SDL_GetError());
        g_subtle = false;
    }
    if (g_subtle) puts("[gpu] experimental two-pass glow enabled");
    pack_index();
    printf("[gpu] SDL GPU device: %s, %s shaders%s\n", SDL_GetGPUDeviceDriver(g_dev),
           use == SDL_GPU_SHADERFORMAT_SPIRV ? "SPIR-V" : "DXIL", window ? "" : " (headless)");
    {
        SDL_PropertiesID p = SDL_GetGPUDeviceProperties(g_dev);  /* for bug reports: which GPU and driver */
        printf("[gpu] adapter: %s; driver: %s %s\n", SDL_GetStringProperty(p, SDL_PROP_GPU_DEVICE_NAME_STRING, "?"),
               SDL_GetStringProperty(p, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, ""),
               SDL_GetStringProperty(p, SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING, ""));
        fflush(stdout);
    }
    if (g_scale > 1 || g_samples > 1 || o->aniso > 1 || o->lod_bias != 0 || o->fxaa || o->sharpen > 0)
        printf("[gpu] internal resolution %dx (%dx%d), effects %dx, MSAA %dx, anisotropic filtering %dx, LOD bias %+.2f, FXAA %s, "
               "sharpening %.2f\n",
               g_scale, DISP_W * g_scale, DISP_H * g_scale, g_fx_scale, g_samples, o->aniso > 1 ? o->aniso : 1, o->lod_bias,
               o->fxaa ? "on" : "off", o->sharpen);
    return 1;
}

static Cmd *new_cmd(int kind) {
    grow((void **)&g_cmds, &g_ccap, g_ncmds + 1, sizeof(Cmd));
    Cmd *c = &g_cmds[g_ncmds++];
    memset(c, 0, sizeof(*c));
    c->kind = kind;
    c->src_target = -1;
    return c;
}

/* A pooled texture, free again after the frame: exactly w x h, or (exact = 0) at least that big. */
static Snap *pool_get(int w, int h, int exact) {
    Snap *best = NULL;
    for (int i = 0; i < g_nsnaps; i++) {
        Snap *s = &g_snaps[i];
        if (s->busy || s->w < w || s->h < h || (exact && (s->w != w || s->h != h))) continue;
        if (!best || (int64_t)s->w * s->h < (int64_t)best->w * best->h) best = s;
    }
    if (!best) {
        if (g_nsnaps == MAX_SNAPS) return NULL;
        SDL_GPUTexture *tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                           SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, w, h, 1, SDL_GPU_SAMPLECOUNT_1);
        if (!tex) return NULL;
        best = &g_snaps[g_nsnaps++];
        memset(best, 0, sizeof(*best));
        best->tex = tex;
        best->w = w;
        best->h = h;
        g_st.snap_bytes += (uint64_t)w * h * 4;
    }
    best->busy = 1;
    best->target = -1;
    best->used = g_frame;
    return best;
}

/* Stages w x h pixels of PSP memory (rows of `pitch` bytes from addr, pixel format fmt) as
 * RGBA8 and records their upload to (x, y) of dst, in command order. */
static void record_upload(SDL_GPUTexture *dst, int x, int y, int w, int h, uint32_t addr, uint32_t pitch, int fmt) {
    if (w <= 0 || h <= 0) return;
    int bpp = fmt == 3 ? 4 : 2;
    size_t bytes = (size_t)w * h * 4, off = (g_upsize + 511) & ~(size_t)511;
    grow((void **)&g_upbytes, &g_upbcap, off + bytes, 1);
    uint32_t *o = (uint32_t *)(g_upbytes + off);
    for (int j = 0; j < h; j++) {
        const uint8_t *row = rt_ptr(addr + (uint32_t)j * pitch);
        for (int i = 0; i < w; i++) o[(size_t)j * w + i] = pixel_in(row + (size_t)i * bpp, fmt);
    }
    g_upsize = off + bytes;
    Cmd *c = new_cmd(CMD_UPLOAD);
    c->dst = dst;
    c->dx = x; c->dy = y; c->w = w; c->h = h;
    c->offset = (uint32_t)off;
    g_st.target_uploads++;
    g_st.upload_bytes += bytes;
}

static void record_blit(SDL_GPUTexture *src, int src_target, int sx, int sy, int sw, int sh, SDL_GPUTexture *dst, int dx, int dy, int dw,
                        int dh, SDL_GPUFilter filter) {
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    Cmd *c = new_cmd(CMD_BLIT);
    c->tex = src;
    c->src_target = src_target;
    c->sx = sx; c->sy = sy; c->sw = sw; c->sh = sh;
    c->dst = dst;
    c->dx = dx; c->dy = dy; c->w = dw; c->h = dh;
    c->filter = filter;
    g_st.blits++;
}

/* multisampling: the rectangle (PSP pixels) of target ti's colour texture was written by a copy or
 * an upload; its multisampled colour takes it from there */
static void unresolve(int ti, int x, int y, int w, int h) {
    if (!g_targets[ti].ms || w <= 0 || h <= 0) return;
    Cmd *c = new_cmd(CMD_UNRESOLVE);
    c->target = ti;
    c->scissor.x = x; c->scissor.y = y; c->scissor.w = w; c->scissor.h = h;
    g_st.unresolves++;
}

/* PSP memory into rectangle (x, y, w, h) of target ti (PSP pixels): at scale 1 uploaded as is,
 * otherwise uploaded to a staging texture that is scaled into the target (point sampling keeps
 * data exact; linear filtering suits pictures such as video frames). */
static void upload_to_target(int ti, int x, int y, int w, int h, uint32_t addr, uint32_t pitch, int fmt, SDL_GPUFilter filter) {
    Target *t = &g_targets[ti];
    if (w <= 0 || h <= 0) return;
    if (t->s == 1) {
        record_upload(t->tex, x, y, w, h, addr, pitch, fmt);
    } else {
        Snap *st = pool_get(w, h, 0);
        if (!st) return;
        record_upload(st->tex, 0, 0, w, h, addr, pitch, fmt);
        record_blit(st->tex, -1, 0, 0, w, h, t->tex, x * t->s, y * t->s, w * t->s, h * t->s, filter);
    }
    unresolve(ti, x, y, w, h);
}

/* --- render targets ----------------------------------------------------------------- */
/* hash of the display area of a target's memory: shows whether the CPU changed it */
static uint64_t display_hash(const Target *t) {
    /* four independent lanes: the multiplications of one lane don't wait for the others (about 3x faster than one
     * chain; it hashes up to half a megabyte a few times per frame). Only compared with its own earlier values. */
    uint64_t h[4] = { 0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, 0x27D4EB2F165667C5ull };
    int rows = imin(DISP_H, t->h), n = imin(DISP_W, t->w) * t->bpp;
    for (int y = 0; y < rows; y++) {
        const uint8_t *p = rt_ptr(t->addr + (uint32_t)y * t->pitch);
        int i = 0;
        for (; i + 32 <= n; i += 32)
            for (int k = 0; k < 4; k++) {
                uint64_t v;
                memcpy(&v, p + i + 8 * k, 8);
                h[k] = (h[k] ^ v) * 0x100000001B3ull;
                h[k] ^= h[k] >> 29;
            }
        for (; i < n; i++) h[0] = (h[0] ^ p[i]) * 0x100000001B3ull;
    }
    return h[0] ^ (h[1] * 0x9E3779B97F4A7C15ull) ^ (h[2] * 0xC2B2AE3D27D4EB4Full) ^ (h[3] * 0x165667B19E3779F9ull);
}

static int target_textures(Target *t) {
    int pw = t->w * t->s, ph = t->h * t->s;
    t->tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, pw, ph, 1,
                          SDL_GPU_SAMPLECOUNT_1);
    t->ds = make_texture(g_dsfmt, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, pw, ph, 1, g_sc);
    t->ms = g_samples > 1 ? make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, pw, ph, 1, g_sc) : NULL;
    t->ds_init = 0;
    if (!t->tex || !t->ds || (g_samples > 1 && !t->ms)) {
        fprintf(stderr, "[gpu] render target %08X (%dx%d): %s\n", t->addr, pw, ph, SDL_GetError());
        return 0;
    }
    return 1;
}

/* The scale of a new target: the effects scale (--fx-scale) unless it is a framebuffer the game shows */
static int target_scale(uint32_t addr) {
    if (g_fx_scale == g_scale) return g_scale;
    for (int i = 0; i < g_ndisp; i++) if (g_disp[i] == addr) return g_scale;
    return g_fx_scale;
}

static int new_target(uint32_t addr, uint32_t pitch, int bpp, int fmt) {
    if (g_ntargets == MAX_TARGETS) return 0;
    Target *t = &g_targets[g_ntargets];
    memset(t, 0, sizeof(*t));
    t->addr = addr;
    t->pitch = pitch;
    t->bpp = bpp;
    t->fmt = fmt;
    t->w = imax(1, imin(1024, (int)(pitch / (uint32_t)bpp)));
    uint32_t rows = addr >= VRAM_LO && addr < VRAM_HI ? (VRAM_HI - addr) / pitch : 512;
    t->h = rows > 512 ? 512 : rows < 1 ? 1 : (int)rows;
    t->s = target_scale(addr);
    t->ux0 = t->uy0 = 1 << 30;
    if (!target_textures(t)) return 0;
    /* start from what is in memory: an image the CPU or a transfer put there before any draw */
    upload_to_target(g_ntargets, 0, 0, t->w, t->h, addr, pitch, fmt, SDL_GPU_FILTER_NEAREST);
    t->mem_hash = display_hash(t);
    g_st.targets++;
    return g_ntargets++;
}

/* Changes target ti to scale s between frames (a framebuffer made at the effects scale turned out
 * to be shown): new textures, the old picture scaled into them, a new depth-stencil buffer. */
static void rescale_target(int ti) {
    Target *t = &g_targets[ti];
    int s = t->want_s, os = t->s;
    t->want_s = 0;
    if (!s || s == os || g_nrelease + 3 > (int)(sizeof(g_release) / sizeof(g_release[0]))) return;
    SDL_GPUTexture *old[3] = { t->tex, t->ds, t->ms };
    t->s = s;
    if (!target_textures(t)) {
        t->s = os;
        t->tex = old[0]; t->ds = old[1]; t->ms = old[2];
        return;
    }
    for (int i = 0; i < 3; i++) if (old[i]) g_release[g_nrelease++] = old[i];
    record_blit(old[0], -1, 0, 0, t->w * os, t->h * os, t->tex, 0, 0, t->w * s, t->h * s, SDL_GPU_FILTER_LINEAR);
    unresolve(ti, 0, 0, t->w, t->h);
    t->version++;
}

/* Position of addr in target t when it uses this pitch and pixel size. */
static int locate(const Target *t, uint32_t addr, uint32_t pitch, int bpp, int *x, int *y) {
    if (t->pitch != pitch || t->bpp != bpp || addr < t->addr) return 0;
    uint32_t off = addr - t->addr;
    if ((off % pitch) % (uint32_t)bpp) return 0;
    *y = (int)(off / pitch);
    *x = (int)((off % pitch) / (uint32_t)bpp);
    return *y < t->h && *x < t->w;
}

/* The target a draw to addr goes to, and the draw's offset in it: the target starting there,
 * or one whose drawn rows contain addr, or a new one. */
static int target_for_draw(uint32_t addr, uint32_t pitch, int bpp, int fmt, int *ox, int *oy) {
    int best = -1, bx = 0, by = 0;
    for (int i = 0; i < g_ntargets; i++) {
        int x, y;
        if (!locate(&g_targets[i], addr, pitch, bpp, &x, &y)) continue;
        if (x == 0 && y == 0) { best = i; bx = by = 0; break; }
        if (y < g_targets[i].uy1 && (best < 0 || g_targets[i].seq > g_targets[best].seq)) { best = i; bx = x; by = y; }
    }
    if (best < 0) { best = new_target(addr, pitch, bpp, fmt); bx = by = 0; }
    *ox = bx;
    *oy = by;
    return best;
}

/* The most recently written target that drew at addr (a texture's first texel), or -1. */
static int target_for_texture(uint32_t addr, uint32_t pitch, int bpp, int *ox, int *oy) {
    int best = -1;
    for (int i = 0; i < g_ntargets; i++) {
        const Target *t = &g_targets[i];
        int x, y;
        if (!locate(t, addr, pitch, bpp, &x, &y) || x < t->ux0 || x >= t->ux1 || y < t->uy0 || y >= t->uy1) continue;
        if (best < 0 || t->seq > g_targets[best].seq) { best = i; *ox = x; *oy = y; }
    }
    return best;
}

/* The target holding rectangle (x, y, w, h) of a buffer at base: any that contains it, or (drawn)
 * only one where it overlaps what was drawn. */
static int target_for_rect(uint32_t base, uint32_t pitch, int bpp, int x, int y, int w, int h, int drawn, int *tx, int *ty) {
    if (!pitch) return -1;
    uint32_t addr = base + (uint32_t)y * pitch + (uint32_t)x * (uint32_t)bpp;
    int best = -1;
    for (int i = 0; i < g_ntargets; i++) {
        const Target *t = &g_targets[i];
        int px, py;
        if (!locate(t, addr, pitch, bpp, &px, &py) || px + w > t->w || py + h > t->h) continue;
        if (drawn && !(px < t->ux1 && px + w > t->ux0 && py < t->uy1 && py + h > t->uy0)) continue;
        if (best < 0 || t->seq > g_targets[best].seq) { best = i; *tx = px; *ty = py; }
    }
    return best;
}

static void mark_written(Target *t, int x0, int y0, int x1, int y1) {
    x0 = imax(x0, 0); y0 = imax(y0, 0); x1 = imin(x1, t->w); y1 = imin(y1, t->h);
    if (x1 <= x0 || y1 <= y0) return;
    t->ux0 = imin(t->ux0, x0); t->uy0 = imin(t->uy0, y0);
    t->ux1 = imax(t->ux1, x1); t->uy1 = imax(t->uy1, y1);
    t->seq = ++g_seq;
    t->version++;
}

int rt_gpu_texture_is_target(uint32_t addr, uint32_t pitch, int bpp) {
    int x, y;
    return g_dev && target_for_texture(addr, pitch, bpp, &x, &y) >= 0;
}

enum { DL_POINT, DL_BOX };
static int download(int ti, int x, int y, int w, int h, uint32_t *out, int mode);
static void record_resolve(int ti);

/* Debugging ("both" mode, software drawing flushed): compares a render-to-texture source as the
 * GPU has it with PSP memory, as the software renderer drew it. */
void rt_gpu_debug_compare_texture(uint32_t addr, uint32_t pitch, int bpp, int fmt, int w, int h) {
    int x = 0, y = 0, ti = target_for_texture(addr, pitch, bpp, &x, &y);
    if (!g_dev || ti < 0) return;
    const Target *t = &g_targets[ti];
    w = imin(w, t->ux1 - x);  /* only what was drawn */
    h = imin(h, t->uy1 - y);
    if (w <= 0 || h <= 0) return;
    record_resolve(ti);
    uint32_t *g = malloc((size_t)w * h * 4);
    if (!g || !download(ti, x, y, w, h, g, DL_POINT)) { free(g); return; }
    double sum = 0;
    int worst = 0, wx = 0, wy = 0, nch = fmt == 3 ? 4 : 3;  /* 8888: the alpha (stencil) too */
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            uint32_t m = pixel_in(rt_ptr(addr + (uint32_t)j * pitch + (uint32_t)i * (uint32_t)bpp), fmt), c = g[(size_t)j * w + i];
            for (int ch = 0; ch < nch; ch++) {
                int d = abs((int)((m >> (8 * ch)) & 0xFF) - (int)((c >> (8 * ch)) & 0xFF));
                sum += d;
                if (d > worst) { worst = d; wx = i; wy = j; }
            }
        }
    uint32_t mw = pixel_in(rt_ptr(addr + (uint32_t)wy * pitch + (uint32_t)wx * (uint32_t)bpp), fmt), gw = g[(size_t)wy * w + wx];
    printf("[gpu-check] texture %08X pitch %u fmt %d %dx%d (target %08X +%d,%d): mean |diff| %.2f, max %d at %d,%d mem %08X gpu %08X\n",
           addr, pitch, fmt, w, h, t->addr, x, y, sum / ((double)w * h * nch), worst, wx, wy, mw, gw);
    free(g);
}

static int pipeline(uint64_t key);
#define HW_PIPE (UINT64_C(1) << 60)
#define DIRECT_PIPE (UINT64_C(1) << 59)
static SDL_GPUSampler *sampler_for(const GpuDraw *d);

/* Records a quad over [x0, x1) x [y0, y1) of target ti in one colour (shader clear mode: the
 * vertex colour as is), with the pipeline of `key`. */
static void record_quad(int ti, int x0, int y0, int x1, int y1, uint32_t rgba, uint64_t key, int stencil, int sref) {
    static GpuDraw plain;
    Cmd *c = new_cmd(CMD_DRAW);
    c->target = ti;
    c->pipe = pipeline(key);
    c->stencil = stencil;
    c->stencil_ref = sref;
    c->scissor.x = x0; c->scissor.y = y0; c->scissor.w = x1 - x0; c->scissor.h = y1 - y0;
    c->sampler = sampler_for(&plain);
    c->fu.mode[0] = GPU_F_CLEAR;
    c->blend_const.a = 1;
    c->first = (uint32_t)g_nverts;
    c->count = 6;
    grow((void **)&g_verts, &g_vcap, g_nverts + 6, sizeof(GpuVertex));
    static const int cx[6] = { 0, 1, 0, 0, 1, 1 }, cy[6] = { 0, 0, 1, 1, 0, 1 };
    for (int i = 0; i < 6; i++) {
        GpuVertex *o = &g_verts[g_nverts++];
        memset(o, 0, sizeof(*o));
        o->x = (float)(cx[i] ? x1 : x0);
        o->y = (float)(cy[i] ? y1 : y0);
        o->w = o->q = 1.0f;
        memcpy(o->c0, &rgba, 4);
    }
}

/* Newly allocated stencil starts at zero. Retain a superset across clears,
 * partial draws and submissions. Masked writes and arithmetic can create
 * unknown values, so switch that target permanently to the bitwise path. */
static void note_stencil_write(Target *t, const GpuDraw *d, int ref) {
    if (!d->clear_stencil && (!d->stest || !(d->sfail || d->zfail || d->zpass) ||
                             !(~d->skeep & 255))) return;
    t->stencil_dirty = 1;
    if (!g_sparse_stencil || t->stencil_count < 0) return;
    if ((d->skeep & 255) || (!d->clear_stencil &&
        (d->sfail > 2 || d->zfail > 2 || d->zpass > 2))) {
        t->stencil_count = -1;
        return;
    }
    if (!d->clear_stencil && d->sfail != 2 && d->zfail != 2 && d->zpass != 2) return;
    uint8_t value = (uint8_t)ref;
    if (!value) return;
    for (int i = 0; i < t->stencil_count; ++i)
        if (t->stencil_values[i] == value) return;
    if (t->stencil_count == 7) t->stencil_count = -1;
    else t->stencil_values[t->stencil_count++] = value;
}

/* The PSP keeps the stencil in the alpha channel of the colour buffer, the GPU in the
 * depth-stencil buffer. Before a target is read (as a texture, or back into memory) its alpha
 * gets the stencil values: it is zeroed, then each stencil bit adds its value where the stencil
 * test finds the bit set. */
static void record_resolve(int ti) {
    Target *t = &g_targets[ti];
    if (!t->stencil_dirty) return;
    t->stencil_dirty = 0;
    if (t->ux1 <= t->ux0 || t->uy1 <= t->uy0) return;
    uint64_t base = 1ull << 16 | 8ull << 12;  /* depth test always, alpha written only */
    record_quad(ti, t->ux0, t->uy0, t->ux1, t->uy1, 0, base, 0, 0);
    if (g_sparse_stencil && t->stencil_count >= 0) {
        /* EQUAL with a full read mask, KEEP on every outcome. Write alpha
         * directly, since distinct reference values cover disjoint pixels. */
        const uint64_t equal = 1 | (2u << 1) | (255u << 13);
        for (int j = 0; j < t->stencil_count; ++j) {
            uint32_t value = t->stencil_values[j];
            record_quad(ti, t->ux0, t->uy0, t->ux1, t->uy1, value << 24,
                        base | (equal << 20), 1, (int)value);
        }
        ++g_sparse_resolves;
        g_quads_saved += 8 - t->stencil_count;
    } else for (int b = 0; b < 8; b++) {
        uint64_t skey = 1 | 3u << 1 | (uint64_t)(1u << b) << 13;  /* stencil & bit != 0, keep, no writes */
        record_quad(ti, t->ux0, t->uy0, t->ux1, t->uy1, (uint32_t)(1u << b) << 24, base | 1ull << 49 | skey << 20, 1, 0);
    }
    t->version++;
    g_st.resolves++;
}

/* A copy of the w x h region at (x, y) of target ti (PSP pixels) as it is at this point of the
 * frame, at the target's scale. */
static SDL_GPUTexture *snapshot(int ti, int x, int y, int w, int h) {
    Target *t = &g_targets[ti];
    int s = t->s;
    record_resolve(ti);
    for (int i = 0; i < g_nsnaps; i++) {
        const Snap *p = &g_snaps[i];
        if (p->busy && p->target == ti && p->version == t->version && p->x == x && p->y == y && p->w == w * s && p->h == h * s) return p->tex;
    }
    Snap *p = pool_get(w * s, h * s, 1);
    if (!p) return NULL;
    p->target = ti;
    p->version = t->version;
    p->x = x;
    p->y = y;
    Cmd *c = new_cmd(CMD_COPY);
    c->tex = t->tex;
    c->src_target = ti;
    c->sx = x * s; c->sy = y * s;
    c->dst = p->tex;
    c->w = imin(w, t->w - x) * s;
    c->h = imin(h, t->h - y) * s;
    g_st.snapshots++;
    return p->tex;
}

/* --- pipelines ----------------------------------------------------------------- */
static SDL_GPUBlendFactor map_factor(int f, int is_dst, uint32_t fix, int *uses_const) {
    switch (f) {
    case 0: return is_dst ? SDL_GPU_BLENDFACTOR_SRC_COLOR : SDL_GPU_BLENDFACTOR_DST_COLOR;
    case 1: return is_dst ? SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR : SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR;
    case 2: case 6: return SDL_GPU_BLENDFACTOR_SRC_ALPHA;            /* 6: 2 x src alpha (approximated) */
    case 3: case 7: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    case 4: case 8: return SDL_GPU_BLENDFACTOR_DST_ALPHA;
    case 5: case 9: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
    default:
        fix &= 0xFFFFFF;
        if (fix == 0) return SDL_GPU_BLENDFACTOR_ZERO;
        if (fix == 0xFFFFFF) return SDL_GPU_BLENDFACTOR_ONE;
        *uses_const = 1;
        return SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
    }
}

static const SDL_GPUCompareOp k_cmp[8] = {
    SDL_GPU_COMPAREOP_NEVER, SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_EQUAL, SDL_GPU_COMPAREOP_NOT_EQUAL,
    SDL_GPU_COMPAREOP_LESS, SDL_GPU_COMPAREOP_LESS_OR_EQUAL, SDL_GPU_COMPAREOP_GREATER, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL,
};
static const SDL_GPUBlendOp k_op[6] = {
    SDL_GPU_BLENDOP_ADD, SDL_GPU_BLENDOP_SUBTRACT, SDL_GPU_BLENDOP_REVERSE_SUBTRACT,
    SDL_GPU_BLENDOP_MIN, SDL_GPU_BLENDOP_MAX, SDL_GPU_BLENDOP_ADD,  /* 5: absolute difference (approximated) */
};
/* PSP stencil operations: keep, zero, replace, invert, increment, decrement */
static const SDL_GPUStencilOp k_sop[8] = {
    SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_ZERO, SDL_GPU_STENCILOP_REPLACE, SDL_GPU_STENCILOP_INVERT,
    SDL_GPU_STENCILOP_INCREMENT_AND_CLAMP, SDL_GPU_STENCILOP_DECREMENT_AND_CLAMP, SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_KEEP,
};

/* key: blend 1 | src 4 | dst 4 | op 3 | write mask 4 | zfunc 3 | zwrite 1 |
 *      stencil test 1 | func 3 | fail 3 | zfail 3 | zpass 3 | compare mask 8 | write mask 8 | alpha add 1
 * (every pipeline has the targets' sample count) */
static int pipeline(uint64_t key) {
    for (int i = 0; i < g_npipes; i++) if (g_pipes[i].key == key) return i;
    if (g_npipes == MAX_PIPELINES) return 0;
    SDL_GPUVertexBufferDescription vb = { 0, sizeof(GpuVertex), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0 };
    SDL_GPUVertexAttribute va[5] = {
        { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 0 },
        { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 16 },
        { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, 28 },
        { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, 32 },
        { 4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, 36 },
    };
    const SDL_GPUVertexAttribute hw_attributes[] = {
        { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GpuHwVertex, pos) },
        { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GpuHwVertex, nrm) },
        { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(GpuHwVertex, uv) },
        { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(GpuHwVertex, col) },
        { 4, 0, SDL_GPU_VERTEXELEMENTFORMAT_USHORT4, offsetof(GpuHwVertex, w) },
        { 5, 0, SDL_GPU_VERTEXELEMENTFORMAT_USHORT4, offsetof(GpuHwVertex, w) + 8 },
        { 6, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, offsetof(GpuHwVertex, id) },
    };
    const bool hardware = (key & HW_PIPE) != 0;
    if (hardware) vb.pitch = sizeof(GpuHwVertex);
    SDL_GPUColorTargetDescription ct;
    memset(&ct, 0, sizeof(ct));
    ct.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    ct.blend_state.enable_blend = key & 1;
    ct.blend_state.src_color_blendfactor = (SDL_GPUBlendFactor)((key >> 1) & 15);
    ct.blend_state.dst_color_blendfactor = (SDL_GPUBlendFactor)((key >> 5) & 15);
    ct.blend_state.color_blend_op = (SDL_GPUBlendOp)((key >> 9) & 7);
    ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
    ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    if ((key >> 49) & 1) {  /* stencil-to-alpha copy: alpha += source alpha */
        ct.blend_state.enable_blend = true;
        ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    }
    ct.blend_state.enable_color_write_mask = true;
    ct.blend_state.color_write_mask = (SDL_GPUColorComponentFlags)((key >> 12) & 15);
    SDL_GPUGraphicsPipelineCreateInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.vertex_shader = hardware ? g_hw_vs : g_vs;
    ci.fragment_shader = (key & DIRECT_PIPE) ? g_direct_fs : g_fs;
    ci.vertex_input_state.vertex_buffer_descriptions = &vb;
    ci.vertex_input_state.num_vertex_buffers = 1;
    ci.vertex_input_state.vertex_attributes = hardware ? hw_attributes : va;
    ci.vertex_input_state.num_vertex_attributes = hardware ? SDL_arraysize(hw_attributes) : SDL_arraysize(va);
    ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;  /* culled on the CPU like the PSP does */
    ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    if (hardware && ((key >> 61) & 3)) {
        ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_BACK;
        ci.rasterizer_state.front_face = ((key >> 61) & 3) == 1 ? SDL_GPU_FRONTFACE_CLOCKWISE
                                                               : SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    }
    ci.rasterizer_state.enable_depth_clip = g_mali_compat;
    ci.multisample_state.sample_count = g_sc;
    ci.depth_stencil_state.enable_depth_test = true;
    ci.depth_stencil_state.compare_op = k_cmp[(key >> 16) & 7];
    ci.depth_stencil_state.enable_depth_write = (key >> 19) & 1;
    if ((key >> 20) & 1) {
        SDL_GPUStencilOpState so;
        so.compare_op = k_cmp[(key >> 21) & 7];
        so.fail_op = k_sop[(key >> 24) & 7];
        so.depth_fail_op = k_sop[(key >> 27) & 7];
        so.pass_op = k_sop[(key >> 30) & 7];
        ci.depth_stencil_state.enable_stencil_test = true;
        ci.depth_stencil_state.front_stencil_state = so;
        ci.depth_stencil_state.back_stencil_state = so;
        ci.depth_stencil_state.compare_mask = (Uint8)(key >> 33);
        ci.depth_stencil_state.write_mask = (Uint8)(key >> 41);
    }
    ci.target_info.color_target_descriptions = &ct;
    ci.target_info.num_color_targets = 1;
    ci.target_info.depth_stencil_format = g_dsfmt;
    ci.target_info.has_depth_stencil_target = true;
    g_pipes[g_npipes].key = key;
    g_pipes[g_npipes].p = SDL_CreateGPUGraphicsPipeline(g_dev, &ci);
    if (!g_pipes[g_npipes].p) fprintf(stderr, "[gpu] pipeline %llX: %s\n", (unsigned long long)key, SDL_GetError());
    g_st.pipelines++;
    return g_npipes++;
}

/* the full-screen passes of post.hlsl, for a colour format and sample count */
static SDL_GPUGraphicsPipeline *post_pipeline_locked(SDL_GPUTextureFormat fmt, SDL_GPUSampleCount sc);
/* the window pass (game thread) and post_chain (worker) may both ask with GOW_VK_GE_THREAD */
static pthread_mutex_t g_pp_lock = PTHREAD_MUTEX_INITIALIZER;
static SDL_GPUGraphicsPipeline *post_pipeline(SDL_GPUTextureFormat fmt, SDL_GPUSampleCount sc) {
    pthread_mutex_lock(&g_pp_lock);
    SDL_GPUGraphicsPipeline *p = post_pipeline_locked(fmt, sc);
    pthread_mutex_unlock(&g_pp_lock);
    return p;
}
static SDL_GPUGraphicsPipeline *post_pipeline_locked(SDL_GPUTextureFormat fmt, SDL_GPUSampleCount sc) {
    for (int i = 0; i < g_nppipes; i++) if (g_ppipes[i].fmt == fmt && g_ppipes[i].samples == (int)sc) return g_ppipes[i].p;
    if (g_nppipes == (int)(sizeof(g_ppipes) / sizeof(g_ppipes[0]))) return NULL;
    SDL_GPUColorTargetDescription ct;
    memset(&ct, 0, sizeof(ct));
    ct.format = fmt;
    SDL_GPUGraphicsPipelineCreateInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.vertex_shader = g_post_vs;
    ci.fragment_shader = g_post_fs;
    ci.rasterizer_state.enable_depth_clip = g_mali_compat;
    ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    ci.multisample_state.sample_count = sc;
    ci.target_info.color_target_descriptions = &ct;
    ci.target_info.num_color_targets = 1;
    SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(g_dev, &ci);
    if (!p) fprintf(stderr, "[gpu] post pipeline: %s\n", SDL_GetError());
    g_ppipes[g_nppipes].fmt = fmt;
    g_ppipes[g_nppipes].samples = (int)sc;
    g_ppipes[g_nppipes++].p = p;
    return p;
}

/* One full-screen pass of post.hlsl into viewport vp of dst: u->src is the source rectangle in
 * texels of src (tw x th). */
static void post_pass(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *dst, SDL_GPUTextureFormat fmt, SDL_GPUSampleCount sc, SDL_GPULoadOp load,
                      const SDL_GPUViewport *vp, const SDL_Rect *scissor, SDL_GPUTexture *src, int tw, int th, PostU *u, int linear) {
    SDL_GPUGraphicsPipeline *p = post_pipeline(fmt, sc);
    if (!p) return;
    SDL_GPUColorTargetInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.texture = dst;
    ci.load_op = load;
    ci.store_op = SDL_GPU_STOREOP_STORE;
    ci.clear_color.a = 1.0f;
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, &ci, 1, NULL);
    SDL_BindGPUGraphicsPipeline(rp, p);
    SDL_SetGPUViewport(rp, vp);
    if (scissor) SDL_SetGPUScissor(rp, scissor);
    u->size[0] = (float)tw; u->size[1] = (float)th; u->size[2] = 1.0f / tw; u->size[3] = 1.0f / th;
    SDL_GPUTextureSamplerBinding tb = { src, linear ? g_linear : g_point };
    SDL_BindGPUFragmentSamplers(rp, 0, &tb, 1);
    SDL_PushGPUFragmentUniformData(cmd, 0, u, sizeof(*u));
    SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
    SDL_EndGPURenderPass(rp);
}

/* --- samplers -------------------------------------------------------------------- */
/* PSP texture filtering: the level of detail is log2(texels per pixel) plus an offset in
 * 1/16 levels (LOD mode 0); minf above level 0, magf at or below it; mipf blends levels.
 * Mode 2 uses the offset as a constant level. Mode 1 (slope from w) is approximated by mode 0.
 * Options: --lod-bias adds to the mip level; --aniso filters 3D textures anisotropically (linear
 * filtering only); at a higher internal resolution, sprites drawing texels 1:1 keep point
 * sampling, so that they look as at 1x and do not take in the texels next to them. */
static SDL_GPUSampler *sampler_for(const GpuDraw *d) {
    int levels = d->textured && d->levels > 1 ? d->levels : 1;
    int nearest = g_scale > 1 && d->pixel_mapped && !d->tex_target;
    /* anisotropy only with linear filtering (some drivers fail on anisotropic point sampling), and
     * not after a driver refused an anisotropic sampler once (g_aniso_failed) */
    int aniso = rt_gpu_opt.aniso > 1 && !g_aniso_failed && d->textured && !d->through && !d->tex_target && d->minf && d->magf && !nearest;
    uint32_t key = (uint32_t)(d->minf & 1) | (uint32_t)(d->magf & 1) << 1 | (uint32_t)(d->mipf & 1) << 2 |
                   (uint32_t)(d->clampS & 1) << 3 | (uint32_t)(d->clampT & 1) << 4 | (uint32_t)(d->lodmode & 3) << 5 |
                   (uint32_t)(d->lodoff & 0x3FF) << 7 | (uint32_t)(levels - 1) << 17 | (uint32_t)aniso << 22 | (uint32_t)nearest << 23;
    for (int i = 0; i < g_nsamps; i++)
        if (g_samps[i].key == key) return g_samps[i].s;
    SDL_GPUSamplerCreateInfo si;
    memset(&si, 0, sizeof(si));
    si.min_filter = d->minf && !nearest ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
    si.mag_filter = d->magf && !nearest ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
    si.mipmap_mode = d->mipf ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    si.address_mode_u = d->clampS ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    si.address_mode_v = d->clampT ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    float off = (float)d->lodoff / 16.0f, top = (float)(levels - 1);
    if (d->lodmode == 2) {
        float l = off < 0 ? 0 : off > top ? top : off;
        si.min_lod = si.max_lod = l;
    } else {
        float bias = off + (levels > 1 ? rt_gpu_opt.lod_bias : 0.0f);
        si.mip_lod_bias = bias < -15.99f ? -15.99f : bias > 15.99f ? 15.99f : bias;  /* the D3D12 / Vulkan limits */
        si.min_lod = 0;
        si.max_lod = top;
    }
    if (aniso) {
        si.enable_anisotropy = true;
        si.max_anisotropy = (float)(rt_gpu_opt.aniso > 16 ? 16 : rt_gpu_opt.aniso);
        si.min_filter = si.mag_filter = SDL_GPU_FILTER_LINEAR;
        si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
    }
    if (g_nsamps >= MAX_SAMPLERS) {
        /* never create samplers without bound (drivers have a limited sampler heap): use a shared one */
        if (!g_samp_overflow++) fprintf(stderr, "[gpu] more than %d sampler kinds: using a plain linear sampler for the rest\n", MAX_SAMPLERS);
        return g_linear;
    }
    SDL_GPUSampler *s = SDL_CreateGPUSampler(g_dev, &si);
    if (!s && aniso) {
        /* the driver refused anisotropic filtering: carry on without it rather than crash */
        fprintf(stderr, "[gpu] the driver refused an anisotropic sampler (%dx): %s; anisotropic filtering is off from here\n",
                rt_gpu_opt.aniso, SDL_GetError());
        g_aniso_failed = 1;
        si.enable_anisotropy = false;
        si.max_anisotropy = 0;
        s = SDL_CreateGPUSampler(g_dev, &si);
    }
    if (!s) {
        if (!g_samp_failed++) fprintf(stderr, "[gpu] SDL_CreateGPUSampler failed: %s; using a plain linear sampler\n", SDL_GetError());
        return g_linear;
    }
    g_samps[g_nsamps].key = key;
    g_samps[g_nsamps++].s = s;
    return s;
}

/* --- texture packs ------------------------------------------------------------------
 * A texture's pack key is a hash of its decoded picture (level 0, RGBA): the same picture has the
 * same key whatever its address, format, palette or swizzling. --texture-dump writes each new
 * picture once as DIR/<key>.png (16 hex digits); --texture-pack loads DIR/<key>.png, of any size,
 * in its place (with a full mip chain made on the GPU). Texture coordinates are normalized, so a
 * bigger picture needs nothing else. */
#define PACK_SLOTS 65536  /* power of two */
typedef struct { uint64_t key; SDL_GPUTexture *tex; int w, levels, failed; } PackEntry;
static PackEntry *g_pack;     /* the pack's keys; the texture once loaded */
static uint64_t *g_dumped;    /* keys already dumped */
static SDL_GPUTexture **g_mipgen;
static size_t g_nmipgen, g_mipcap;

static uint64_t image_key(const uint32_t *px, int w, int h) {
    uint64_t a = 0x9E3779B97F4A7C15ull ^ ((uint64_t)w << 32 | (uint32_t)h), b = 0xC2B2AE3D27D4EB4Full;
    size_t n = (size_t)w * h, i = 0;
    for (; i + 2 <= n; i += 2) {
        a = (a ^ px[i]) * 0x100000001B3ull; a ^= a >> 29;
        b = (b ^ px[i + 1]) * 0x100000001B3ull; b ^= b >> 31;
    }
    if (i < n) a = (a ^ px[i]) * 0x100000001B3ull;
    a ^= b * 0x165667B19E3779F9ull;
    return (a ^ (a >> 33)) | 1;
}

static uint64_t *key_slot(uint64_t *set, uint64_t key) {
    size_t i = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 48) & (PACK_SLOTS - 1);
    for (int n = 0; n < PACK_SLOTS && set[i] && set[i] != key; n++) i = (i + 1) & (PACK_SLOTS - 1);
    return &set[i];
}

static PackEntry *pack_find(uint64_t key) {
    size_t i = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 48) & (PACK_SLOTS - 1);
    for (int n = 0; n < PACK_SLOTS && g_pack[i].key; n++, i = (i + 1) & (PACK_SLOTS - 1))
        if (g_pack[i].key == key) return &g_pack[i];
    return NULL;
}

static void pack_index(void) {
    const char *dir = rt_gpu_opt.texture_pack;
    if (rt_gpu_opt.texture_dump) {
        SDL_CreateDirectory(rt_gpu_opt.texture_dump);
        g_dumped = calloc(PACK_SLOTS, sizeof(uint64_t));
    }
    if (!dir) return;
    g_pack = calloc(PACK_SLOTS, sizeof(PackEntry));
    int n = 0, found = 0;
    char **files = SDL_GlobDirectory(dir, "*.png", SDL_GLOB_CASEINSENSITIVE, &n);
    for (int i = 0; files && i < n && found < PACK_SLOTS / 2; i++) {
        const char *name = strrchr(files[i], '/') ? strrchr(files[i], '/') + 1 : files[i];
        char *end;
        uint64_t key = strtoull(name, &end, 16);
        if (end - name != 16 || SDL_strcasecmp(end, ".png")) continue;
        size_t s = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 48) & (PACK_SLOTS - 1);
        while (g_pack[s].key && g_pack[s].key != key) s = (s + 1) & (PACK_SLOTS - 1);
        if (!g_pack[s].key) found++;
        g_pack[s].key = key;
    }
    SDL_free(files);
    printf("[gpu] texture pack %s: %d replacement textures (of %d .png files)\n", dir, found, n);
    /* PPSSPP packs (textures.ini, its own hashes) don't match: say so instead of silently doing nothing */
    char ini[1024];
    snprintf(ini, sizeof(ini), "%s/textures.ini", dir);
    if (!found && SDL_GetPathInfo(ini, NULL))
        fprintf(stderr, "[gpu] texture pack %s has a textures.ini: it is a PPSSPP pack, which this port can't load (its file names "
                        "are PPSSPP's texture hashes). This port loads <16 hex digits>.png files named as --texture-dump writes them.\n", dir);
    else if (n && !found)
        fprintf(stderr, "[gpu] texture pack %s: none of its .png files is named <16 hex digits>.png as --texture-dump writes them\n", dir);
}

static void dump_texture(uint64_t key, int w, int h, const uint32_t *rgba) {
    if (!g_dumped || w < 4 || h < 4) return;
    uint64_t *slot = key_slot(g_dumped, key);
    if (*slot) return;  /* dumped already, or the set is full */
    *slot = key;
    SDL_Surface *s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, (void *)rgba, w * 4);
    char path[1024];
    snprintf(path, sizeof(path), "%s/%016llx.png", rt_gpu_opt.texture_dump, (unsigned long long)key);
    if (s && SDL_SavePNG(s, path)) g_st.dumped++;
    SDL_DestroySurface(s);
}

/* the pack's picture for this key, loaded (and its mip chain queued) the first time */
static PackEntry *pack_texture(uint64_t key) {
    PackEntry *p = g_pack ? pack_find(key) : NULL;
    if (!p || p->tex || p->failed) return p && p->tex ? p : NULL;
    char path[1024];
    snprintf(path, sizeof(path), "%s/%016llx.png", rt_gpu_opt.texture_pack, (unsigned long long)key);
    SDL_Surface *s = SDL_LoadPNG(path), *c = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32) : NULL;
    SDL_DestroySurface(s);
    if (!c) { fprintf(stderr, "[gpu] texture pack: %s: %s\n", path, SDL_GetError()); p->failed = 1; return NULL; }
    int w = c->w, h = c->h, levels = 1;
    while ((w >> levels) || (h >> levels)) levels++;
    p->tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, w, h, levels,
                          SDL_GPU_SAMPLECOUNT_1);
    if (!p->tex) { SDL_DestroySurface(c); p->failed = 1; return NULL; }
    p->levels = levels;
    p->w = w;
    size_t bytes = (size_t)w * h * 4, off = (g_upsize + 511) & ~(size_t)511;
    grow((void **)&g_upbytes, &g_upbcap, off + bytes, 1);
    for (int y = 0; y < h; y++) memcpy(g_upbytes + off + (size_t)y * w * 4, (const uint8_t *)c->pixels + (size_t)y * c->pitch, (size_t)w * 4);
    g_upsize = off + bytes;
    SDL_DestroySurface(c);
    grow((void **)&g_ups, &g_upcap, g_nups + 1, sizeof(Upload));
    memset(&g_ups[g_nups], 0, sizeof(Upload));
    g_ups[g_nups].tex = p->tex; g_ups[g_nups].offset = (uint32_t)off; g_ups[g_nups].w = w; g_ups[g_nups].h = h;
    g_nups++;
    if (levels > 1) {
        grow((void **)&g_mipgen, &g_mipcap, g_nmipgen + 1, sizeof(SDL_GPUTexture *));
        g_mipgen[g_nmipgen++] = p->tex;
    }
    g_st.pack_loads++;
    g_st.upload_bytes += bytes;
    return p;
}

/* --tex-upscale: level 0 scaled up with xBRZ, its mip chain made on the GPU (like a pack's picture). Textures
 * bigger than 256x256 (rare on the PSP, already detailed) and tiny ones stay as they are. 1 when done. */
static int upscale_texture(TexEntry *e, uint64_t key, int w, int h, const uint32_t *rgba) {
    int f = rt_gpu_opt.tex_upscale;
    if (f < 2 || w < 4 || h < 4 || (size_t)w * h > 256 * 256) return 0;
    int sw = w * f, sh = h * f, levels = 1;
    while ((sw >> levels) || (sh >> levels)) levels++;
    SDL_GPUTexture *tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
                                       sw, sh, levels, SDL_GPU_SAMPLECOUNT_1);
    if (!tex) return 0;
    size_t bytes = (size_t)sw * sh * 4, off = (g_upsize + 511) & ~(size_t)511;
    grow((void **)&g_upbytes, &g_upbcap, off + bytes, 1);
    uint64_t t0 = SDL_GetTicksNS();
    rt_xbrz_scale(f, rgba, w, h, (uint32_t *)(g_upbytes + off));
    g_st.upscale_ns += SDL_GetTicksNS() - t0;
    g_upsize = off + bytes;
    grow((void **)&g_ups, &g_upcap, g_nups + 1, sizeof(Upload));
    memset(&g_ups[g_nups], 0, sizeof(Upload));
    g_ups[g_nups].tex = tex; g_ups[g_nups].offset = (uint32_t)off; g_ups[g_nups].w = sw; g_ups[g_nups].h = sh;
    g_nups++;
    if (levels > 1) {
        grow((void **)&g_mipgen, &g_mipcap, g_nmipgen + 1, sizeof(SDL_GPUTexture *));
        g_mipgen[g_nmipgen++] = tex;
    }
    e->tex = tex;
    e->key = key;
    e->w = w;
    e->h = h;
    e->levels = levels;
    e->lod_shift = 0;
    while ((w << (e->lod_shift + 1)) <= sw) e->lod_shift++;
    e->replaced = 0;
    e->scaled = 1;
    e->used = g_frame;
    g_tex_count++;
    g_st.uploads++;
    g_st.upscaled++;
    g_st.upload_bytes += bytes;
    return 1;
}

/* --- textures -------------------------------------------------------------------- */
static TexEntry *tex_slot(uint64_t key) {
    size_t i = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 50) & (TEX_SLOTS - 1);
    while (g_tex[i].key && g_tex[i].key != key) i = (i + 1) & (TEX_SLOTS - 1);
    return &g_tex[i];
}

int rt_gpu_texture_resident(uint64_t key) {
    TexEntry *e = tex_slot(key | 1);
    if (!e->key) return 0;
    e->used = g_frame;
    return 1;
}

void rt_gpu_texture_upload(uint64_t key, int w, int h, int levels, const uint32_t *rgba) {
    key |= 1;
    TexEntry *e = tex_slot(key);
    if (e->key) return;
    if (g_tex_count > TEX_SLOTS * 3 / 4) return;  /* full until the next eviction */
    int nl = levels < 1 ? 1 : levels;
    if (g_pack || g_dumped) {
        uint64_t ik = image_key(rgba, w, h);
        dump_texture(ik, w, h, rgba);
        PackEntry *p = pack_texture(ik);
        if (p) {  /* the pack's picture: shared by every texture with this picture, kept for the run */
            e->tex = p->tex;
            e->key = key;
            e->w = w;
            e->h = h;
            e->levels = p->levels;
            e->lod_shift = 0;  /* mip levels the pack's picture has above the PSP's level 0 */
            while ((w << (e->lod_shift + 1)) <= p->w) e->lod_shift++;
            e->replaced = 1;
            e->used = g_frame;
            g_tex_count++;
            g_st.replaced++;
            return;
        }
    }
    if (upscale_texture(e, key, w, h, rgba)) return;
    e->tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, w, h, nl, SDL_GPU_SAMPLECOUNT_1);
    if (!e->tex) return;
    e->key = key;
    e->scaled = 0;
    e->w = w;
    e->h = h;
    e->levels = nl;
    e->replaced = 0;
    e->used = g_frame;
    g_tex_count++;
    for (int l = 0; l < nl; l++) {
        int lw = w >> l > 0 ? w >> l : 1, lh = h >> l > 0 ? h >> l : 1;
        size_t bytes = (size_t)lw * lh * 4, off = (g_upsize + 511) & ~(size_t)511;
        grow((void **)&g_upbytes, &g_upbcap, off + bytes, 1);
        memcpy(g_upbytes + off, rgba, bytes);
        rgba += (size_t)lw * lh;
        g_upsize = off + bytes;
        grow((void **)&g_ups, &g_upcap, g_nups + 1, sizeof(Upload));
        g_ups[g_nups].tex = e->tex;
        g_ups[g_nups].offset = (uint32_t)off;
        g_ups[g_nups].w = lw;
        g_ups[g_nups].h = lh;
        g_ups[g_nups].level = l;
        g_nups++;
        g_st.upload_bytes += bytes;
    }
    g_st.uploads++;
}

/* releases textures not used for a while (after the frame was submitted) */
static void evict_textures(void) {
    if (g_tex_count < TEX_SLOTS / 2 && g_frame % 600) return;
    TexEntry *old = g_tex;
    g_tex = calloc(TEX_SLOTS, sizeof(TexEntry));
    g_tex_count = 0;
    for (size_t i = 0; i < TEX_SLOTS; i++) {
        if (!old[i].key) continue;
        if (g_frame - old[i].used > 300) {
            if (!old[i].replaced) SDL_ReleaseGPUTexture(g_dev, old[i].tex);  /* a pack's picture stays */
            continue;
        }
        *tex_slot(old[i].key) = old[i];
        g_tex_count++;
    }
    free(old);
}

/* releases pooled textures not used for a while (at a high internal resolution they are big) */
static void evict_pool(void) {
    if (g_frame % 120) return;
    int n = 0;
    for (int i = 0; i < g_nsnaps; i++) {
        if (g_frame - g_snaps[i].used > 240) {
            g_st.snap_bytes -= (uint64_t)g_snaps[i].w * g_snaps[i].h * 4;
            SDL_ReleaseGPUTexture(g_dev, g_snaps[i].tex);
            continue;
        }
        g_snaps[n++] = g_snaps[i];
    }
    g_nsnaps = n;
}

/* --- recording ------------------------------------------------------------------- */
static void color_f(uint32_t c, float out[4]) {
    for (int i = 0; i < 3; i++) out[i] = ((c >> (8 * i)) & 0xFF) / 255.0f;
    out[3] = 1.0f;
}

static bool can_sample_target(const GpuDraw *d, int read, int write, int x, int y) {
    if (!g_direct_fs || g_samples != 1 || (d->flags & GPU_F_CLEAR)) return false;
    if (read == write) { ++g_direct_self; return false; }
    const Target *t = &g_targets[read];
    if (x < 0 || y < 0 || d->tex_w <= 0 || d->tex_h <= 0 || d->tex_w > t->w - x || d->tex_h > t->h - y) {
        ++g_direct_bounds;
        return false;
    }
    // A repeat seam into a subregion needs taps on both sides of that region.
    if ((d->minf || d->magf) && ((!d->clampS && d->tex_w < t->w) || (!d->clampT && d->tex_h < t->h))) {
        ++g_direct_repeat;
        return false;
    }
    return true;
}

/* GOW_VK_DIRECT_VERTS=1: decode hardware vertices straight into a mapped transfer buffer instead
 * of g_hwverts, so upload_frame has no second copy of them to make. The buffer is mapped (cycled) at
 * the first hardware draw after a submit. Vertices are decoded into a small cached scratch block
 * first and copied out in order, because the mapped memory may be write-combined and the decoder
 * writes one field at a time. When a frame needs more than the buffer holds, the rest of that
 * frame goes to g_hwverts as before and the buffer is made larger before the next map. */
#define HWV_CHUNK 256
static int g_direct_verts = -1;
static SDL_GPUTransferBuffer *g_hwv_tbuf;
static GpuHwVertex *g_hwv_map;       /* mapped g_hwv_tbuf, or NULL */
static size_t g_hwv_cap;             /* in vertices */
static size_t g_hwv_direct;          /* vertices of this submit that are in g_hwv_map */
static size_t g_hwv_want;            /* most vertices one submit needed */
static int g_hwv_spill;              /* the rest of this submit goes to g_hwverts */
static uint64_t g_hwv_spills, g_hwv_direct_total;

static int direct_verts(const GpuHwSrc *source, uint32_t vertices) {
    if (g_direct_verts < 0) {
        const char *e = getenv("GOW_VK_DIRECT_VERTS");
        g_direct_verts = e && !strcmp(e, "1");
        if (g_direct_verts) puts("[gpu] hardware vertices decoded straight into the upload buffer");
    }
    if (!g_direct_verts || g_hwv_spill) return 0;
    const size_t need = g_nhwverts + vertices;
    if (!g_hwv_map) {
        if (g_nhwverts) { g_hwv_spill = 1; return 0; }  /* earlier draws of this submit are in g_hwverts */
        size_t want = need > g_hwv_want ? need : g_hwv_want;
        if (want < 16384) want = 16384;
        if (want > g_hwv_cap) {
            if (g_hwv_tbuf) SDL_ReleaseGPUTransferBuffer(g_dev, g_hwv_tbuf);
            g_hwv_cap = want + want / 2;
            SDL_GPUTransferBufferCreateInfo ti = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, (Uint32)(g_hwv_cap * sizeof(GpuHwVertex)), 0 };
            g_hwv_tbuf = SDL_CreateGPUTransferBuffer(g_dev, &ti);
            if (!g_hwv_tbuf) { g_hwv_cap = 0; g_hwv_spill = 1; return 0; }
        }
        g_hwv_map = SDL_MapGPUTransferBuffer(g_dev, g_hwv_tbuf, true);
        if (!g_hwv_map) { g_hwv_spill = 1; return 0; }
    }
    if (need > g_hwv_cap) {
        g_hwv_spill = 1;
        g_hwv_spills++;
        return 0;
    }
    static GpuHwVertex scratch[HWV_CHUNK];
    GpuHwVertex *dst = g_hwv_map + g_nhwverts;
    const float id = (float)g_last_hwblock;
    for (uint32_t first = 0; first < vertices; first += HWV_CHUNK) {
        const uint32_t n = vertices - first < HWV_CHUNK ? vertices - first : HWV_CHUNK;
        rt_gpu_decode_hw_part(source, first, n, scratch);
        for (uint32_t i = 0; i < n; ++i) scratch[i].id = id;
        memcpy(dst + first, scratch, n * sizeof(GpuHwVertex));
    }
    g_hwv_direct = need;
    g_hwv_direct_total += vertices;
    return 1;
}

/* unmaps the direct vertex buffer before a copy pass reads it; returns its vertex count */
static size_t direct_verts_unmap(void) {
    if (!g_hwv_map) return 0;
    SDL_UnmapGPUTransferBuffer(g_dev, g_hwv_tbuf);
    g_hwv_map = NULL;
    if (g_nhwverts > g_hwv_want) g_hwv_want = g_nhwverts;
    return g_hwv_direct;
}

static void append_hw(const GpuDraw *d, Target *t, int ox, int oy, SDL_Rect sc,
                      const float *parameters, uint32_t vectors, const GpuHwSrc *source,
                      uint32_t vertices, const uint32_t *indices, uint32_t n) {
    const size_t floats = vectors * 4;
    float adjusted[GPU_HW_BLOCK * 4];
    /* A block is relative to the current upload and target origin.
     * A submit resets g_last_hwsize even if GE state is unchanged. */
    const bool hit = source->revision && source->revision == g_last_revision &&
                     g_last_hwsize == vectors && ox == g_last_ox && oy == g_last_oy;
    if ((!hit || g_verify_params) && (ox || oy)) {
        memcpy(adjusted, parameters, floats * sizeof(float));
        adjusted[32] += (float)ox;
        adjusted[33] += (float)oy;
        parameters = adjusted;
    }
    if (hit) {
        ++g_param_hits;
        if (g_verify_params && memcmp(g_hwparams + g_last_hwblock * 4, parameters, floats * sizeof(float))) {
            fprintf(stderr, "[gpu] parameter reuse mismatch\n");
            abort();
        }
    } else if (g_last_hwsize != vectors || memcmp(g_hwparams + g_last_hwblock * 4, parameters, floats * sizeof(float))) {
        grow((void **)&g_hwparams, &g_hwpcap, g_nhwparams + floats, sizeof(float));
        memcpy(g_hwparams + g_nhwparams, parameters, floats * sizeof(float));
        g_last_hwblock = (uint32_t)(g_nhwparams / 4);
        g_last_hwsize = vectors;
        g_nhwparams += floats;
        g_hwblocks++;
    }
    g_last_revision = source->revision;
    g_last_ox = ox;
    g_last_oy = oy;
    if (!direct_verts(source, vertices)) {
        /* with GOW_VK_DIRECT_VERTS, g_hwverts only holds what did not fit in the mapped buffer */
        const size_t base = g_nhwverts - g_hwv_direct;
        grow((void **)&g_hwverts, &g_hwvcap, base + vertices, sizeof(GpuHwVertex));
        GpuHwVertex *out = g_hwverts + base;
        rt_gpu_decode_hw(source, vertices, out);
        for (uint32_t i = 0; i < vertices; ++i) out[i].id = (float)g_last_hwblock;
    }
    grow((void **)&g_hwindices, &g_hwicap, g_nhwindices + n, sizeof(uint32_t));
    /* The last command owns the entire merged draw, including fast joins.
     * Keep the original stream for a whole-submit fallback on overflow. */
    if (g_idx16 && !g_index_overflow) {
        uint32_t base = g_cmds[g_ncmds - 1].offset;
        uint32_t max_local = 0;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t value = (uint32_t)g_nhwverts + indices[i];
            g_hwindices[g_nhwindices + i] = value;
            if (value - base > max_local) max_local = value - base;
        }
        if (base > INT32_MAX || max_local >= UINT16_MAX) g_index_overflow = true;
    } else {
        for (uint32_t i = 0; i < n; ++i) g_hwindices[g_nhwindices + i] = (uint32_t)g_nhwverts + indices[i];
    }
    g_nhwverts += vertices;
    g_nhwindices += n;
    if (sc.w && sc.h) mark_written(t, sc.x, sc.y, sc.x + sc.w, sc.y + sc.h);
    note_stencil_write(t, d, d->sref);
    t->drawn_frame = g_frame;
    t->fmt = (int)d->fb_fmt;
    g_st.draws++;
    g_st.verts += vertices;
    g_hwdraws++;
    g_hwvertices += vertices;
    g_hwindex_count += n;
}

#include "subtle_glow.h"

/* Follow the PSP framebuffer feedback sequence used by the GLES classifier.
 * Keep the blur's scratch writes. The glow stage can omit its intermediate
 * draws as well as the final composition. */
static int skip_post_effect(const GpuDraw *draw) {
    static uint64_t frame;
    static unsigned stage;
    if (frame != g_frame) { frame = g_frame; stage = 0; }
    if (!draw->textured || !draw->tex_target || draw->fb_fmt != 3 ||
        draw->tex_bpp != 4 || (draw->flags & GPU_F_CLEAR)) return 0;
    const int to_display = rt_gpu_shown_fb(draw->fb_addr);
    const int from_display = rt_gpu_shown_fb(draw->tex_addr);
    if (!to_display && from_display) {
        if (draw->blend) stage = GPU_NO_GLOW;
        else if (stage != GPU_NO_GLOW) stage = GPU_NO_BLUR;
    }
    if (stage == GPU_NO_BLUR && to_display && rt_gpu_reduce_effect(GPU_NO_BLUR)) {
        ++g_blur_draws_removed;
        return 1;
    }
    if (stage == GPU_NO_GLOW && (rt_gpu_reduce_effect(GPU_NO_GLOW) ||
        (g_subtle && replace_glow(draw, to_display, from_display)))) {
        ++g_glow_draws_removed;
        return 1;
    }
    return 0;
}

static void record_draw(const GpuDraw *d, const GpuVertex *v, uint32_t n, int cull,
                        const float *parameters, uint32_t vectors, const GpuHwSrc *source,
                        uint32_t vertices, const uint32_t *indices) {
    if (!g_dev || !n) return;
    if ((g_subtle || (g_effect_mask & (GPU_NO_BLUR | GPU_NO_GLOW))) && skip_post_effect(d)) return;
    const bool hardware = source != NULL;
    int bpp = d->fb_fmt == 3 ? 4 : 2, ox, oy;
    uint32_t pitch = (d->fb_stride ? d->fb_stride : 512) * (uint32_t)bpp;
    int ti = target_for_draw(d->fb_addr, pitch, bpp, (int)d->fb_fmt, &ox, &oy);
    Target *t = &g_targets[ti];
    /* texture: decoded from memory, or a snapshot of what the GPU drew there */
    SDL_GPUTexture *tex = NULL;
    float region[4] = { 0 };
    bool direct = false;
    uint32_t extra = 0;
    if (d->textured) {
        if (d->tex_target) {
            int tx = 0, ty = 0, s = target_for_texture(d->tex_addr, d->tex_pitch, d->tex_bpp, &tx, &ty);
            if (s >= 0 && can_sample_target(d, s, ti, tx, ty)) {
                record_resolve(s);  // preserve the snapshot path's stencil-to-alpha ordering
                const Target *src = &g_targets[s];
                tex = src->tex;
                region[0] = d->tex_w * src->s; region[1] = d->tex_h * src->s;
                region[2] = tx * src->s; region[3] = ty * src->s;
                direct = true;
                extra |= (d->clampS ? F_CLAMP_S : 0) | (d->clampT ? F_CLAMP_T : 0);
                ++g_direct_draws;
            } else if (s >= 0) tex = snapshot(s, tx, ty, d->tex_w, d->tex_h);
            if (d->tex_fmt == 0) extra |= F_TEXOPAQUE;  /* 565 has no alpha */
            static long trace_frame = -2;
            if (trace_frame == -2) { const char *e = getenv("RT_GPU_TRACE_FRAME"); trace_frame = e ? atol(e) : -1; }
            if ((long)g_frame == trace_frame)
                printf("[gpu-rtt] draw to %08X (target %08X +%d,%d) samples %08X pitch %u fmt %d %dx%d from target %08X +%d,%d\n",
                       d->fb_addr, t->addr, ox, oy, d->tex_addr, d->tex_pitch, d->tex_fmt, d->tex_w, d->tex_h,
                       s >= 0 ? g_targets[s].addr : 0, tx, ty);
        } else {
            TexEntry *e = tex_slot(d->tex_key | 1);
            if (e->key) {
                tex = e->tex;
                e->used = g_frame;
                if (e->replaced || e->scaled) {  /* a pack's or an upscaled picture: its own mip chain */
                    static GpuDraw dr;
                    dr = *d;
                    dr.levels = e->levels;
                    if (dr.lodmode == 2) dr.lodoff += 16 * e->lod_shift;  /* a constant level counts from the PSP's level 0 */
                    dr.pixel_mapped = 0;
                    d = &dr;
                }
            }
        }
    }
    /* Adapt GLES state reuse at the command boundary. Resolve VRAM and
     * texture changes first. Never step across a copy, resolve or submit. */
    static GpuDraw last_draw;
    static size_t last_count;
    static int last_cull;
    const bool eligible = g_state_reuse && hardware && !d->tex_target &&
                          !d->clear_stencil && rt_gpu_opt.aniso <= 1;
    const size_t previous_count = g_ncmds;
    Cmd *last = g_ncmds ? &g_cmds[g_ncmds - 1] : NULL;
    const bool candidate = eligible && last && last_count == g_ncmds &&
        last->kind == CMD_DRAW && last->indexed && last->target == ti &&
        last->first + last->count == g_nhwindices && last->tex == tex &&
        ox == g_last_ox && oy == g_last_oy && cull == last_cull &&
        !memcmp(&last_draw, d, sizeof(*d));
    if (!eligible) last_count = 0;
    if (candidate) {
        ++g_state_hits;
        /* Verification builds the ordinary command and requires the full
         * upstream pipeline, sampler, scissor and uniform test to merge it. */
        if (!g_verify_params) {
            last->count += n;
            g_st.merged++;
            append_hw(d, t, ox, oy, last->scissor, parameters, vectors, source, vertices, indices, n);
            return;
        }
    }
    /* blending */
    int uses_a = 0, uses_b = 0, srcfix = 0;
    SDL_GPUBlendFactor sf = SDL_GPU_BLENDFACTOR_ONE, df = SDL_GPU_BLENDFACTOR_ZERO;
    SDL_FColor bc = { 0, 0, 0, 1 };
    if (d->blend) {
        sf = map_factor(d->bsrc, 0, d->fixa, &uses_a);
        df = map_factor(d->bdst, 1, d->fixb, &uses_b);
        if (uses_a && uses_b) { srcfix = 1; sf = SDL_GPU_BLENDFACTOR_ONE; uses_a = 0; }
        float c[4];
        color_f(uses_a ? d->fixa : d->fixb, c);
        bc.r = c[0]; bc.g = c[1]; bc.b = c[2];
    }
    uint32_t wmask = ((d->mask_rgb & 0xFF) != 0xFF ? 1u : 0) | ((d->mask_rgb & 0xFF00) != 0xFF00 ? 2u : 0) |
                     ((d->mask_rgb & 0xFF0000) != 0xFF0000 ? 4u : 0) | (d->write_alpha ? 8u : 0);
    /* stencil: tested and updated in the depth-stencil buffer as the PSP does in the alpha channel */
    uint64_t skey = 0;
    int sref = 0;
    if (d->clear_stencil) {
        skey = 1 | 1u << 1 | 2u << 4 | 2u << 7 | 2u << 10 | 0xFFull << 13 | (uint64_t)(~d->skeep & 0xFF) << 21;
        sref = v[0].c0[3];
    } else if (d->stest) {
        skey = 1 | (uint64_t)(d->sfunc & 7) << 1 | (uint64_t)(d->sfail & 7) << 4 | (uint64_t)(d->zfail & 7) << 7 |
               (uint64_t)(d->zpass & 7) << 10 | (uint64_t)(d->smask & 0xFF) << 13 | (uint64_t)(~d->skeep & 0xFF) << 21;
        sref = d->sref & 0xFF;
    }
    uint64_t key = (d->blend ? 1u : 0) | ((uint64_t)sf << 1) | ((uint64_t)df << 5) | ((uint64_t)k_op[d->beq % 6] << 9) |
                   ((uint64_t)wmask << 12) | ((uint64_t)(d->zfunc & 7) << 16) | ((uint64_t)(d->zwrite ? 1 : 0) << 19) | skey << 20;
    if (hardware) key |= HW_PIPE | (uint64_t)cull << 61;
    if (direct) key |= DIRECT_PIPE;
    Cmd *c = new_cmd(CMD_DRAW);
    c->target = ti;
    c->pipe = pipeline(key);
    c->indexed = hardware;
    if (hardware && g_idx16) c->offset = (uint32_t)g_nhwverts;
    c->blend_const = bc;
    c->stencil = skey != 0;
    c->stencil_ref = sref;
    int x1 = imax(d->sx1 + ox, 0), y1 = imax(d->sy1 + oy, 0);
    int x2 = imin(d->sx2 + ox, t->w - 1), y2 = imin(d->sy2 + oy, t->h - 1);
    c->scissor.x = x1; c->scissor.y = y1;
    c->scissor.w = x2 >= x1 ? x2 - x1 + 1 : 0; c->scissor.h = y2 >= y1 ? y2 - y1 + 1 : 0;
    c->tex = tex;
    c->sampler = sampler_for(d);
    c->fu.mode[0] = d->flags | (srcfix ? F_SRCFIX : 0) | extra;
    if (d->textured && !tex) c->fu.mode[0] &= ~(uint32_t)GPU_F_TEX;  /* texture not available: untextured */
    c->fu.mode[1] = d->texfunc;
    c->fu.mode[2] = d->afunc;
    c->fu.mode[3] = (d->aref & 0xFF) | ((d->amask & 0xFF) << 8);
    color_f(d->env, c->fu.env);
    color_f(d->fogcol, c->fu.fogcol);
    color_f(d->fixa, c->fu.fixa);
    c->fu.zrange[0] = d->minz / 65535.0f;
    c->fu.zrange[1] = d->maxz / 65535.0f;
    memcpy(c->fu.region, region, sizeof(region));
    c->first = (uint32_t)(hardware ? g_nhwindices : g_nverts);
    c->count = n;
    SDL_Rect sc = c->scissor;
    /* the PSP draws in many short strips: a draw with the same state as the command just
     * before it (same target, pipeline, texture, sampler and uniforms) extends that command */
    Cmd *p = g_ncmds >= 2 ? c - 1 : NULL;
    if (p && p->kind == CMD_DRAW && p->first + p->count == c->first && p->target == c->target && p->pipe == c->pipe &&
        p->tex == c->tex && p->sampler == c->sampler && p->stencil == c->stencil && p->stencil_ref == c->stencil_ref &&
        !memcmp(&p->scissor, &c->scissor, sizeof(c->scissor)) && !memcmp(&p->blend_const, &c->blend_const, sizeof(c->blend_const)) &&
        !memcmp(&p->fu, &c->fu, sizeof(c->fu))) {
        p->count += n;
        g_ncmds--;
        g_st.merged++;
    }
    if (hardware) {
        if (candidate && g_ncmds != previous_count) {
            fprintf(stderr, "[gpu] expected adjacent hardware merge failed\n");
            abort();
        }
        if (eligible) {
            last_draw = *d;
            last_cull = cull;
            last_count = g_ncmds;
        }
        append_hw(d, t, ox, oy, sc, parameters, vectors, source, vertices, indices, n);
        return;
    }
    grow((void **)&g_verts, &g_vcap, g_nverts + n, sizeof(GpuVertex));
    GpuVertex *o = g_verts + g_nverts;
    memcpy(o, v, n * sizeof(GpuVertex));
    float bx0 = 1e30f, by0 = 1e30f, bx1 = -1e30f, by1 = -1e30f;
    for (uint32_t i = 0; i < n; i++) {
        o[i].x += (float)ox;
        o[i].y += (float)oy;
        if (o[i].x < bx0) bx0 = o[i].x;
        if (o[i].x > bx1) bx1 = o[i].x;
        if (o[i].y < by0) by0 = o[i].y;
        if (o[i].y > by1) by1 = o[i].y;
    }
    /* --aspect: 2D on a shown framebuffer (HUD, text, markers placed over the 3D view) is drawn
     * narrower around the centre, as the 3D view is, so that the wider window gives it back its
     * shape. Not full-width passes (screen effects, fades), clears, or copies of render targets. */
    float sq = rt_gpu_aspect_squeeze();
    if (sq != 1.0f && d->through && !d->tex_target && !(d->flags & GPU_F_CLEAR) && bx1 - bx0 < DISP_W - 8 && rt_gpu_shown_fb(t->addr)) {
        float cx = (float)ox + DISP_W / 2.0f, cy = (float)oy + DISP_H / 2.0f;
        if (sq < 1.0f) {
            /* --hud-edges (experimental): 2D wholly in the left or right 35% keeps its shape at that edge of the wide
             * window instead of in the 16:9 area in the middle; the rest stays centred. A text whose letters are
             * separate draws across that line comes apart, so it is off by default. */
            float ax = cx;
            if (rt_gpu_opt.hud_edges && bx1 < (float)ox + DISP_W * 0.35f) ax = (float)ox;
            else if (rt_gpu_opt.hud_edges && bx0 > (float)ox + DISP_W * 0.65f) ax = (float)ox + DISP_W;
            for (uint32_t i = 0; i < n; i++) o[i].x = ax + (o[i].x - ax) * sq;
        } else {
            /* a narrower window (4:3): the 3D view is cropped at the sides, and the HUD is drawn
             * lower in height by the same factor instead, so that it keeps its shape and stays whole */
            for (uint32_t i = 0; i < n; i++) o[i].y = cy + (o[i].y - cy) / sq;
        }
    }
    g_nverts += n;
    int wx0 = imax(x1, (int)bx0), wy0 = imax(y1, (int)by0), wx1 = imin(x2 + 1, (int)bx1 + 1), wy1 = imin(y2 + 1, (int)by1 + 1);
    if (sc.w && sc.h) mark_written(t, wx0, wy0, wx1, wy1);
    if (skey) note_stencil_write(t, d, sref);
    t->drawn_frame = g_frame;
    t->fmt = (int)d->fb_fmt;
    g_st.draws++;
    g_st.verts += n;
    /* a 32-bit fill over memory a 16-bit target uses (games clear 16-bit buffers with 32-bit
     * fills): the same fill there, when the 32-bit value is two equal 16-bit pixels */
    if (bpp == 4 && !d->textured && !(d->flags & GPU_F_FOG) && !d->mask_rgb && !d->skeep && wx1 > wx0 && wy1 > wy0) {
        int same = 1, alpha = -1;
        for (uint32_t i = 1; i < n && same; i++) same = !memcmp(v[i].c0, v[0].c0, 4) && !memcmp(v[i].c1, v[0].c1, 3);
        same = same && !v[0].c1[0] && !v[0].c1[1] && !v[0].c1[2];
        if (d->blend && !(d->bsrc == 2 && d->bdst == 3 && d->beq == 0 && v[0].c0[3] == 255)) same = 0;
        if (d->flags & GPU_F_CLEAR) alpha = d->clear_stencil ? v[0].c0[3] : -1;
        else if (d->stest && d->sfunc == 1 && d->zfunc == 1) alpha = d->zpass == 1 ? 0 : d->zpass == 2 ? (d->sref & 0xFF) : -1;
        uint32_t v32 = (uint32_t)v[0].c0[0] | (uint32_t)v[0].c0[1] << 8 | (uint32_t)v[0].c0[2] << 16 | (uint32_t)alpha << 24;
        if (same && alpha >= 0 && (v32 & 0xFFFF) == (v32 >> 16)) {
            uint8_t px[2] = { (uint8_t)v32, (uint8_t)(v32 >> 8) };
            for (int i = 0; i < g_ntargets; i++) {
                Target *u = &g_targets[i];
                if (i == ti || u->pitch != t->pitch || u->bpp != 2) continue;
                int64_t off = (int64_t)t->addr - (int64_t)u->addr, dy = off >= 0 ? off / u->pitch : -((-off + u->pitch - 1) / u->pitch);
                int64_t dxb = off - dy * (int64_t)u->pitch;  /* bytes */
                if (dxb & 1 || dxb + (int64_t)wx1 * 4 > (int64_t)u->pitch) continue;
                int ux0 = imax(0, (int)(dxb / 2) + 2 * wx0), ux1 = imin(u->w, (int)(dxb / 2) + 2 * wx1);
                int uy0 = imax(0, (int)dy + wy0), uy1 = imin(u->h, (int)dy + wy1);
                if (ux1 <= ux0 || uy1 <= uy0 || ux1 <= u->ux0 || ux0 >= u->ux1 || uy1 <= u->uy0 || uy0 >= u->uy1) continue;
                record_quad(i, ux0, uy0, ux1, uy1, pixel_in(px, u->fmt), 1ull << 16 | 7ull << 12, 0, 0);
                mark_written(u, ux0, uy0, ux1, uy1);
                g_st.fills++;
            }
        }
    }
}

int rt_gpu_hw_ready(void) { return g_hw_vs != NULL; }

void rt_gpu_draw_hw(const GpuDraw *draw, int cull, const float *parameters, uint32_t vectors,
                    const GpuHwSrc *source, uint32_t vertices, const uint32_t *indices, uint32_t count) {
    record_draw(draw, NULL, count, cull, parameters, vectors, source, vertices, indices);
}

void rt_gpu_draw(const GpuDraw *draw, const GpuVertex *vertices, uint32_t count) {
    record_draw(draw, vertices, count, 0, NULL, 0, NULL, 0, NULL);
}

/* --- submission -------------------------------------------------------------------- */
/* Submissions that keep failing mean the device is gone (e.g. VK_ERROR_DEVICE_LOST after a driver
 * reset), and SDL's own cleanup can crash after that: stop with a line the launcher shows. A
 * single failure (a present that fails once) is only logged. */
#define SUBMIT_FAILS_MAX 10
static int g_submit_fails;  /* in a row */

static void submitted(bool ok) {
    /* atomic: with GOW_VK_GE_THREAD the worker and the game thread both submit */
    if (ok) { __atomic_store_n(&g_submit_fails, 0, __ATOMIC_RELAXED); return; }
    const int fails = __atomic_add_fetch(&g_submit_fails, 1, __ATOMIC_RELAXED);
    if (fails == 1) fprintf(stderr, "[gpu] submitting GPU work failed: %s\n", SDL_GetError());
    if (fails < SUBMIT_FAILS_MAX) return;
    fprintf(stderr, "[gpu] submitting GPU work failed %d times in a row: the graphics device was lost; stopping\n", g_submit_fails);
    fflush(stdout);
    fflush(stderr);
    exit(1);
}

static void submit(SDL_GPUCommandBuffer *cmd) { submitted(SDL_SubmitGPUCommandBuffer(cmd)); }

/* A buffer the frame needs could not be created or mapped: the graphics card's memory is full (a high internal
 * resolution or MSAA, other programs on the GPU) or the device is gone. Writing through the NULL would crash
 * without a word, so stop with a line the launcher shows (it offers a lighter preset). */
static void gpu_out_of_memory(const char *what) {
    fprintf(stderr, "[gpu] out of GPU memory: %s failed (%s); stopping. A lower resolution or MSAA needs less.\n", what,
            SDL_GetError());
    fflush(stdout);
    fflush(stderr);
    exit(1);
}

/* submits and waits until the GPU has done it */
static void submit_and_wait_timed(SDL_GPUCommandBuffer *cmd, uint64_t *submit_done) {
    SDL_GPUFence *f = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (submit_done) *submit_done = SDL_GetTicksNS();
    submitted(f != NULL);
    if (!f) return;
    SDL_WaitForGPUFences(g_dev, true, &f, 1);
    SDL_ReleaseGPUFence(g_dev, f);
}

static void submit_and_wait(SDL_GPUCommandBuffer *cmd) { submit_and_wait_timed(cmd, NULL); }

static void reserve_hw_buffer(SDL_GPUBuffer **buffer, uint32_t *capacity, uint32_t bytes, SDL_GPUBufferUsageFlags usage) {
    if (bytes <= *capacity) return;
    if (*buffer) SDL_ReleaseGPUBuffer(g_dev, *buffer);
    *capacity = bytes + bytes / 2;
    SDL_GPUBufferCreateInfo info = { usage, *capacity, 0 };
    *buffer = SDL_CreateGPUBuffer(g_dev, &info);
    if (!*buffer) gpu_out_of_memory("creating a hardware vertex buffer");
}

static void upload_frame(SDL_GPUCommandBuffer *cmd) {
    uint32_t vbytes = (uint32_t)(g_nverts * sizeof(GpuVertex));
    /* GOW_VK_DIRECT_VERTS: the first direct_bytes are already in g_hwv_tbuf, the rest in g_hwverts */
    const uint32_t direct_bytes = (uint32_t)(direct_verts_unmap() * sizeof(GpuHwVertex));
    const uint32_t all_hw_vertex_bytes = (uint32_t)(g_nhwverts * sizeof(GpuHwVertex));
    uint32_t hw_vertex_bytes = all_hw_vertex_bytes - direct_bytes;  /* the part staged in g_tbuf */
    g_use16 = g_idx16 && g_nhwindices && !g_index_overflow;
    uint32_t hw_index_bytes = (uint32_t)(g_nhwindices * sizeof(uint32_t));
    if (g_use16) {
        /* Preserve four-byte alignment for the copy and the following parameters. */
        uint32_t packed = ((uint32_t)g_nhwindices * 2u + 3u) & ~3u;
        g_i16_bytes += hw_index_bytes - packed;
        hw_index_bytes = packed;
    } else if (g_idx16 && g_nhwindices) ++g_i16_fallback;
    uint32_t hw_param_bytes = (uint32_t)(g_nhwparams * sizeof(float));
    uint32_t hw_index_offset = vbytes + hw_vertex_bytes;
    uint32_t hw_param_offset = hw_index_offset + hw_index_bytes;
    g_voff = (uint32_t)((hw_param_offset + hw_param_bytes + 511) & ~511u);
    uint32_t total = g_voff + (uint32_t)g_upsize;
    if (!total && !direct_bytes) return;
    /* Whole logical buffers only. A spill writes the tail separately and
     * rules out redirecting either half to one contiguous source. */
    if (g_copy_probe) {
        g_copy_bytes += (uint64_t)vbytes + all_hw_vertex_bytes + hw_index_bytes + hw_param_bytes;
        g_aligned_bytes += vbytes;
        if (direct_bytes && hw_vertex_bytes) g_split_bytes += all_hw_vertex_bytes;
        else if (direct_bytes || !(vbytes & 255)) g_aligned_bytes += all_hw_vertex_bytes;
        if (!(hw_index_offset & 255)) g_aligned_bytes += hw_index_bytes;
        if (!(hw_param_offset & 255)) g_aligned_bytes += hw_param_bytes;
    }
    if (total && total > g_tbuf_size) {
        if (g_tbuf) SDL_ReleaseGPUTransferBuffer(g_dev, g_tbuf);
        g_tbuf_size = total + total / 2;
        SDL_GPUTransferBufferCreateInfo ti = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, g_tbuf_size, 0 };
        g_tbuf = SDL_CreateGPUTransferBuffer(g_dev, &ti);
        if (!g_tbuf) gpu_out_of_memory("creating the upload buffer");
    }
    if (vbytes > g_vbuf_size) {
        if (g_vbuf) SDL_ReleaseGPUBuffer(g_dev, g_vbuf);
        g_vbuf_size = vbytes + vbytes / 2;
        SDL_GPUBufferCreateInfo bi = { SDL_GPU_BUFFERUSAGE_VERTEX, g_vbuf_size, 0 };
        g_vbuf = SDL_CreateGPUBuffer(g_dev, &bi);
        if (!g_vbuf) gpu_out_of_memory("creating the vertex buffer");
    }
    if (all_hw_vertex_bytes) {
        reserve_hw_buffer(&g_hw_vbuf, &g_hw_vsize, all_hw_vertex_bytes, SDL_GPU_BUFFERUSAGE_VERTEX);
        reserve_hw_buffer(&g_hw_ibuf, &g_hw_isize, hw_index_bytes, SDL_GPU_BUFFERUSAGE_INDEX);
        reserve_hw_buffer(&g_hw_pbuf, &g_hw_psize, hw_param_bytes, SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ);
    }
    if (total) {
        uint8_t *p = SDL_MapGPUTransferBuffer(g_dev, g_tbuf, true);
        static long fail_at = -2;  /* RT_GPU_FAIL_AT=N: the map fails at frame N, to test this path */
        if (fail_at == -2) { const char *e = getenv("RT_GPU_FAIL_AT"); fail_at = e ? atol(e) : -1; }
        if (fail_at >= 0 && (long)g_frame == fail_at) p = NULL;
        if (!p) gpu_out_of_memory("mapping the upload buffer");
        if (vbytes) memcpy(p, g_verts, vbytes);
        if (hw_vertex_bytes) memcpy(p + vbytes, g_hwverts, hw_vertex_bytes);
        if (all_hw_vertex_bytes) {
            if (g_use16) {
                uint16_t *out = (uint16_t *)(p + hw_index_offset);
                for (size_t k = 0; k < g_ncmds; ++k) {
                    const Cmd *c = &g_cmds[k];
                    if (c->kind != CMD_DRAW || !c->indexed) continue;
                    for (uint32_t j = c->first; j < c->first + c->count; ++j)
                        out[j] = (uint16_t)(g_hwindices[j] - c->offset);
                }
                if (g_nhwindices & 1) out[g_nhwindices] = 0;
            } else memcpy(p + hw_index_offset, g_hwindices, hw_index_bytes);
            memcpy(p + hw_param_offset, g_hwparams, hw_param_bytes);
        }
        if (g_upsize) memcpy(p + g_voff, g_upbytes, g_upsize);
        SDL_UnmapGPUTransferBuffer(g_dev, g_tbuf);
    }
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    if (vbytes) {
        SDL_GPUTransferBufferLocation src = { g_tbuf, 0 };
        SDL_GPUBufferRegion dst = { g_vbuf, 0, vbytes };
        SDL_UploadToGPUBuffer(cp, &src, &dst, true);
    }
    if (all_hw_vertex_bytes) {
        /* only the first upload into g_hw_vbuf may cycle it: a second cycle would drop the first */
        bool cycle_vbuf = true;
        if (direct_bytes) {
            SDL_GPUTransferBufferLocation src = { g_hwv_tbuf, 0 };
            SDL_GPUBufferRegion dst = { g_hw_vbuf, 0, direct_bytes };
            SDL_UploadToGPUBuffer(cp, &src, &dst, true);
            cycle_vbuf = false;
        }
        if (hw_vertex_bytes) {
            SDL_GPUTransferBufferLocation src = { g_tbuf, vbytes };
            SDL_GPUBufferRegion dst = { g_hw_vbuf, direct_bytes, hw_vertex_bytes };
            SDL_UploadToGPUBuffer(cp, &src, &dst, cycle_vbuf);
        }
        SDL_GPUTransferBufferLocation source[] = { {g_tbuf, hw_index_offset}, {g_tbuf, hw_param_offset} };
        SDL_GPUBufferRegion target[] = { {g_hw_ibuf, 0, hw_index_bytes}, {g_hw_pbuf, 0, hw_param_bytes} };
        for (int i = 0; i < 2; ++i) SDL_UploadToGPUBuffer(cp, source + i, target + i, true);
    }
    for (size_t i = 0; i < g_nups; i++) {
        SDL_GPUTextureTransferInfo src = { g_tbuf, g_voff + g_ups[i].offset, (Uint32)g_ups[i].w, (Uint32)g_ups[i].h };
        SDL_GPUTextureRegion dst;
        memset(&dst, 0, sizeof(dst));
        dst.texture = g_ups[i].tex;
        dst.mip_level = (Uint32)g_ups[i].level;
        dst.w = (Uint32)g_ups[i].w;
        dst.h = (Uint32)g_ups[i].h;
        dst.d = 1;
        SDL_UploadToGPUTexture(cp, &src, &dst, false);
    }
    SDL_EndGPUCopyPass(cp);
    for (size_t i = 0; i < g_nmipgen; i++) SDL_GenerateMipmapsForGPUTexture(cmd, g_mipgen[i]);  /* texture pack pictures */
    g_nmipgen = 0;
}

/* commands other than draws run between render passes, in order: copies (snapshots, transfers),
 * uploads into targets, blits (scaled copies) and unresolves */
static void run_other(SDL_GPUCommandBuffer *cmd, const Cmd *c) {
    if (c->kind == CMD_GLOW) { run_glow(cmd, c); return; }
    if (c->kind == CMD_UNRESOLVE) {
        const Target *t = &g_targets[c->target];
        int s = t->s;
        SDL_GPUViewport vp = { 0, 0, (float)(t->w * s), (float)(t->h * s), 0.0f, 1.0f };
        SDL_Rect sc = { c->scissor.x * s, c->scissor.y * s, c->scissor.w * s, c->scissor.h * s };
        PostU u;
        memset(&u, 0, sizeof(u));
        u.src[2] = (float)(t->w * s);
        u.src[3] = (float)(t->h * s);
        u.mode[0] = P_COPY;
        post_pass(cmd, t->ms, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, g_sc, SDL_GPU_LOADOP_LOAD, &vp, &sc, t->tex, t->w * s, t->h * s, &u, 0);
        return;
    }
    if (c->w <= 0 || c->h <= 0) return;
    if (c->kind == CMD_BLIT) {
        SDL_GPUBlitInfo bi;
        memset(&bi, 0, sizeof(bi));
        bi.source.texture = c->tex;
        bi.source.x = (Uint32)c->sx; bi.source.y = (Uint32)c->sy; bi.source.w = (Uint32)c->sw; bi.source.h = (Uint32)c->sh;
        bi.destination.texture = c->dst;
        bi.destination.x = (Uint32)c->dx; bi.destination.y = (Uint32)c->dy; bi.destination.w = (Uint32)c->w; bi.destination.h = (Uint32)c->h;
        bi.load_op = SDL_GPU_LOADOP_LOAD;
        bi.filter = c->filter;
        SDL_BlitGPUTexture(cmd, &bi);
        return;
    }
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    if (c->kind == CMD_COPY) {
        SDL_GPUTextureLocation s, d;
        memset(&s, 0, sizeof(s));
        memset(&d, 0, sizeof(d));
        s.texture = c->tex; s.x = (Uint32)c->sx; s.y = (Uint32)c->sy;
        d.texture = c->dst; d.x = (Uint32)c->dx; d.y = (Uint32)c->dy;
        SDL_CopyGPUTextureToTexture(cp, &s, &d, (Uint32)c->w, (Uint32)c->h, 1, false);
    } else {
        SDL_GPUTextureTransferInfo src = { g_tbuf, g_voff + c->offset, (Uint32)c->w, (Uint32)c->h };
        SDL_GPUTextureRegion r;
        memset(&r, 0, sizeof(r));
        r.texture = c->dst; r.x = (Uint32)c->dx; r.y = (Uint32)c->dy; r.w = (Uint32)c->w; r.h = (Uint32)c->h; r.d = 1;
        SDL_UploadToGPUTexture(cp, &src, &r, false);
    }
    SDL_EndGPUCopyPass(cp);
}

static int drawable(const Cmd *c) { return c->count && c->scissor.w && c->scissor.h && g_pipes[c->pipe].p; }

/* Multisampling: a pass resolves its multisampled colour into the target's colour texture only
 * when a command reads that texture before the next pass on the target, or when it is the
 * target's last pass in this submission. The flag goes on the pass's first draw. */
static void plan_resolves(void) {
    if (g_samples == 1) return;
    int open[MAX_TARGETS], cur = -1;
    for (int i = 0; i < g_ntargets; i++) open[i] = -1;
    for (size_t i = 0; i < g_ncmds; i++) {
        Cmd *c = &g_cmds[i];
        if (c->kind == CMD_DRAW) {
            if (!drawable(c)) continue;
            if (c->target != cur) {
                open[c->target] = (int)i;  /* the pass before on this target, if undecided, needs no resolve */
                c->resolve = 0;
                cur = c->target;
            }
            continue;
        }
        cur = -1;
        if (c->src_target >= 0 && open[c->src_target] >= 0) {
            g_cmds[open[c->src_target]].resolve = 1;
            open[c->src_target] = -1;
        }
    }
    for (int i = 0; i < g_ntargets; i++) if (open[i] >= 0) g_cmds[open[i]].resolve = 1;
}

/* GOW_VK_STATE_FILTER=1: skip scissor, blend constant, stencil reference, sampler and fragment
 * uniform calls that repeat the previous draw's value inside the same render pass. A uniform push
 * makes SDL write a new ring slot and rebind the descriptor set with new dynamic offsets on the next
 * draw, so most of the saving is there. SDL sets its own defaults at each pass begin, so the cache
 * is cleared there too. Dynamic state survives pipeline binds (all SDL pipelines declare the same
 * dynamic state), and SDL rebinds the current uniform offsets after a pipeline bind. */
static int g_state_filter = -1;
static uint64_t g_sf_skipped_uniforms, g_sf_skipped_state;
typedef struct {
    int valid;
    SDL_Rect sc;
    SDL_FColor blend;
    int stencil_ref;               /* -1: not set in this pass */
    SDL_GPUTexture *tex;
    SDL_GPUSampler *sampler;
    size_t usize;
    FragU fu;
} DrawState;

#include "pass_plan.h"

static void render_frame(SDL_GPUCommandBuffer *cmd) {
    plan_resolves();
    if (g_samples == 1 && (g_fold || g_discard)) plan_passes();
    if (g_state_filter < 0) {
        const char *e = getenv("GOW_VK_STATE_FILTER");
        g_state_filter = e && !strcmp(e, "1");
        if (g_state_filter) puts("[gpu] per-draw state filter enabled");
    }
    DrawState ds;
    memset(&ds, 0, sizeof(ds));
    SDL_GPURenderPass *pass = NULL;
    int cur_t = -1, cur_pipe = -1, cur_indexed = -1, s = 1;
    for (size_t i = 0; i < g_ncmds; i++) {
        Cmd *c = &g_cmds[i];
        if (c->kind != CMD_DRAW) {
            if (pass) { SDL_EndGPURenderPass(pass); pass = NULL; cur_t = -1; }
            run_other(cmd, c);
            continue;
        }
        if (!drawable(c)) continue;
        if (c->target != cur_t) {
            if (pass) SDL_EndGPURenderPass(pass);
            Target *t = &g_targets[c->target];
            s = t->s;
            SDL_GPUColorTargetInfo ci;
            memset(&ci, 0, sizeof(ci));
            ci.texture = t->ms ? t->ms : t->tex;
            ci.load_op = SDL_GPU_LOADOP_LOAD;  /* a new target was uploaded from memory first */
            ci.store_op = SDL_GPU_STOREOP_STORE;
            if (t->ms && c->resolve) {
                /* the resolve texture only on a pass that resolves: SDL's Vulkan backend keys its
                 * framebuffer cache on it but builds the framebuffer by the store op, so a pass that
                 * only stores would leave a framebuffer without the resolve attachment for the next
                 * resolving pass (wrong attachment count, then VK_ERROR_DEVICE_LOST) */
                ci.resolve_texture = t->tex;
                ci.store_op = SDL_GPU_STOREOP_RESOLVE_AND_STORE;
                g_st.msaa_resolves++;
            }
            SDL_GPUDepthStencilTargetInfo di;
            memset(&di, 0, sizeof(di));
            di.texture = t->ds;
            di.load_op = t->ds_init ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
            di.store_op = SDL_GPU_STOREOP_STORE;
            di.stencil_load_op = t->ds_init ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
            di.stencil_store_op = SDL_GPU_STOREOP_STORE;
            di.clear_depth = 0.0f;
            di.clear_stencil = 0;
            if (c->fold & PASS_COLOR) {
                const uint8_t *rgba = g_verts[c->first].c0;
                ci.load_op = SDL_GPU_LOADOP_CLEAR;
                ci.clear_color = (SDL_FColor){rgba[0]/255.f, rgba[1]/255.f, rgba[2]/255.f, rgba[3]/255.f};
            }
            if (c->fold & PASS_DEPTH) di.load_op = SDL_GPU_LOADOP_CLEAR; /* proven zero */
            if (c->fold & PASS_STENCIL) {
                di.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
                di.clear_stencil = (Uint8)c->stencil_ref;
            }
            if (c->discard & PASS_DEPTH) {
                di.store_op = SDL_GPU_STOREOP_DONT_CARE;
                ++g_depth_discards;
            }
            if (c->discard & PASS_STENCIL) {
                di.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
                ++g_stencil_discards;
            }
            t->ds_init = 1;
            pass = SDL_BeginGPURenderPass(cmd, &ci, 1, &di);
            SDL_GPUViewport vp = { 0, 0, (float)(t->w * s), (float)(t->h * s), 0.0f, 1.0f };
            SDL_SetGPUViewport(pass, &vp);
            float screen[4] = { 2.0f / t->w, 2.0f / t->h, 0, 0 };
            SDL_PushGPUVertexUniformData(cmd, 0, screen, sizeof(screen));
            cur_t = c->target;
            cur_pipe = -1;
            cur_indexed = -1;
            ds.valid = 0;
            g_st.passes++;
            if (c->fold) { ++g_folded; continue; }
        }
        if (c->pipe != cur_pipe) {
            SDL_BindGPUGraphicsPipeline(pass, g_pipes[c->pipe].p);
            cur_pipe = c->pipe;
        }
        if (cur_indexed != c->indexed) {
            SDL_GPUBufferBinding vertex = { c->indexed ? g_hw_vbuf : g_vbuf, 0 };
            SDL_BindGPUVertexBuffers(pass, 0, &vertex, 1);
            if (c->indexed) {
                SDL_GPUBufferBinding index = { g_hw_ibuf, 0 };
                SDL_BindGPUIndexBuffer(pass, &index, g_use16 ? SDL_GPU_INDEXELEMENTSIZE_16BIT : SDL_GPU_INDEXELEMENTSIZE_32BIT);
                SDL_BindGPUVertexStorageBuffers(pass, 0, &g_hw_pbuf, 1);
            }
            cur_indexed = c->indexed;
        }
        SDL_Rect sc = { c->scissor.x * s, c->scissor.y * s, c->scissor.w * s, c->scissor.h * s };
        SDL_GPUTextureSamplerBinding tb = { c->tex ? c->tex : g_white, c->sampler };
        const size_t uniforms = (g_pipes[c->pipe].key & DIRECT_PIPE) ? sizeof(c->fu) : offsetof(FragU, region);
        if (!g_state_filter) {
            SDL_SetGPUScissor(pass, &sc);
            SDL_SetGPUBlendConstants(pass, c->blend_const);
            if (c->stencil) SDL_SetGPUStencilReference(pass, (Uint8)c->stencil_ref);
            SDL_BindGPUFragmentSamplers(pass, 0, &tb, 1);
            SDL_PushGPUFragmentUniformData(cmd, 0, &c->fu, (Uint32)uniforms);
        } else {
            if (!ds.valid || memcmp(&ds.sc, &sc, sizeof(sc))) {
                SDL_SetGPUScissor(pass, &sc);
                ds.sc = sc;
            } else g_sf_skipped_state++;
            if (!ds.valid || memcmp(&ds.blend, &c->blend_const, sizeof(ds.blend))) {
                SDL_SetGPUBlendConstants(pass, c->blend_const);
                ds.blend = c->blend_const;
            } else g_sf_skipped_state++;
            if (c->stencil) {
                if (!ds.valid || ds.stencil_ref != c->stencil_ref) {
                    SDL_SetGPUStencilReference(pass, (Uint8)c->stencil_ref);
                    ds.stencil_ref = c->stencil_ref;
                } else g_sf_skipped_state++;
            } else if (!ds.valid) ds.stencil_ref = -1;
            if (!ds.valid || ds.tex != tb.texture || ds.sampler != tb.sampler) {
                SDL_BindGPUFragmentSamplers(pass, 0, &tb, 1);
                ds.tex = tb.texture;
                ds.sampler = tb.sampler;
            }
            if (!ds.valid || ds.usize != uniforms || memcmp(&ds.fu, &c->fu, uniforms)) {
                SDL_PushGPUFragmentUniformData(cmd, 0, &c->fu, (Uint32)uniforms);
                ds.usize = uniforms;
                memcpy(&ds.fu, &c->fu, uniforms);
            } else g_sf_skipped_uniforms++;
            ds.valid = 1;
        }
        if (c->indexed) SDL_DrawGPUIndexedPrimitives(pass, c->count, 1, c->first, g_use16 ? (Sint32)c->offset : 0, 0);
        else SDL_DrawGPUPrimitives(pass, c->count, 1, c->first, 0);
    }
    if (pass) SDL_EndGPURenderPass(pass);
}

static void reset_recorded(void) {
    g_nverts = 0;
    g_nhwverts = g_nhwindices = g_nhwparams = 0;
    g_index_overflow = false;
    g_hwv_direct = 0;
    g_hwv_spill = 0;
    g_last_hwblock = g_last_hwsize = 0;
    g_ncmds = 0;
    g_nups = 0;
    g_upsize = 0;
}

/* Submits the work recorded so far (before a readback in the middle of a frame). */
static void submit_pending(void) {
    if (!g_ncmds && !g_nups) return;
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) return;
    upload_frame(cmd);
    render_frame(cmd);
    submit(cmd);
    reset_recorded();
    g_st.submits++;
}

/* staging for reading a scaled target back at 1x */
static int readback_texture(int w, int h) {
    if (g_rb && g_rb_w >= w && g_rb_h >= h) return 1;
    if (g_rb) SDL_ReleaseGPUTexture(g_dev, g_rb);
    g_rb_w = imax(w, g_rb_w);
    g_rb_h = imax(h, g_rb_h);
    g_rb = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, g_rb_w,
                        g_rb_h, 1, SDL_GPU_SAMPLECOUNT_1);
    return g_rb != NULL;
}

/* Records the copy of rectangle (x, y, w, h) of tex into a transfer buffer at the end of cmd,
 * submits cmd and waits for it, and reads the pixels (RGBA8) into out. */
static int download_tex(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *src, int x, int y, int w, int h, uint32_t *out) {
    uint32_t bytes = (uint32_t)w * (uint32_t)h * 4;
    SDL_GPUTransferBufferCreateInfo ti = { SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, bytes, 0 };
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(g_dev, &ti);
    if (!tb) { SDL_CancelGPUCommandBuffer(cmd); return 0; }
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureRegion r;
    memset(&r, 0, sizeof(r));
    r.texture = src;
    r.x = (Uint32)x; r.y = (Uint32)y; r.w = (Uint32)w; r.h = (Uint32)h; r.d = 1;
    SDL_GPUTextureTransferInfo dst = { tb, 0, (Uint32)w, (Uint32)h };
    SDL_DownloadFromGPUTexture(cp, &r, &dst);
    SDL_EndGPUCopyPass(cp);
    submit_and_wait(cmd);
    const uint8_t *p = SDL_MapGPUTransferBuffer(g_dev, tb, false);
    if (!p) gpu_out_of_memory("mapping a readback buffer");
    memcpy(out, p, bytes);
    SDL_UnmapGPUTransferBuffer(g_dev, tb);
    SDL_ReleaseGPUTransferBuffer(g_dev, tb);
    g_st.readbacks++;
    return 1;
}

/* Reads rectangle (x, y, w, h) of target ti (PSP pixels) as RGBA8 into out, after all work
 * recorded before. A scaled target is brought to 1x on the GPU first: point-sampled (DL_POINT:
 * data the CPU reads back keeps exact values) or box-filtered (DL_BOX: pictures). */
static int download(int ti, int x, int y, int w, int h, uint32_t *out, int mode) {
    if (w <= 0 || h <= 0) return 0;
    submit_pending();
    const Target *t = &g_targets[ti];
    int s = t->s, rx = x * s, ry = y * s;
    SDL_GPUTexture *src = t->tex;
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) return 0;
    if (s > 1) {
        if (!readback_texture(w, h)) { SDL_CancelGPUCommandBuffer(cmd); return 0; }
        if (mode == DL_BOX) {
            PostU u;
            memset(&u, 0, sizeof(u));
            u.src[0] = (float)rx; u.src[1] = (float)ry; u.src[2] = (float)(rx + w * s); u.src[3] = (float)(ry + h * s);
            u.mode[0] = P_BOX;
            u.mode[1] = (uint32_t)s;
            SDL_GPUViewport vp = { 0, 0, (float)w, (float)h, 0.0f, 1.0f };
            post_pass(cmd, g_rb, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_SAMPLECOUNT_1, SDL_GPU_LOADOP_DONT_CARE, &vp, NULL, t->tex,
                      t->w * s, t->h * s, &u, 0);
        } else {
            SDL_GPUBlitInfo bi;
            memset(&bi, 0, sizeof(bi));
            bi.source.texture = t->tex;
            bi.source.x = (Uint32)rx; bi.source.y = (Uint32)ry; bi.source.w = (Uint32)(w * s); bi.source.h = (Uint32)(h * s);
            bi.destination.texture = g_rb;
            bi.destination.w = (Uint32)w; bi.destination.h = (Uint32)h;
            bi.load_op = SDL_GPU_LOADOP_DONT_CARE;
            bi.filter = SDL_GPU_FILTER_NEAREST;
            SDL_BlitGPUTexture(cmd, &bi);
        }
        src = g_rb;
        rx = ry = 0;
    }
    return download_tex(cmd, src, rx, ry, w, h, out);
}

/* Writes the w x h region at (x, y) of target ti into PSP memory, in the target's format. */
static void write_back(int ti, int x, int y, int w, int h) {
    Target *t = &g_targets[ti];
    w = imin(w, t->w - x);
    h = imin(h, t->h - y);
    if (w <= 0 || h <= 0) return;
    grow((void **)&g_dl, &g_dlcap, (size_t)w * h, sizeof(uint32_t));
    record_resolve(ti);  /* memory gets the stencil in the alpha channel */
    if (!download(ti, x, y, w, h, g_dl, DL_POINT)) return;
    for (int j = 0; j < h; j++) {
        uint8_t *row = rt_ptr(t->addr + (uint32_t)(y + j) * t->pitch) + (size_t)x * t->bpp;
        for (int i = 0; i < w; i++) pixel_out(row + (size_t)i * t->bpp, g_dl[(size_t)j * w + i], t->fmt);
    }
}

void rt_gpu_transfer_begin(uint32_t src, uint32_t spitch, int sx, int sy, uint32_t dst, uint32_t dpitch, int dx, int dy,
                           int w, int h, int bpp, int readback) {
    g_xfer_gpu = 0;
    if (!g_dev) return;
    int stx = 0, sty = 0, dtx = 0, dty = 0;
    int s = target_for_rect(src, spitch, bpp, sx, sy, w, h, 1, &stx, &sty);
    if (s < 0) return;
    int d = target_for_rect(dst, dpitch, bpp, dx, dy, w, h, 0, &dtx, &dty);
    if (d >= 0) {
        /* through a snapshot: source and destination may overlap */
        SDL_GPUTexture *snap = snapshot(s, stx, sty, w, h);
        if (!snap) return;
        Target *dt = &g_targets[d];
        int ss = g_targets[s].s, ds = dt->s, cw = imin(w, dt->w - dtx), ch = imin(h, dt->h - dty);
        if (ss == ds) {
            Cmd *c = new_cmd(CMD_COPY);
            c->tex = snap;
            c->dst = dt->tex;
            c->dx = dtx * ds; c->dy = dty * ds;
            c->w = cw * ds;
            c->h = ch * ds;
        } else {
            record_blit(snap, -1, 0, 0, cw * ss, ch * ss, dt->tex, dtx * ds, dty * ds, cw * ds, ch * ds, SDL_GPU_FILTER_NEAREST);
        }
        unresolve(d, dtx, dty, cw, ch);
        mark_written(dt, dtx, dty, dtx + w, dty + h);
        g_xfer_gpu = 1;
        g_st.gpu_copies++;
        return;
    }
    if (readback) write_back(s, stx, sty, w, h);  /* the copy in memory then moves what the GPU drew */
}

/* PSP memory changed under a rectangle of a target: the target takes it */
static void memory_written(uint32_t dst, uint32_t dpitch, int dx, int dy, int w, int h, int bpp, SDL_GPUFilter filter) {
    if (!g_dev) return;
    int tx = 0, ty = 0, d = target_for_rect(dst, dpitch, bpp, dx, dy, w, h, 0, &tx, &ty);
    if (d < 0) return;
    Target *t = &g_targets[d];
    upload_to_target(d, tx, ty, w, h, t->addr + (uint32_t)ty * t->pitch + (uint32_t)tx * (uint32_t)t->bpp, t->pitch, t->fmt, filter);
    mark_written(t, tx, ty, tx + w, ty + h);
    t->mem_hash = display_hash(t);
}

void rt_gpu_transfer_end(uint32_t dst, uint32_t dpitch, int dx, int dy, int w, int h, int bpp) {
    if (!g_xfer_gpu) memory_written(dst, dpitch, dx, dy, w, h, bpp, SDL_GPU_FILTER_NEAREST);
}

/* the CPU or a video decoder: pictures, scaled smoothly into a scaled target */
void rt_gpu_memory_written(uint32_t dst, uint32_t dpitch, int dx, int dy, int w, int h, int bpp) {
    memory_written(dst, dpitch, dx, dy, w, h, bpp, SDL_GPU_FILTER_LINEAR);
}

void rt_gpu_sync_span(uint32_t addr, uint32_t size) {
    if (!g_dev || !size) return;
    int order[MAX_TARGETS], n = 0;
    for (int i = 0; i < g_ntargets; i++) {
        const Target *t = &g_targets[i];
        if (t->ux1 <= t->ux0 || t->uy1 <= t->uy0) continue;
        uint32_t lo = t->addr + (uint32_t)t->uy0 * t->pitch, hi = t->addr + (uint32_t)t->uy1 * t->pitch;
        if (addr + size <= lo || addr >= hi) continue;
        int k = n++;
        while (k > 0 && g_targets[order[k - 1]].seq > t->seq) { order[k] = order[k - 1]; k--; }
        order[k] = i;  /* oldest first: the most recent write ends up in memory */
    }
    for (int k = 0; k < n; k++) {
        const Target *t = &g_targets[order[k]];
        int y0 = t->uy0, y1 = t->uy1;
        if (addr > t->addr) y0 = imax(y0, (int)((addr - t->addr) / t->pitch));
        y1 = imin(y1, (int)((addr + size - t->addr + t->pitch - 1) / t->pitch));
        write_back(order[k], t->ux0, y0, t->ux1 - t->ux0, y1 - y0);
    }
}

/* the target showing the framebuffer at addr, and where in it */
static int display_target(uint32_t addr, uint32_t stride, uint32_t fmt, int *x, int *y) {
    int bpp = fmt == 3 ? 4 : 2, best = -1;
    uint32_t pitch = stride * (uint32_t)bpp;
    for (int i = 0; i < g_ntargets; i++) {
        int px, py;
        if (!locate(&g_targets[i], addr, pitch, bpp, &px, &py)) continue;
        if (px == 0 && py == 0) { *x = *y = 0; return i; }
        if (best < 0 || g_targets[i].seq > g_targets[best].seq) { best = i; *x = px; *y = py; }
    }
    return best;
}

/* post-processing at the internal resolution: ping-pong textures of the display area's size */
static int post_textures(int w, int h) {
    if (g_post[0] && g_post_w == w && g_post_h == h) return 1;
    for (int i = 0; i < 2; i++) {
        if (g_post[i]) SDL_ReleaseGPUTexture(g_dev, g_post[i]);
        g_post[i] = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, w, h, 1,
                                 SDL_GPU_SAMPLECOUNT_1);
    }
    g_post_w = w;
    g_post_h = h;
    return g_post[0] && g_post[1];
}

/* FXAA and sharpening (when on) of the display area at (x, y) of target t, at the internal
 * resolution: returns the texture holding the picture, its size (*tw x *th) and the area in it (r). */
static SDL_GPUTexture *post_chain(SDL_GPUCommandBuffer *cmd, int t, int x, int y, int *tw, int *th, float r[4]) {
    const Target *tg = &g_targets[t];
    int s = tg->s, pw = imin(DISP_W, tg->w - x) * s, ph = imin(DISP_H, tg->h - y) * s;
    SDL_GPUTexture *src = tg->tex;
    *tw = tg->w * s;
    *th = tg->h * s;
    r[0] = (float)(x * s); r[1] = (float)(y * s); r[2] = (float)(x * s + pw); r[3] = (float)(y * s + ph);
    int passes[2] = { rt_gpu_opt.fxaa ? P_FXAA : -1, rt_gpu_opt.sharpen > 0 ? P_CAS : -1 }, k = 0;
    for (int i = 0; i < 2; i++) {
        if (passes[i] < 0 || !post_textures(pw, ph)) continue;
        PostU u;
        memset(&u, 0, sizeof(u));
        memcpy(u.src, r, sizeof(u.src));
        u.mode[0] = (uint32_t)passes[i];
        u.p0[0] = rt_gpu_opt.sharpen;
        SDL_GPUViewport vp = { 0, 0, (float)pw, (float)ph, 0.0f, 1.0f };
        post_pass(cmd, g_post[k], SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_SAMPLECOUNT_1, SDL_GPU_LOADOP_DONT_CARE, &vp, NULL, src, *tw, *th,
                  &u, 1);
        src = g_post[k];
        *tw = pw; *th = ph;
        r[0] = r[1] = 0; r[2] = (float)pw; r[3] = (float)ph;
        k ^= 1;
    }
    return src;
}

/* --show-fps (F3): the frame rate shown in the window, twice a second, in the top left corner: a 3x5 pixel font
 * drawn on the CPU into a small texture, drawn by the present pass at 4 window pixels per font pixel. */
#define FPS_W 64
#define FPS_H 7
static SDL_GPUTexture *g_fps_tex;
static char g_fps_text[16];
static int g_fps_len;

static const uint16_t *font3x5(char ch) {
    static const uint16_t digits[10] = { 0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF };
    static const uint16_t dot = 0x0002, f = 0x79A4, p = 0x7BE4, s = 0x79CF, sp = 0;
    return ch >= '0' && ch <= '9' ? &digits[ch - '0'] : ch == '.' ? &dot : ch == 'F' ? &f : ch == 'P' ? &p : ch == 'S' ? &s : &sp;
}

static void fps_overlay(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *sc) {
    static uint64_t t0, f0;
    uint64_t now = SDL_GetTicksNS();
    if (!t0) { t0 = now; f0 = g_frame; }
    if (now - t0 >= 500000000ull || !g_fps_len) {
        double fps = (double)(g_frame - f0) * 1e9 / (double)(now - t0 ? now - t0 : 1);
        t0 = now; f0 = g_frame;
        char text[16];
        snprintf(text, sizeof(text), "%.0f FPS", fps);
        if (strcmp(text, g_fps_text) || !g_fps_tex) {
            strcpy(g_fps_text, text);
            g_fps_len = (int)strlen(text);
            if (!g_fps_tex) g_fps_tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, FPS_W, FPS_H, 1, SDL_GPU_SAMPLECOUNT_1);
            SDL_GPUTransferBufferCreateInfo ti = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, FPS_W * FPS_H * 4, 0 };
            SDL_GPUTransferBuffer *tb = g_fps_tex ? SDL_CreateGPUTransferBuffer(g_dev, &ti) : NULL;
            if (!tb) return;
            uint32_t *px = SDL_MapGPUTransferBuffer(g_dev, tb, false);
            if (!px) { SDL_ReleaseGPUTransferBuffer(g_dev, tb); return; }
            for (int i = 0; i < FPS_W * FPS_H; i++) px[i] = 0xC0000000u;  /* dark box */
            for (int c = 0; c < g_fps_len && 1 + c * 4 + 3 <= FPS_W; c++) {
                uint16_t g = *font3x5(g_fps_text[c]);
                for (int y = 0; y < 5; y++)
                    for (int x = 0; x < 3; x++)
                        if (g >> (14 - y * 3 - x) & 1) px[(1 + y) * FPS_W + 1 + c * 4 + x] = 0xFF60E0FFu;  /* yellow */
            }
            SDL_UnmapGPUTransferBuffer(g_dev, tb);
            SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
            SDL_GPUTextureTransferInfo src = { tb, 0, FPS_W, FPS_H };
            SDL_GPUTextureRegion r;
            memset(&r, 0, sizeof(r));
            r.texture = g_fps_tex; r.w = FPS_W; r.h = FPS_H; r.d = 1;
            SDL_UploadToGPUTexture(cp, &src, &r, false);
            SDL_EndGPUCopyPass(cp);
            SDL_ReleaseGPUTransferBuffer(g_dev, tb);
        }
    }
    if (!g_fps_tex) return;
    int w = 1 + g_fps_len * 4;
    PostU u;
    memset(&u, 0, sizeof(u));
    u.src[2] = (float)w; u.src[3] = (float)FPS_H;
    u.mode[0] = P_PRESENT;
    u.mode[1] = 1;
    u.mode[2] = (uint32_t)g_hdr_out;
    u.p0[0] = g_paper; u.p0[1] = g_peak; u.p0[2] = 0.55f;
    SDL_GPUViewport vp = { 8, 8, (float)w * 4, (float)FPS_H * 4, 0.0f, 1.0f };
    post_pass(cmd, sc, g_swfmt, SDL_GPU_SAMPLECOUNT_1, SDL_GPU_LOADOP_LOAD, &vp, NULL, g_fps_tex, FPS_W, FPS_H, &u, 0);
}

/* --show-input (F2): what the game reads, bottom left, in the same 4x pixel style as the frame rate: D-pad, the
 * analog stick's position, the four face buttons in their colours, L, R, Select and Start. Lit when held, grey when
 * not. It shows what the game read (bindings applied), so it also matches an input recording. Issue #31. */
#define IN_W 41
#define IN_H 11
static SDL_GPUTexture *g_in_tex;
static uint32_t g_in_key = 0xFFFFFFFFu;  /* buttons and stick last drawn */

static void in_rect(uint32_t *px, int x0, int y0, int w, int h, uint32_t c) {
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++) px[y * IN_W + x] = c;
}

static void in_glyph(uint32_t *px, int x0, int y0, uint16_t bits, int rows, uint32_t c) {  /* 3 columns, rows rows */
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < 3; x++)
            if (bits >> ((rows - 1 - y) * 3 + 2 - x) & 1) px[(y0 + y) * IN_W + x0 + x] = c;
}

static void input_overlay(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *sc, Uint32 sh) {
    uint8_t lx, ly;
    uint32_t b = rt_host_input_shown(&lx, &ly);
    uint32_t key = (b & 0xFFFFu) | (uint32_t)(lx >> 4) << 16 | (uint32_t)(ly >> 4) << 20;
    if (key != g_in_key || !g_in_tex) {
        if (!g_in_tex) g_in_tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, IN_W, IN_H, 1, SDL_GPU_SAMPLECOUNT_1);
        SDL_GPUTransferBufferCreateInfo ti = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, IN_W * IN_H * 4, 0 };
        SDL_GPUTransferBuffer *tb = g_in_tex ? SDL_CreateGPUTransferBuffer(g_dev, &ti) : NULL;
        if (!tb) return;
        uint32_t *px = SDL_MapGPUTransferBuffer(g_dev, tb, false);
        if (!px) { SDL_ReleaseGPUTransferBuffer(g_dev, tb); return; }
        g_in_key = key;
        const uint32_t bg = 0xC0000000u, off = 0xFF505050u, on = 0xFFFFFFFFu;  /* ABGR */
#define LIT(bit, c) ((b & (bit)) ? (c) : off)
        for (int i = 0; i < IN_W * IN_H; i++) px[i] = bg;
        /* D-pad: a cross of 3x3 squares */
        in_rect(px, 4, 1, 3, 3, LIT(PSP_UP, on));
        in_rect(px, 4, 7, 3, 3, LIT(PSP_DOWN, on));
        in_rect(px, 1, 4, 3, 3, LIT(PSP_LEFT, on));
        in_rect(px, 7, 4, 3, 3, LIT(PSP_RIGHT, on));
        in_rect(px, 4, 4, 3, 3, off);
        /* stick: a 9x9 frame with a 3x3 dot where the stick is */
        in_rect(px, 12, 1, 9, 1, off); in_rect(px, 12, 9, 9, 1, off);
        in_rect(px, 12, 1, 1, 9, off); in_rect(px, 20, 1, 1, 9, off);
        int centred = lx > 96 && lx < 160 && ly > 96 && ly < 160;
        in_rect(px, 13 + lx * 4 / 255, 2 + ly * 4 / 255, 3, 3, centred ? off : on);
        /* face buttons in a diamond: triangle (green), square (pink), circle (red), cross (blue) */
        in_glyph(px, 26, 1, 0x0AF, 3, LIT(PSP_TRIANGLE, 0xFF80E040u));  /* .#. #.# ### */
        in_glyph(px, 23, 4, 0x1EF, 3, LIT(PSP_SQUARE, 0xFFC080FFu));    /* ### #.# ### */
        in_glyph(px, 29, 4, 0x0AA, 3, LIT(PSP_CIRCLE, 0xFF4040FFu));    /* .#. #.# .#. */
        in_glyph(px, 26, 7, 0x155, 3, LIT(PSP_CROSS, 0xFFFFA040u));     /* #.# .#. #.# */
        /* L and R, Select and Start (3x5 letters) */
        in_glyph(px, 34, 0, 0x4927, 5, LIT(PSP_LTRIGGER, on));          /* L */
        in_glyph(px, 38, 0, 0x6BAD, 5, LIT(PSP_RTRIGGER, on));          /* R */
        in_glyph(px, 34, 6, 0x79CF, 5, LIT(PSP_SELECT, on));            /* S (Select) */
        in_glyph(px, 38, 6, 0x7492, 5, LIT(PSP_START, on));             /* T (sTart) */
#undef LIT
        SDL_UnmapGPUTransferBuffer(g_dev, tb);
        SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo src = { tb, 0, IN_W, IN_H };
        SDL_GPUTextureRegion r;
        memset(&r, 0, sizeof(r));
        r.texture = g_in_tex; r.w = IN_W; r.h = IN_H; r.d = 1;
        SDL_UploadToGPUTexture(cp, &src, &r, false);
        SDL_EndGPUCopyPass(cp);
        SDL_ReleaseGPUTransferBuffer(g_dev, tb);
    }
    if (!g_in_tex) return;
    PostU u;
    memset(&u, 0, sizeof(u));
    u.src[2] = (float)IN_W; u.src[3] = (float)IN_H;
    u.mode[0] = P_PRESENT;
    u.mode[1] = 1;
    u.mode[2] = (uint32_t)g_hdr_out;
    u.p0[0] = g_paper; u.p0[1] = g_peak; u.p0[2] = 0.55f;
    SDL_GPUViewport vp = { 8, (float)sh - 8 - IN_H * 4, (float)IN_W * 4, (float)IN_H * 4, 0.0f, 1.0f };
    post_pass(cmd, sc, g_swfmt, SDL_GPU_SAMPLECOUNT_1, SDL_GPU_LOADOP_LOAD, &vp, NULL, g_in_tex, IN_W, IN_H, &u, 0);
}

/* The displayed framebuffer into the window: FXAA and sharpening at the internal resolution
 * (when on), then scaled into the window, letterboxed, as SDR or HDR. */
static SDL_GPUTexture *acquire_window(SDL_GPUCommandBuffer *cmd, Uint32 *sw, Uint32 *sh) {
    SDL_GPUTexture *sc = NULL;
    uint64_t t0 = SDL_GetTicksNS();
    int ok = SDL_WaitAndAcquireGPUSwapchainTexture(cmd, g_win, &sc, sw, sh);
    uint64_t dt = SDL_GetTicksNS() - t0;
    g_st.acquire_ns += dt;
    if (dt > g_st.acquire_max) g_st.acquire_max = dt;
    if (dt > 4000000) g_st.acquire_slow++;
    return ok ? sc : NULL;
}

static void clear_window(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *sc) {
    SDL_GPUColorTargetInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.texture = sc;
    ci.load_op = SDL_GPU_LOADOP_CLEAR;
    ci.store_op = SDL_GPU_STOREOP_STORE;
    ci.clear_color.a = 1.0f;
    SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &ci, 1, NULL));
}

/* the area r of src (tw x th texels) into the swapchain texture sc, letterboxed, then the overlays */
static void picture_to_window(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *sc, Uint32 sw, Uint32 sh, SDL_GPUTexture *src, int tw, int th,
                              const float r[4]) {
    float pw = r[2] - r[0], ph = r[3] - r[1];
    PostU u;
    /* letterbox the 480x272 picture into the window (stretched to --aspect) */
    float lw = DISP_W / rt_gpu_aspect_squeeze();
    float f = (float)sw / lw < (float)sh / DISP_H ? (float)sw / lw : (float)sh / DISP_H;
    float dw = floorf(lw * f), dh = floorf(DISP_H * f);
    SDL_GPUViewport vp = { floorf((sw - dw) / 2), floorf((sh - dh) / 2), dw, dh, 0.0f, 1.0f };
    memset(&u, 0, sizeof(u));
    memcpy(u.src, r, sizeof(u.src));
    u.mode[0] = P_PRESENT;
    float ratio = pw / dw > ph / dh ? pw / dw : ph / dh;  /* source texels per window pixel */
    u.mode[1] = ratio > 1.01f && !rt_gpu_opt.nearest ? (uint32_t)ceilf(ratio) : 1u;
    u.mode[2] = (uint32_t)g_hdr_out;
    u.p0[0] = g_paper; u.p0[1] = g_peak; u.p0[2] = 0.55f;
    u.p1[0] = pw / dw; u.p1[1] = ph / dh;
    u.mode[3] = rt_gpu_opt.crt ? 1u : 0u;
    post_pass(cmd, sc, g_swfmt, SDL_GPU_SAMPLECOUNT_1, SDL_GPU_LOADOP_CLEAR, &vp, NULL, src, tw, th, &u, !rt_gpu_opt.nearest);
    if (rt_gpu_opt.show_fps) fps_overlay(cmd, sc);
    if (rt_gpu_opt.show_input) input_overlay(cmd, sc, sh);
}

static void draw_to_window(SDL_GPUCommandBuffer *cmd, int t, int x, int y) {
    Uint32 sw = 0, sh = 0;
    SDL_GPUTexture *sc = acquire_window(cmd, &sw, &sh);
    if (!sc) return;
    if (t < 0) { clear_window(cmd, sc); return; }
    int tw, th;
    float r[4];
    SDL_GPUTexture *src = post_chain(cmd, t, x, y, &tw, &th, r);
    picture_to_window(cmd, sc, sw, sh, src, tw, th, r);
}

/* --- GOW_VK_GE_THREAD: hand-off of the finished picture from the worker to the game thread ------ */
/* The worker copies the shown area (after FXAA and sharpening) into one of two textures. The game
 * thread, which owns the window, draws the newest one into the swapchain. The worker only ever
 * writes the texture that is not the newest, and it writes the next one only after the game thread
 * has submitted its window pass (that present job is queued after the submit), so the GPU, which
 * runs submissions in order, never sees a texture overwritten before it was shown. */
static __thread int t_worker;        /* this thread is the display-list worker */
static uint64_t g_worker_ge_frame_us, g_worker_gpu_frame_us;
static SDL_GPUTexture *g_hand[2];
static int g_hand_w[2], g_hand_h[2], g_hand_ok[2];
static int g_hand_last = -1;         /* worker: the slot written last */
static int g_hand_pub = -1;          /* the slot the game thread may show (written under g_qm) */

static void handoff_frame(SDL_GPUCommandBuffer *cmd, int t, int x, int y) {
    const int slot = g_hand_last == 0 ? 1 : 0;
    g_hand_ok[slot] = 0;
    g_hand_last = slot;
    if (t < 0) return;
    int tw, th;
    float r[4];
    SDL_GPUTexture *src = post_chain(cmd, t, x, y, &tw, &th, r);
    const int pw = (int)(r[2] - r[0]), ph = (int)(r[3] - r[1]);
    if (pw <= 0 || ph <= 0) return;
    if (!g_hand[slot] || g_hand_w[slot] != pw || g_hand_h[slot] != ph) {
        if (g_hand[slot]) SDL_ReleaseGPUTexture(g_dev, g_hand[slot]);  /* SDL keeps it until the GPU is done */
        g_hand[slot] = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, pw, ph, 1, SDL_GPU_SAMPLECOUNT_1);
        g_hand_w[slot] = pw;
        g_hand_h[slot] = ph;
        if (!g_hand[slot]) return;
    }
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureLocation from, to;
    memset(&from, 0, sizeof(from));
    memset(&to, 0, sizeof(to));
    from.texture = src;
    from.x = (Uint32)r[0];
    from.y = (Uint32)r[1];
    to.texture = g_hand[slot];
    SDL_CopyGPUTextureToTexture(cp, &from, &to, (Uint32)pw, (Uint32)ph, 1, false);
    SDL_EndGPUCopyPass(cp);
    g_hand_ok[slot] = 1;
}

/* RT_GPU_DUMP=N: after frame N, writes every target's drawn area (gpu) and the same area of PSP
 * memory (mem, filled by the software renderer in "both" mode) as PPM files, for debugging. */
static void write_ppm(const char *path, const uint32_t *px, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) { uint8_t c[3] = { (uint8_t)px[i], (uint8_t)(px[i] >> 8), (uint8_t)(px[i] >> 16) }; fwrite(c, 1, 3, f); }
    fclose(f);
}

static void debug_dump(void) {
    static long when = -2;
    if (when == -2) { const char *e = getenv("RT_GPU_DUMP"); when = e ? atol(e) : -1; }
    if (when < 0 || (long)g_frame != when) return;
    for (int i = 0; i < g_ntargets; i++) {
        const Target *t = &g_targets[i];
        int w = t->ux1 - t->ux0, h = t->uy1 - t->uy0;
        if (w <= 0 || h <= 0) continue;
        uint32_t *g = malloc((size_t)w * h * 4), *m = malloc((size_t)w * h * 4);
        if (download(i, t->ux0, t->uy0, w, h, g, DL_POINT)) {
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    m[(size_t)y * w + x] = pixel_in(rt_ptr(t->addr + (uint32_t)(t->uy0 + y) * t->pitch + (uint32_t)(t->ux0 + x) * t->bpp), t->fmt);
            char path[256];
            snprintf(path, sizeof(path), "gpudump_%08X_%d_gpu.ppm", t->addr, t->fmt);
            write_ppm(path, g, w, h);
            snprintf(path, sizeof(path), "gpudump_%08X_%d_mem.ppm", t->addr, t->fmt);
            write_ppm(path, m, w, h);
            printf("[gpu-dump] frame %llu target %08X fmt %d area %d,%d %dx%d\n", (unsigned long long)g_frame, t->addr, t->fmt, t->ux0, t->uy0, w, h);
        }
        free(g);
        free(m);
    }
}

static void present_impl(uint32_t addr, uint32_t stride, uint32_t fmt) {
    if (!g_dev) return;
    if (!g_st.frames) {
        const char *path = getenv("GOW_M3_GPU_CSV");
        if (path && (g_probe = fopen(path, "w")))
            fputs("frame,upload_ms,encode_ms,window_ms,acquire_ms,submit_ms,fence_ms,passes,snapshots,resolves,vertices,smoke_total,shadow_total,blur_total,glow_total\n", g_probe);
    }
    int t = -1, x = 0, y = 0;
    if (addr && stride) {
        int known = 0;
        for (int i = 0; i < g_ndisp && !known; i++) known = g_disp[i] == addr;
        if (!known && g_ndisp < (int)(sizeof(g_disp) / sizeof(g_disp[0]))) g_disp[g_ndisp++] = addr;
        t = display_target(addr, stride, fmt, &x, &y);
        if (t < 0) {
            /* never drawn on the GPU: shows what the CPU put in memory */
            int bpp = fmt == 3 ? 4 : 2;
            t = new_target(addr, stride * (uint32_t)bpp, bpp, (int)fmt);
        } else if (g_targets[t].drawn_frame != g_frame) {
            /* nothing drawn on the GPU this frame: if the CPU changed the memory (e.g. a video), show that */
            Target *tg = &g_targets[t];
            uint64_t h = display_hash(tg);
            if (h != tg->mem_hash) {
                tg->mem_hash = h;
                upload_to_target(t, 0, 0, imin(DISP_W, tg->w), imin(DISP_H, tg->h), tg->addr, tg->pitch, tg->fmt, SDL_GPU_FILTER_LINEAR);
                tg->version++;
            }
        }
        if (t >= 0 && g_targets[t].s != g_scale) g_targets[t].want_s = g_scale;  /* shown: the full scale, from the next frame */
    }
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) return;
    const uint64_t begin = g_probe ? SDL_GetTicksNS() : 0;
    upload_frame(cmd);
    const uint64_t uploaded = g_probe ? SDL_GetTicksNS() : 0;
    render_frame(cmd);
    const uint64_t encoded = g_probe ? SDL_GetTicksNS() : 0;
    const uint64_t old_acquire = g_st.acquire_ns;
    if (g_win) {
        if (t_worker) handoff_frame(cmd, t, x, y);  /* the game thread draws it into the window */
        else draw_to_window(cmd, t, x, y);
    }
    const uint64_t window = g_probe ? SDL_GetTicksNS() : 0;
    uint64_t submit_done = 0;
    static int sync = -1;
    if (sync < 0) sync = getenv("RT_GPU_SYNC") != NULL;
    if (sync) {
        /* RT_GPU_SYNC: wait for each frame, measuring how long the GPU takes after submission */
        uint64_t t0 = SDL_GetTicksNS();
        submit_and_wait_timed(cmd, g_probe ? &submit_done : NULL);
        uint64_t dt = SDL_GetTicksNS() - t0;
        g_st.gpu_wait_ns += dt;
        if (t_worker) g_worker_gpu_frame_us += dt / 1000;
        else rt_perf_us[RT_PERF_GPU] += dt / 1000;
        if (dt > g_st.gpu_wait_max) g_st.gpu_wait_max = dt;
    } else {
        submit(cmd);
    }
    if (g_probe) {
        static uint64_t old_passes, old_snapshots, old_resolves, old_verts;
        const uint64_t end = SDL_GetTicksNS();
        if (!submit_done) submit_done = end;
        fprintf(g_probe, "%llu,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                (unsigned long long)(g_st.frames + 1), (uploaded - begin) / 1e6, (encoded - uploaded) / 1e6,
                (window - encoded) / 1e6, (g_st.acquire_ns - old_acquire) / 1e6,
                (submit_done - window) / 1e6, (end - submit_done) / 1e6,
                (unsigned long long)(g_st.passes - old_passes), (unsigned long long)(g_st.snapshots - old_snapshots),
                (unsigned long long)(g_st.resolves - old_resolves), (unsigned long long)(g_st.verts - old_verts),
                (unsigned long long)ge_smoke_quads_removed, (unsigned long long)ge_shadow_draws_removed,
                (unsigned long long)g_blur_draws_removed, (unsigned long long)g_glow_draws_removed);
        old_passes = g_st.passes; old_snapshots = g_st.snapshots; old_resolves = g_st.resolves; old_verts = g_st.verts;
    }
    reset_recorded();
    for (int i = 0; i < g_nrelease; i++) SDL_ReleaseGPUTexture(g_dev, g_release[i]);  /* submitted: SDL keeps them until done */
    g_nrelease = 0;
    debug_dump();
    for (int i = 0; i < g_nsnaps; i++) g_snaps[i].busy = 0;
    g_frame++;
    g_st.frames++;
    for (int i = 0; i < g_ntargets; i++) if (g_targets[i].want_s) rescale_target(i);
    evict_textures();
    evict_pool();
}

static int read_target_impl(uint32_t addr, uint32_t stride, uint32_t fmt, uint8_t *rgba) {
    if (!g_dev) return 0;
    int x = 0, y = 0, t = display_target(addr, stride, fmt, &x, &y);
    if (t < 0) return 0;
    const Target *tg = &g_targets[t];
    int w = imin(DISP_W, tg->w - x), h = imin(DISP_H, tg->h - y);
    grow((void **)&g_dl, &g_dlcap, (size_t)DISP_W * DISP_H, sizeof(uint32_t));
    if (!download(t, x, y, w, h, g_dl, DL_BOX)) return 0;
    memset(rgba, 0, (size_t)DISP_W * DISP_H * 4);
    for (int j = 0; j < h; j++) memcpy(rgba + (size_t)j * DISP_W * 4, g_dl + (size_t)j * w, (size_t)w * 4);
    return 1;
}

static uint8_t *read_target_full_impl(uint32_t addr, uint32_t stride, uint32_t fmt, int *w, int *h) {
    if (!g_dev) return NULL;
    int x = 0, y = 0, t = display_target(addr, stride, fmt, &x, &y);
    if (t < 0) return NULL;
    const Target *tg = &g_targets[t];
    int lw = imin(DISP_W, tg->w - x), lh = imin(DISP_H, tg->h - y);
    uint8_t *out = malloc((size_t)lw * lh * tg->s * tg->s * 4);
    if (!out) return NULL;
    /* as the window shows it: with FXAA and sharpening, when they are on */
    submit_pending();
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    int tw, th;
    float r[4];
    SDL_GPUTexture *src = cmd ? post_chain(cmd, t, x, y, &tw, &th, r) : NULL;
    if (!src || !download_tex(cmd, src, (int)r[0], (int)r[1], lw * tg->s, lh * tg->s, (uint32_t *)out)) { free(out); return NULL; }
    *w = lw * tg->s;
    *h = lh * tg->s;
    return out;
}

static void report_impl(void) {
    if (!g_dev) return;
    printf("[gpu] %llu frames: %llu draws (%llu merged into the one before), %llu vertices, %llu render passes, %llu texture uploads (%.1f MB), "
           "%llu pipelines\n",
           (unsigned long long)g_st.frames, (unsigned long long)g_st.draws, (unsigned long long)g_st.merged, (unsigned long long)g_st.verts,
           (unsigned long long)g_st.passes, (unsigned long long)g_st.uploads, g_st.upload_bytes / 1048576.0,
           (unsigned long long)g_st.pipelines);
    printf("[gpu] %llu render targets, %llu render-to-texture snapshots, %llu uploads into targets, %llu GPU copies, "
           "%llu readbacks, %llu mid-frame submits, %llu stencil-to-alpha copies, %llu fills across formats\n",
           (unsigned long long)g_st.targets, (unsigned long long)g_st.snapshots, (unsigned long long)g_st.target_uploads,
           (unsigned long long)g_st.gpu_copies, (unsigned long long)g_st.readbacks, (unsigned long long)g_st.submits,
           (unsigned long long)g_st.resolves, (unsigned long long)g_st.fills);
    if (g_scale > 1 || g_samples > 1) {
        uint64_t tb = 0;
        for (int i = 0; i < g_ntargets; i++) {
            const Target *t = &g_targets[i];
            int per_px = 4 + 4 * g_samples + (g_samples > 1 ? 4 * g_samples : 0);  /* colour, depth-stencil, multisampled colour */
            tb += (uint64_t)t->w * t->s * t->h * t->s * per_px;
        }
        printf("[gpu] %dx: %llu scaled copies (blits), %llu MSAA resolves, %llu unresolves; render targets %.0f MB, pooled textures %.0f MB\n",
               g_scale, (unsigned long long)g_st.blits, (unsigned long long)g_st.msaa_resolves, (unsigned long long)g_st.unresolves,
               tb / 1048576.0, g_st.snap_bytes / 1048576.0);
    }
    if (g_st.upscaled)
        printf("[gpu] texture upscaling %dx (xBRZ): %llu textures, %.1f ms each on average\n", rt_gpu_opt.tex_upscale,
               (unsigned long long)g_st.upscaled, g_st.upscale_ns / 1e6 / (double)g_st.upscaled);
    if (g_dumped || g_pack)
        printf("[gpu] texture pack: %llu pictures dumped, %llu replacements loaded, %llu textures replaced\n", (unsigned long long)g_st.dumped,
               (unsigned long long)g_st.pack_loads, (unsigned long long)g_st.replaced);
    if (g_st.gpu_wait_ns)
        printf("[gpu] waiting for the GPU after each frame: %.2f ms on average, %.2f ms at most\n",
               g_st.gpu_wait_ns / 1e6 / (double)(g_st.frames ? g_st.frames : 1), g_st.gpu_wait_max / 1e6);
    if (g_win)
        printf("[gpu] swapchain acquire: %.2f ms on average, %.2f ms at most, %llu frames over 4 ms\n",
               g_st.acquire_ns / 1e6 / (double)(g_st.frames ? g_st.frames : 1), g_st.acquire_max / 1e6,
               (unsigned long long)g_st.acquire_slow);
    if (g_direct_verts > 0)
        printf("[gpu] direct vertices: %llu decoded into the upload buffer, %llu submits overflowed it (buffer %llu vertices)\n",
               (unsigned long long)g_hwv_direct_total, (unsigned long long)g_hwv_spills, (unsigned long long)g_hwv_cap);
    if (g_subtle) printf("[gpu] subtle glow composites=%llu\n", glow_composites);
    if (g_sparse_stencil)
        printf("[gpu] sparse stencil resolves=%llu quads avoided=%llu\n", g_sparse_resolves, g_quads_saved);
    if (g_idx16)
        printf("[gpu] index upload bytes avoided=%llu wide fallbacks=%llu\n", g_i16_bytes, g_i16_fallback);
    if (g_fold || g_discard)
        printf("[gpu] clear starts=%llu folded=%llu depth discards=%llu stencil discards=%llu\n",
               g_clear_candidates, g_folded, g_depth_discards, g_stencil_discards);
    if (g_copy_probe)
        printf("[gpu] geometry upload bytes=%llu aligned single-write=%llu split vertex=%llu\n",
               g_copy_bytes, g_aligned_bytes, g_split_bytes);
    if (g_state_filter > 0)
        printf("[gpu] state filter: %llu fragment uniform pushes and %llu scissor, blend or stencil calls skipped\n",
               (unsigned long long)g_sf_skipped_uniforms, (unsigned long long)g_sf_skipped_state);
    if (getenv("RT_GPU_TRACE_RTT"))
        for (int i = 0; i < g_ntargets; i++) {
            const Target *t = &g_targets[i];
            printf("[gpu]   target %08X pitch %u fmt %d %dx%d (x%d) drawn x %d..%d y %d..%d\n", t->addr, t->pitch, t->fmt, t->w, t->h, t->s,
                   t->ux0, t->ux1, t->uy0, t->uy1);
        }
}

static void shutdown_impl(void) {
    if (g_probe) { fclose(g_probe); g_probe = NULL; }
    if (!g_dev) return;
    SDL_WaitForGPUIdle(g_dev);
    for (int i = 0; i < 2; i++) if (g_hand[i]) { SDL_ReleaseGPUTexture(g_dev, g_hand[i]); g_hand[i] = NULL; }
    printf("[gpu] effect reductions: %llu particle quads, %llu shadow draws, %llu blur draws, %llu glow draws\n",
           (unsigned long long)ge_smoke_quads_removed, (unsigned long long)ge_shadow_draws_removed,
           (unsigned long long)g_blur_draws_removed, (unsigned long long)g_glow_draws_removed);
    for (size_t i = 0; i < TEX_SLOTS; i++) if (g_tex[i].key && !g_tex[i].replaced) SDL_ReleaseGPUTexture(g_dev, g_tex[i].tex);
    for (size_t i = 0; g_pack && i < PACK_SLOTS; i++) if (g_pack[i].tex) SDL_ReleaseGPUTexture(g_dev, g_pack[i].tex);
    free(g_pack);
    free(g_dumped);
    g_pack = NULL;
    g_dumped = NULL;
    for (int i = 0; i < g_ntargets; i++) {
        SDL_ReleaseGPUTexture(g_dev, g_targets[i].tex);
        SDL_ReleaseGPUTexture(g_dev, g_targets[i].ds);
        if (g_targets[i].ms) SDL_ReleaseGPUTexture(g_dev, g_targets[i].ms);
    }
    for (int i = 0; i < g_nsnaps; i++) SDL_ReleaseGPUTexture(g_dev, g_snaps[i].tex);
    for (int i = 0; i < g_nrelease; i++) SDL_ReleaseGPUTexture(g_dev, g_release[i]);
    for (int i = 0; i < g_npipes; i++) if (g_pipes[i].p) SDL_ReleaseGPUGraphicsPipeline(g_dev, g_pipes[i].p);
    for (int i = 0; i < g_nppipes; i++) if (g_ppipes[i].p) SDL_ReleaseGPUGraphicsPipeline(g_dev, g_ppipes[i].p);
    printf("[gpu] %d samplers%s%s\n", g_nsamps, g_samp_overflow ? " (cache full: some draws used a plain sampler)" : "",
           g_aniso_failed ? "; anisotropic filtering was refused by the driver and turned off" : "");
    for (int i = 0; i < g_nsamps; i++) SDL_ReleaseGPUSampler(g_dev, g_samps[i].s);
    g_nsamps = g_nsnaps = g_ntargets = g_nrelease = g_npipes = g_nppipes = 0;
    if (g_rb) SDL_ReleaseGPUTexture(g_dev, g_rb);
    for (int i = 0; i < 2; i++) if (g_post[i]) SDL_ReleaseGPUTexture(g_dev, g_post[i]);
    release_glow();
    SDL_ReleaseGPUSampler(g_dev, g_point);
    SDL_ReleaseGPUSampler(g_dev, g_linear);
    SDL_ReleaseGPUTexture(g_dev, g_white);
    if (g_vbuf) SDL_ReleaseGPUBuffer(g_dev, g_vbuf);
    if (g_hw_vbuf) SDL_ReleaseGPUBuffer(g_dev, g_hw_vbuf);
    if (g_hw_ibuf) SDL_ReleaseGPUBuffer(g_dev, g_hw_ibuf);
    if (g_hw_pbuf) SDL_ReleaseGPUBuffer(g_dev, g_hw_pbuf);
    if (g_hw_vs) SDL_ReleaseGPUShader(g_dev, g_hw_vs);
    printf("[gpu] state reuse hits: %llu\n", (unsigned long long)g_state_hits);
    printf("[gpu] primitive submissions avoided: %llu\n", (unsigned long long)ge_hw_joined);
    printf("[gpu] parameter reuse hits: %llu verify=%d\n", (unsigned long long)g_param_hits, g_verify_params);
    if (g_direct_fs) {
        SDL_ReleaseGPUShader(g_dev, g_direct_fs);
        printf("[gpu] direct target samples: %llu draws; fallback draws: %llu same-target, %llu bounds, %llu filtered repeat\n",
               (unsigned long long)g_direct_draws, (unsigned long long)g_direct_self,
               (unsigned long long)g_direct_bounds, (unsigned long long)g_direct_repeat);
    }
    if (g_hwdraws) printf("[gpu] GPU vertex path: %llu draws, %llu source vertices, %llu indices, %llu parameter blocks\n",
                         (unsigned long long)g_hwdraws, (unsigned long long)g_hwvertices,
                         (unsigned long long)g_hwindex_count, (unsigned long long)g_hwblocks);
    free(g_hwverts); free(g_hwindices); free(g_hwparams);
    if (g_hwv_map) { SDL_UnmapGPUTransferBuffer(g_dev, g_hwv_tbuf); g_hwv_map = NULL; }
    if (g_hwv_tbuf) SDL_ReleaseGPUTransferBuffer(g_dev, g_hwv_tbuf);
    g_hwv_tbuf = NULL; g_hwv_cap = 0;
    if (g_tbuf) SDL_ReleaseGPUTransferBuffer(g_dev, g_tbuf);
    SDL_ReleaseGPUShader(g_dev, g_vs);
    SDL_ReleaseGPUShader(g_dev, g_fs);
    SDL_ReleaseGPUShader(g_dev, g_post_vs);
    SDL_ReleaseGPUShader(g_dev, g_post_fs);
    if (g_win) SDL_ReleaseWindowFromGPUDevice(g_dev, g_win);
    SDL_DestroyGPUDevice(g_dev);
    g_dev = NULL;
}


/* --- GOW_VK_GE_THREAD=1: display lists on a thread of their own ------------------------------- */
/* As the GLES renderer's BIFROST_GE_THREAD: sceGeListEnQueue queues the list and returns, a worker
 * thread interprets it and records the GPU work, and sceGeListSync waits for that list, so the game
 * thread runs its next frame's logic while the worker draws this one. At a flip the worker uploads,
 * encodes and submits the frame and hands the picture over; the game thread keeps the window (SDL
 * acquires the swapchain on the thread that made the window) and shows the newest finished picture.
 * At most one present is outstanding, so the window shows each frame one frame later. Anything else
 * that reaches the GPU from the game thread (screenshots, frame captures, the report, shutdown, the
 * video decoder's writes) first waits until the worker has done everything queued. */
enum { JOB_LIST, JOB_PRESENT, JOB_MEMCHANGED, JOB_EXIT };
typedef struct { int kind, skip; uint32_t a, b, c, id; } GeJob;
#define GEQ 4096u
static GeJob g_q[GEQ];
static unsigned g_qhead, g_qtail;
static unsigned long long g_pres_sub, g_pres_done, g_waits, g_wait_ns, g_lwaits, g_lwait_ns, g_lpeeks;
static uint64_t g_worker_list_ns, g_worker_present_ns;
static uint32_t g_list_done;  /* the id of the last list the worker finished */
static uint32_t g_list_max;   /* the newest id queued or run (game thread) */
static pthread_mutex_t g_qm = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_completed_ge_us, g_completed_gpu_us, g_completed_prims, g_completed_verts;
static pthread_cond_t g_qc = PTHREAD_COND_INITIALIZER, g_qd = PTHREAD_COND_INITIALIZER;
static pthread_t g_worker;
static int g_threaded = -1;

static void *ge_worker(void *u) {
    (void)u;
    t_worker = 1;
    for (;;) {
        pthread_mutex_lock(&g_qm);
        while (g_qhead == g_qtail) pthread_cond_wait(&g_qc, &g_qm);
        GeJob j = g_q[g_qhead % GEQ];
        pthread_mutex_unlock(&g_qm);
        const uint64_t t0 = SDL_GetTicksNS();
        switch (j.kind) {
        case JOB_LIST:
            rt_ge_skip_draw = j.skip;
            rt_ge_run(j.a, j.b);
            g_worker_list_ns += SDL_GetTicksNS() - t0;
            break;
        case JOB_PRESENT:
            present_impl(j.a, j.b, j.c);
            g_worker_present_ns += SDL_GetTicksNS() - t0;
            break;
        case JOB_MEMCHANGED: ge_memory_changed(); break;
        default: break;
        }
        pthread_mutex_lock(&g_qm);
        g_qhead++;
        g_completed_ge_us += g_worker_ge_frame_us;
        g_completed_gpu_us += g_worker_gpu_frame_us;
        g_worker_ge_frame_us = g_worker_gpu_frame_us = 0;
        g_completed_prims = ge_stats.prims;
        g_completed_verts = ge_stats.verts_xformed;
        if (j.kind == JOB_LIST) g_list_done = j.id;
        if (j.kind == JOB_PRESENT) { g_pres_done++; g_hand_pub = g_hand_last; }
        pthread_cond_broadcast(&g_qd);
        pthread_mutex_unlock(&g_qm);
        if (j.kind == JOB_EXIT) break;
    }
    return NULL;
}

int rt_gpu_ge_threaded(void) {
    if (g_threaded < 0) {
        const char *e = getenv("GOW_VK_GE_THREAD");
        g_threaded = g_dev && e && !strcmp(e, "1");
        if (g_threaded) {
            if (pthread_create(&g_worker, NULL, ge_worker, NULL) != 0) {
                fprintf(stderr, "[gpu] could not start the display-list thread; lists run on the game thread\n");
                g_threaded = 0;
            } else {
                puts("[gpu] display lists run on a thread of their own");
            }
        }
    }
    return g_threaded > 0;
}

static void ge_push(GeJob j) {
    pthread_mutex_lock(&g_qm);
    while (g_qtail - g_qhead >= GEQ) pthread_cond_wait(&g_qd, &g_qm);
    g_q[g_qtail % GEQ] = j;
    g_qtail++;
    if (j.kind == JOB_PRESENT) g_pres_sub++;
    pthread_cond_signal(&g_qc);
    pthread_mutex_unlock(&g_qm);
}

/* waits until the worker has done all but `left` presents (left < 0: everything queued) */
static void ge_wait(long long left) {
    if (g_threaded <= 0 || t_worker) return;
    const uint64_t t0 = SDL_GetTicksNS();
    int waited = 0;
    pthread_mutex_lock(&g_qm);
    if (left < 0) while (g_qhead != g_qtail) { pthread_cond_wait(&g_qd, &g_qm); waited = 1; }
    else while (g_pres_done + (unsigned long long)left < g_pres_sub) { pthread_cond_wait(&g_qd, &g_qm); waited = 1; }
    pthread_mutex_unlock(&g_qm);
    if (waited) { g_waits++; g_wait_ns += SDL_GetTicksNS() - t0; }
}

void rt_gpu_ge_wait_idle(void) { ge_wait(-1); }

void rt_gpu_ge_submit_list(uint32_t list, uint32_t stall, int skip, uint32_t id) {
    g_list_max = id;
    ge_push((GeJob){ .kind = JOB_LIST, .a = list, .b = stall, .skip = skip, .id = id });
}

/* a list the game thread ran itself (during a movie), after everything queued: it counts as done */
void rt_gpu_ge_list_ran(uint32_t id) {
    if (g_threaded <= 0) return;
    g_list_max = id;
    pthread_mutex_lock(&g_qm);
    g_list_done = id;
    g_completed_prims = ge_stats.prims;
    g_completed_verts = ge_stats.verts_xformed;
    pthread_mutex_unlock(&g_qm);
}

void rt_gpu_ge_note_list_time(uint64_t us) {
    if (t_worker) g_worker_ge_frame_us += us;
    else rt_perf_us[RT_PERF_GE] += us;
}

int rt_gpu_ge_frame_stats(uint64_t *ge_us, uint64_t *gpu_us, uint64_t *prims, uint64_t *verts) {
    if (g_threaded <= 0) return 0;
    pthread_mutex_lock(&g_qm);
    *ge_us += g_completed_ge_us;
    *gpu_us += g_completed_gpu_us;
    *prims = g_completed_prims;
    *verts = g_completed_verts;
    g_completed_ge_us = g_completed_gpu_us = 0;
    pthread_mutex_unlock(&g_qm);
    return 1;
}

/* sceGeListSync: 0 when list `id` is done; mode 1 only asks (2: still drawing), mode 0 waits */
int rt_gpu_ge_list_sync(uint32_t id, uint32_t mode) {
    if (g_threaded <= 0 || (int32_t)(id - g_list_max) > 0) return 0;  /* an id never queued: nothing to wait for */
    pthread_mutex_lock(&g_qm);
    int done = (int32_t)(g_list_done - id) >= 0;
    pthread_mutex_unlock(&g_qm);
    if (done) return 0;
    if (mode == 1) { g_lpeeks++; return 2; }
    const uint64_t t0 = SDL_GetTicksNS();
    pthread_mutex_lock(&g_qm);
    while ((int32_t)(g_list_done - id) < 0) pthread_cond_wait(&g_qd, &g_qm);
    pthread_mutex_unlock(&g_qm);
    g_lwaits++;
    g_lwait_ns += SDL_GetTicksNS() - t0;
    return 0;
}

void rt_gpu_ge_memory_changed(void) {
    if (rt_gpu_ge_threaded() && !t_worker) ge_push((GeJob){ .kind = JOB_MEMCHANGED });
    else ge_memory_changed();
}

/* game thread: the newest finished picture into the window */
static void show_handoff(void) {
    pthread_mutex_lock(&g_qm);
    const int slot = g_hand_pub;
    pthread_mutex_unlock(&g_qm);
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) return;
    Uint32 sw = 0, sh = 0;
    SDL_GPUTexture *sc = acquire_window(cmd, &sw, &sh);
    if (sc) {
        if (slot < 0 || !g_hand_ok[slot] || !g_hand[slot]) clear_window(cmd, sc);
        else {
            const float r[4] = { 0, 0, (float)g_hand_w[slot], (float)g_hand_h[slot] };
            picture_to_window(cmd, sc, sw, sh, g_hand[slot], g_hand_w[slot], g_hand_h[slot], r);
        }
    }
    submit(cmd);
}

void rt_gpu_present(uint32_t addr, uint32_t stride, uint32_t fmt) {
    if (!g_dev) return;
    if (!rt_gpu_ge_threaded() || t_worker) { present_impl(addr, stride, fmt); return; }
    ge_push((GeJob){ .kind = JOB_PRESENT, .a = addr, .b = stride, .c = fmt });
    ge_wait(1);
    if (g_win) show_handoff();
}

int rt_gpu_read_target(uint32_t addr, uint32_t stride, uint32_t fmt, uint8_t *rgba) {
    ge_wait(-1);
    return read_target_impl(addr, stride, fmt, rgba);
}

uint8_t *rt_gpu_read_target_full(uint32_t addr, uint32_t stride, uint32_t fmt, int *w, int *h) {
    ge_wait(-1);
    return read_target_full_impl(addr, stride, fmt, w, h);
}

void rt_gpu_report(void) {
    ge_wait(-1);
    if (g_threaded > 0) {
        printf("[gpu] display-list thread: lists %.1f s, presents %.1f s; game thread waited for a present %llu times (%.1f s)\n",
               g_worker_list_ns / 1e9, g_worker_present_ns / 1e9, g_waits, g_wait_ns / 1e9);
        printf("[gpu] sceGeListSync: waited %llu times (%.1f s), %llu asked while drawing\n", g_lwaits, g_lwait_ns / 1e9, g_lpeeks);
    }
    report_impl();
}

void rt_gpu_shutdown(void) {
    if (g_threaded > 0 && !t_worker) {
        ge_wait(-1);
        ge_push((GeJob){ .kind = JOB_EXIT });
        pthread_join(g_worker, NULL);
        g_threaded = 0;
    }
    shutdown_impl();
}

#else  /* no SDL: no hardware renderer */
int rt_gpu_init(void *window, const char *driver) { (void)window; (void)driver; fprintf(stderr, "[gpu] built without SDL3\n"); return 0; }
int rt_gpu_active(void) { return 0; }
int rt_gpu_scale(void) { return 1; }
int rt_gpu_capture_full(void) { return 0; }
float rt_gpu_aspect_squeeze(void) { return 1.0f; }
int rt_gpu_shown_fb(uint32_t addr) { (void)addr; return 0; }
void rt_gpu_shutdown(void) {}
int rt_gpu_reduce_effect(unsigned effect) { (void)effect; return 0; }
int rt_gpu_texture_resident(uint64_t key) { (void)key; return 1; }
void rt_gpu_texture_upload(uint64_t key, int w, int h, int levels, const uint32_t *rgba) { (void)key; (void)w; (void)h; (void)levels; (void)rgba; }
int rt_gpu_texture_is_target(uint32_t addr, uint32_t pitch, int bpp) { (void)addr; (void)pitch; (void)bpp; return 0; }
void rt_gpu_draw(const GpuDraw *d, const GpuVertex *v, uint32_t n) { (void)d; (void)v; (void)n; }
void rt_gpu_transfer_begin(uint32_t src, uint32_t spitch, int sx, int sy, uint32_t dst, uint32_t dpitch, int dx, int dy,
                           int w, int h, int bpp, int readback) {
    (void)src; (void)spitch; (void)sx; (void)sy; (void)dst; (void)dpitch; (void)dx; (void)dy; (void)w; (void)h; (void)bpp; (void)readback;
}
void rt_gpu_transfer_end(uint32_t dst, uint32_t dpitch, int dx, int dy, int w, int h, int bpp) {
    (void)dst; (void)dpitch; (void)dx; (void)dy; (void)w; (void)h; (void)bpp;
}
void rt_gpu_memory_written(uint32_t dst, uint32_t dpitch, int dx, int dy, int w, int h, int bpp) {
    (void)dst; (void)dpitch; (void)dx; (void)dy; (void)w; (void)h; (void)bpp;
}
void rt_gpu_sync_span(uint32_t addr, uint32_t size) { (void)addr; (void)size; }
void rt_gpu_present(uint32_t addr, uint32_t stride, uint32_t fmt) { (void)addr; (void)stride; (void)fmt; }
int rt_gpu_read_target(uint32_t addr, uint32_t stride, uint32_t fmt, uint8_t *rgba) { (void)addr; (void)stride; (void)fmt; (void)rgba; return 0; }
uint8_t *rt_gpu_read_target_full(uint32_t addr, uint32_t stride, uint32_t fmt, int *w, int *h) {
    (void)addr; (void)stride; (void)fmt; (void)w; (void)h;
    return NULL;
}
void rt_gpu_report(void) {}
int rt_gpu_ge_threaded(void) { return 0; }
void rt_gpu_ge_submit_list(uint32_t list, uint32_t stall, int skip, uint32_t id) { (void)list; (void)stall; (void)skip; (void)id; }
int rt_gpu_ge_list_sync(uint32_t id, uint32_t mode) { (void)id; (void)mode; return 0; }
void rt_gpu_ge_memory_changed(void) { ge_memory_changed(); }
void rt_gpu_ge_wait_idle(void) {}
void rt_gpu_ge_list_ran(uint32_t id) { (void)id; }
void rt_gpu_ge_note_list_time(uint64_t us) { rt_perf_us[RT_PERF_GE] += us; }
int rt_gpu_ge_frame_stats(uint64_t *ge_us, uint64_t *gpu_us, uint64_t *prims, uint64_t *verts) {
    (void)ge_us; (void)gpu_us; (void)prims; (void)verts;
    return 0;
}
void rt_gpu_debug_compare_texture(uint32_t addr, uint32_t pitch, int bpp, int fmt, int w, int h) {
    (void)addr; (void)pitch; (void)bpp; (void)fmt; (void)w; (void)h;
}
#endif
