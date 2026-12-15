#ifndef M4_RT_GPU_HW_H
#define M4_RT_GPU_HW_H

#include "rt_gpu.h"

#define GPU_HW_BLOCK 80

typedef struct {
    float pos[3], nrm[3], uv[2];
    uint8_t col[4];
    uint16_t w[8];
    float id;
} GpuHwVertex;

typedef struct { const void *fmt; const uint8_t *data; uint64_t revision; } GpuHwSrc;

int rt_gpu_hw_ready(void);
uint32_t ge_hw_run(uint32_t op, uint32_t pc, uint32_t stall, uint32_t limit);
extern uint64_t ge_hw_joined;
extern uint64_t ge_smoke_quads_removed, ge_shadow_draws_removed;
int rt_gpu_reduce_effect(unsigned effect);
enum { GPU_THIN_SMOKE = 1, GPU_NO_SHADOWS = 2, GPU_NO_BLUR = 4, GPU_NO_GLOW = 8 };
void rt_gpu_decode_hw(const GpuHwSrc *source, uint32_t count, GpuHwVertex *out);
/* GOW_VK_GE_THREAD=1: display lists on a worker thread (rt_gpu_hw.c). rt_gpu_ge_threaded starts the
 * worker the first time it is asked; the others are for the game thread. */
int rt_gpu_ge_threaded(void);
void rt_gpu_ge_submit_list(uint32_t list, uint32_t stall, int skip, uint32_t id);
int rt_gpu_ge_list_sync(uint32_t id, uint32_t mode);
void rt_gpu_ge_memory_changed(void);
void rt_gpu_ge_wait_idle(void);
void rt_gpu_ge_list_ran(uint32_t id);
void rt_gpu_ge_note_list_time(uint64_t us);
int rt_gpu_ge_frame_stats(uint64_t *ge_us, uint64_t *gpu_us, uint64_t *prims, uint64_t *verts);
/* vertices first..first+count-1 of the same source, into out[0..count-1] */
void rt_gpu_decode_hw_part(const GpuHwSrc *source, uint32_t first, uint32_t count, GpuHwVertex *out);
void rt_gpu_draw_hw(const GpuDraw *draw, int cull, const float *parameters, uint32_t vectors,
                    const GpuHwSrc *source, uint32_t vertices, const uint32_t *indices, uint32_t count);

#endif
