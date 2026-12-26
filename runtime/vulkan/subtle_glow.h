/* Optional 1x handheld approximation of the GLES subtle glow. All resources
 * must exist before suppressing any scratch draws. Only the GE owner uses them. */
static SDL_GPUGraphicsPipeline *glow_pipe[2];
static SDL_GPUTexture *glow_small;
static unsigned long long glow_composites;
static struct {
    uint64_t frame, factors;
    float gain[3];
    uint32_t display, scratch[8];
    int count, target, x, y;
    bool composed;
} glow;

static void release_glow(void) {
    for (int i = 0; i < 2; ++i) {
        if (glow_pipe[i]) SDL_ReleaseGPUGraphicsPipeline(g_dev, glow_pipe[i]);
        glow_pipe[i] = NULL;
    }
    if (glow_small) SDL_ReleaseGPUTexture(g_dev, glow_small);
    glow_small = NULL;
}

static bool init_glow(void) {
    SDL_GPUShaderCreateInfo fs = {
        .code = subtle_glow_spirv, .code_size = sizeof(subtle_glow_spirv),
        .entrypoint = "main", .format = SDL_GPU_SHADERFORMAT_SPIRV,
        .stage = SDL_GPU_SHADERSTAGE_FRAGMENT, .num_samplers = 1, .num_uniform_buffers = 1
    };
    SDL_GPUShader *shader = SDL_CreateGPUShader(g_dev, &fs);
    if (!shader) return false;
    SDL_GPUColorTargetDescription ct = {.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM};
    SDL_GPUGraphicsPipelineCreateInfo ci = {0};
    ci.vertex_shader = g_post_vs;
    ci.fragment_shader = shader;
    ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    ci.rasterizer_state.enable_depth_clip = g_mali_compat;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ci.target_info.color_target_descriptions = &ct;
    ci.target_info.num_color_targets = 1;
    glow_pipe[0] = SDL_CreateGPUGraphicsPipeline(g_dev, &ci);
    ct.blend_state.enable_blend = true;
    ct.blend_state.color_blend_op = ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    ct.blend_state.src_color_blendfactor = ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
    ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    glow_pipe[1] = SDL_CreateGPUGraphicsPipeline(g_dev, &ci);
    SDL_ReleaseGPUShader(g_dev, shader);
    glow_small = make_texture(ct.format, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                              DISP_W / 4, DISP_H / 4, 1, SDL_GPU_SAMPLECOUNT_1);
    if (!glow_pipe[0] || !glow_pipe[1] || !glow_small) {
        release_glow();
        return false;
    }
    memset(&glow, 0, sizeof(glow));
    glow.frame = UINT64_MAX;
    glow_composites = 0;
    return true;
}

static bool glow_scratch(uint32_t address) {
    for (int i = 0; i < glow.count; ++i) if (glow.scratch[i] == address) return true;
    return false;
}

static bool replace_glow(const GpuDraw *d, bool to, bool from) {
    if (glow.frame != g_frame) {
        memset(&glow, 0, sizeof(glow));
        glow.frame = g_frame;
        glow.factors = UINT64_MAX;
    }
    if (!to && from && d->tex_w == 512 && d->blend && d->bsrc == 10 && d->bdst == 10 && d->beq == 0) {
        if (glow.composed) return false;
        if (!glow.count) {
            int x, y;
            int ti = target_for_texture(d->tex_addr, d->tex_pitch, 4, &x, &y);
            if (ti < 0) return false;
            const Target *t = &g_targets[ti];
            if (t->s != 1 || t->ms || t->fmt != 3 || x + DISP_W > t->w || y + DISP_H > t->h) return false;
            glow.display = d->tex_addr;
            glow.target = ti;
            glow.x = x;
            glow.y = y;
        }
        if (d->tex_addr != glow.display) return false;
        /* Adjacent strips duplicate a step's blend factors. Count it once. */
        uint64_t ab = ((uint64_t)(d->fixa & 0xffffff) << 24) | (d->fixb & 0xffffff);
        if (ab != glow.factors) {
            glow.factors = ab;
            for (int k = 0; k < 3; ++k) {
                float a = ((d->fixa >> (8*k)) & 255) / 255.f;
                float b = ((d->fixb >> (8*k)) & 255) / 255.f;
                glow.gain[k] = glow.gain[k] * b + a;
            }
        }
    } else if (!glow.count || !glow_scratch(d->tex_addr)) return false;

    if (!to) {
        if (glow.composed) return false;
        if (!glow_scratch(d->fb_addr)) {
            if (glow.count == 8) return false;
            glow.scratch[glow.count++] = d->fb_addr;
        }
        return true;
    }
    if (d->fb_addr != glow.display) return false;
    if (!glow.composed) {
        Target *t = &g_targets[glow.target];
        Cmd *c = new_cmd(CMD_GLOW);
        c->target = glow.target;
        c->scissor = (SDL_Rect){glow.x, glow.y, DISP_W, DISP_H};
        memcpy(c->fu.fixa, glow.gain, sizeof(glow.gain));
        mark_written(t, glow.x, glow.y, glow.x + DISP_W, glow.y + DISP_H);
        t->drawn_frame = g_frame;
        glow.composed = true;
        ++glow_composites;
    }
    return true;
}

static void run_glow(SDL_GPUCommandBuffer *cmd, const Cmd *c) {
    const Target *t = &g_targets[c->target];
    const SDL_Rect small = {0, 0, DISP_W / 4, DISP_H / 4};
    for (int up = 0; up < 2; ++up) {
        SDL_Rect src = up ? small : c->scissor;
        SDL_Rect dst = up ? c->scissor : small;
        float iw = 1.f / (up ? small.w : t->w), ih = 1.f / (up ? small.h : t->h);
        float params[12] = {src.x*iw, src.y*ih, src.w*iw, src.h*ih, iw, ih, (float)up, 0,
                            c->fu.fixa[0], c->fu.fixa[1], c->fu.fixa[2], 0};
        SDL_GPUColorTargetInfo ci = {.texture = up ? t->tex : glow_small,
            .load_op = up ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_DONT_CARE,
            .store_op = SDL_GPU_STOREOP_STORE};
        SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, &ci, 1, NULL);
        SDL_BindGPUGraphicsPipeline(rp, glow_pipe[up]);
        SDL_GPUViewport vp = {(float)dst.x, (float)dst.y, (float)dst.w, (float)dst.h, 0, 1};
        SDL_SetGPUViewport(rp, &vp);
        SDL_SetGPUScissor(rp, &dst);
        SDL_GPUTextureSamplerBinding tb = {up ? glow_small : t->tex, g_linear};
        SDL_BindGPUFragmentSamplers(rp, 0, &tb, 1);
        SDL_PushGPUFragmentUniformData(cmd, 0, params, sizeof(params));
        SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
        SDL_EndGPURenderPass(rp);
        ++g_st.passes;
    }
}
