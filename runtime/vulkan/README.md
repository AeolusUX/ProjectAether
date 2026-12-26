# R36S Vulkan M6 — first-fight comparison

This is an isolated development build. The test launcher chooses one of two ARM64 executables and their matching SDL libraries. GLES uses the current Aether working tree, including local edits on top of 5bfefe2. Vulkan uses the private Linux port of [upstream d552a18](https://github.com/DrummingBird1/gow-psp-recomp/tree/d552a180241cd3c8bbe06f200558b5cac9c1c6f5) with M4 GPU vertices and M5 direct targets. The different host, GE and scheduling code make GLES an end-to-end reference. Only compare switches within the same Vulkan binary for attribution.

The Aether package, its launcher, installed assets and system graphics stack are unchanged. M6 does not add an in-game renderer menu or make Vulkan the shipping default. Keep the device directory, guest objects, archives and captures private.

## GLES speedup matrix

| GLES technique | Vulkan decision | Reason and implementation |
| --- | --- | --- |
| Hardware transform, lighting and skinning | Retained from M4 | Indexed draws use the SPIR-V vertex path and storage-buffer parameter rows. Unsupported primitives, through mode and incompatible transforms fall back to the existing decoder. |
| Reuse transform and raster setup | Retained | `ge_setup_dirty` controls the static block in `rt_gesoft_hw.c`. Memory and palette changes can occur separately. |
| Bone and carried attribute reuse | Adapted in M6 | `gpu_hw_submit` compares raw bones and missing UV/normal fallbacks bitwise. Repack when inputs change. A revision lets `append_hw` skip comparing and shifting identical rows within an upload. Size, target offsets and recording resets invalidate the shortcut. |
| Cached draw state and short-strip batching | Adapted in M6 | `record_draw` first resolves current texture and target. An adjacent indexed command can extend when the full zero-initialized draw, cull, texture pointer, destination, origin and index range agree. Exclude RTT, stencil clears and anisotropy. Still append all indices and perform write and stencil tracking. |
| Memory texture and CLUT cache | Retained upstream | Keep address, content, palette and page checks live. A GE setup hit alone cannot guarantee a valid texture. |
| Direct render-target sampling | Retained from M5 | Separate source and destination use remapped UVs with bounds, filtering, MSAA and clear guards. Same-target feedback still snapshots. |
| Split disjoint regions sharing one framebuffer | Deferred | Must prove non-overlap and preserve VRAM aliases and later reads. SDL GPU cannot safely sample the active attachment this way. |
| Mapped GL arena and fences | Adapted using upstream SDL cycling | One staged copy pass feeds vertex, index and storage buffers. SDL handles cycling resources still in flight. No GL persistent mapping or extra per-frame waits. |
| GL state shadowing and shader specialization | Partly adapted | Reuse immutable pipelines and sampler objects, bind geometry on changes, reject incompatible merges. GL uniform locations, program binaries and GL proxy calls are API-specific. |
| Multitexture batches | Deferred | Requires new fragment bindings and a per-draw texture selector. Measure remaining texture breaks before adding a Mali shader switch. |
| Lazy off-screen depth and stencil | Deferred | SDL attachment formats must match the pipeline. Need whole-pass depth/stencil use tracking, including later stencil reads. |
| Early primitive grouping | Adapted in M6 | `rt_ge_runs.c` and `ge_hw_run` group up to 256 identical triangle, strip or fan words with contiguous vertices. Preserve each strip’s winding, counters, list budget and stall boundaries. Exclude indexed, morphed, through, VRAM textured, traced and unsupported draws. |
| Asynchronous decode, GE worker and threaded present | Deferred | Guest memory lifetime and GE synchronization need separate validation. Aether's GL context proxy cannot be used for SDL GPU command recording. |
| Reduced effects, smoke, frame skipping, forced clocks | Skipped | Would change fidelity, pacing or system state and confound the comparison. |
| GL texture pack upload queue and compressed formats | Deferred | The first-fight baseline uses original textures. Verify sampling, mip and format support independently before changing replacement textures. |

## Upstream patterns

- Keep the SDL GPU implementation in [rt_gpu.c](https://github.com/DrummingBird1/gow-psp-recomp/blob/d552a180241cd3c8bbe06f200558b5cac9c1c6f5). Vulkan is selected by SDL. SDL owns descriptors, barriers, driver allocations and presentation.
- Extend upstream adjacent-command merging. The verification path constructs the full original command for each predicted hit and requires the original merge to succeed. The optimized path extends only the final command, without holding a command pointer across an allocation.
- Retain the existing pipeline keys, shader binding layout, ordered copies, upload cycling, resolve planning, stencil-to-alpha and readbacks. The new cache references only the current upload. No raw Vulkan descriptor pools, explicit ring, dynamic rendering or queue changes were introduced.
- `GOW_M6_VERIFY=1` also rebuilds GE parameters from scratch and compares each reused storage block including viewport offsets. A mismatch aborts the run. Verification timing is excluded.


## Build and select

The six C files are modified copies of the corresponding upstream runtime files under GPL-3.0-or-later. See [license](../gles/LICENSE). Hardware parameters and GLSL draw on [Aether GLES](../gles/). This directory has no guest code, shaders compiled to binaries, driver blobs or game data.

Use a Linux host with Bash, ARM64 GCC and G++, glslangValidator and spirv-val. Keep the pinned upstream source outside this repository. Populate its deps/libkirk and deps/libchdr/include. The environment variables below point to local inputs from the existing Chains of Olympus build. The SDL library must support SDL GPU Vulkan and KMSDRM on the proprietary G31 stack. Stock SDL builds that demand depthClamp or shaderClipDistance can fail on g29p1. Use the private SDL 3.4.16 build tested with those requirements disabled. This script does not build SDL or extract the ISO.

```bash
export UPSTREAM=/path/to/gow-psp-recomp
export GUEST_HEADERS=/path/to/generated GUEST_OBJECTS=/path/to/arm64/gen
export BUNDLE_LIB=/path/to/bundle/lib
export SDL_INCLUDE=/path/to/SDL/include SDL_LIBRARY=/path/to/libSDL3.so.0.4.16
bash runtime/vulkan/build-vulkan.sh build/compare
```

This rebuilds all runtime objects with the Vulkan replacements. Build GLES separately with [the normal cross-build](../../docker/arm64-build/build.sh). Stage its native-best as `gles/go` and its matching SDL as `gles/libSDL3.so.0` under the output directory. Supply your private `image.bin` alongside the replay and the matching US ISO in the location used by run-case.sh. Use a fresh temporary directory on the handheld. The runner needs an idle dArkOS frontend, passwordless service control and g29p1. It pauses EmulationStation, runs silently with dummy audio and isolated saves, then restarts the service. Each case has a 180-second timeout. Use new case names on repeat runs.

```bash
chmod +x vk/go gles/go
export GOW_M3_PROFILE=1 GOW_VK_GE_THREAD=0 GOW_VK_FLIP_VBLANKS=1
play() { bash run-case.sh "$1" "$2" 1260 --level-log --frames-at 1240,1255; }
GOW_M6_REUSE=1 GOW_M6_STATE=1 GOW_M6_VERIFY=1 play vk shadow
GOW_M6_REUSE=1 GOW_M6_STATE=1 play vk combined
play vk base
play gles reference
BIFROST_FLIP_VBLANKS=auto play gles adaptive
GOW_M6_REUSE=1 GOW_M6_STATE=1 GOW_M6_RUNS=1 play vk grouped
GOW_M6_REUSE=1 GOW_M6_STATE=1 play vk single
```

M6 switches default off. The runner enables M4 hardware vertices and M5 direct target reads. Set `GOW_M4_HW_VERTEX=0` or `GOW_M5_DIRECT_TARGET=0` to disable those paths. Run the comparison scripts on the host after copying the case directories back. The checker expects shadow, combined, base and reference from one build.

```bash
python3 runtime/vulkan/check-replays.py build/evidence
python3 runtime/vulkan/summarize.py 37000 41500 build/evidence/{base,combined,single,grouped,reference,adaptive}
```

## How to interpret pacing

[The PPSSPP discussion](https://forums.ppsspp.org/showthread.php?tid=22159) describes limiting the game's internal rate with vblank waits. The shipping Aether launcher uses automatic pacing at 59.94 Hz. The isolated GLES reference forces two vblanks to match a nominal 30 FPS workload. The adaptive case restores the automatic cadence, including three vblanks for heavy scenes. The Vulkan runtime uses one virtual 30 Hz vblank. Compare guest time per host second as well as presented FPS. No guest patches were applied. The tests leave clocks alone, use full smoke and skip movies. They do not reproduce the launcher's GPU cap or audio stretch.

## Vulkan adaptive pacing

`GOW_VK_FLIP_VBLANKS=auto` uses the PSP's 59.94 Hz virtual refresh and starts with two vblanks per flip. Four late frames in a 12-frame window move it to three vblanks. It returns to two after sustained headroom. Movies use two vblanks. The test runner selects the appropriate virtual refresh automatically. For direct invocation, pair `auto` or `2` with `--fps 60`. The runner defaults to automatic cadence.

The controller adapts the 30/20 cadence from Aether GLES. It keeps the upstream Vulkan host clock, audio-constrained catch-up and synchronous GPU submission. A nominal 20 FPS cadence still requires the renderer to complete a frame in about 50 ms.

Compare both pacing modes on the same binary with fresh case names.

```bash
export GOW_M3_PROFILE=1 GOW_M6_REUSE=1 GOW_M6_STATE=1 GOW_M6_RUNS=1
GOW_VK_FLIP_VBLANKS=auto bash run-case.sh vk pace-auto 1260 --level-log
GOW_VK_FLIP_VBLANKS=2 bash run-case.sh vk pace-2 1260 --level-log
```

Both modes completed 1,260 frames on the same ARM64 binary on the R36S with dummy audio. In the 37.0–41.5 s guest window at the first beach fight, fixed pacing reached 11.21 FPS at 37.9% game speed. Adaptive pacing reached 9.82 FPS at 49.2% game speed. P95 host frame time rose from 126.47 to 153.88 ms. Adaptive pacing entered three vblanks at 14.529 s and held that cadence throughout the fight. Both runs averaged about 45 ms of GE time and 24 snapshots per fight frame. Each mode ran once. Start temperatures were 72.9 °C fixed and 65.8 °C adaptive. The experiment confirms a cadence change, with real-time play and movie behavior still to verify.

## GLES effect settings

The full-effects replay keeps shadows and blur on and uses full smoke. The Aether launcher settings in the working tree turn shadows off and use thin smoke, with blur and glow on. Treat these as different workloads.

| GLES setting | How it reduces work | Vulkan porting consideration |
| --- | --- | --- |
| Thin smoke | Matches known 64×64 particle textures and keeps fewer overlapping quads in large batches | Count matching quads first and compare GPU time. Keep triangle pairs together and preserve guest vertex and carried state. |
| Shadows off | Skips character-shadow draws and their projected overlays, while preserving clears in VRAM shared with glow | Reuse the GE classification and preserve the clears. Verify blur and glow around the same VRAM addresses. |
| Blur or glow off | Tracks the post-processing stage by following framebuffer samples | Validate the effect boundaries against Vulkan's target tracking before skipping any passes. |

### Vulkan effects experiment

`GOW_VK_EFFECT_MASK` is a decimal bit mask. The default is `0`, which renders the full effects. Add values to combine them.

| Value | Effect reduction |
| ---: | --- |
| 1 | Thin smoke and dust using the GLES texture signatures and index selection |
| 2 | Omit classified character shadows while retaining clears |
| 4 | Omit the final blur composition |
| 8 | Omit classified glow stages |

Thin smoke reduces submitted indices and fragment work. The Vulkan path still decodes the source vertex block. Blur and glow use the PSP framebuffer sequence classifier and are experimental. The exit log reports removed quads and draws. With profiling enabled, the GPU CSV records cumulative counts for each frame.

The isolated replay uses dummy audio by default. Set `AETHER_TEST_AUDIO_DRIVER=alsa` to use the handheld playback device.

```bash
export GOW_M3_PROFILE=1 GOW_M6_REUSE=1 GOW_M6_STATE=1 GOW_M6_RUNS=1 GOW_VK_FLIP_VBLANKS=2
GOW_VK_EFFECT_MASK=0 bash run-case.sh vk full 1260 --level-log --frames-at 1240
GOW_VK_EFFECT_MASK=2 bash run-case.sh vk shadows-off 1260 --level-log --frames-at 1240
AETHER_TEST_AUDIO_DRIVER=alsa GOW_VK_EFFECT_MASK=3 bash run-case.sh vk alsa-reduced 1260 --level-log --frames-at 1240
```

One silent run per option, with the full-effects case repeated at the end. Same build, fixed 30 target, 480×272 and 37–41.5 guest seconds at the first beach fight.

| Vulkan effects | FPS | Game speed | P95 frame time | Vulkan passes / snapshots per frame |
| --- | ---: | ---: | ---: | ---: |
| Full A | 11.13 | 37.4% | 130.75 ms | 35 / 24 |
| Thin smoke | 10.93 | 36.7% | 127.47 ms | 35 / 24 |
| Shadows off | 12.81 | 43.4% | 114.59 ms | 31 / 24 |
| Blur off | 10.59 | 35.5% | 132.31 ms | 33 / 24 |
| Glow off | 11.66 | 39.3% | 120.16 ms | 9 / 0 |
| Thin smoke and shadows off | 12.38 | 42.2% | 113.11 ms | 31 / 24 |
| Full B | 10.39 | 35.0% | 138.07 ms | 35 / 24 |

Thin smoke removed 249 quads in the timed fight and 10,021 over the whole route. Shadows off saved about 13–16 ms of GE time per fight frame relative to the full-effects runs. Glow off removed all 24 snapshots per frame in this scene, while GE work stayed around 47 ms per frame. Temperatures varied across cases. The two full-effects runs differed by 0.74 FPS. Each option needs alternating repeats before treating a small difference as a gain. All captures showed the fight tutorial. Frame-index captures differ in guest time and scene state, so image parity remains open.

With ALSA enabled, hardware PCM reported running at 44.1 kHz stereo in both cases. Full effects reached 9.95 FPS and 33.3% game speed in the same fight window. Thin smoke plus shadows off reached 11.89 FPS and 39.8% speed. The runtime reported 159 and 147 audio queue underruns respectively over the entire 1,260-frame replay. Both exited normally. These checks verify playback through the hardware device. Listening quality and audio/video sync still need an on-device check.

### GE worker

The R36S test launcher enables the GE worker and adaptive 30/20 pacing. Use `GOW_VK_GE_THREAD=0` to run lists on the game thread. Set `GOW_VK_FLIP_VBLANKS=1` for the original 30 Hz guest path, or `2` for a fixed two-vblank cadence at 59.94 Hz. Direct binary invocations can set `GOW_VK_GE_THREAD=1 GOW_VK_FLIP_VBLANKS=auto` and pass `--fps 60`.

The worker draws display lists and hands finished pictures to the window thread. The displayed image can lag by one frame. During movies display lists run on the game thread. The profiling CSV reads completed worker timings and counters under the queue lock, so those values can lag by a frame as well.

On the R36S at 480×272 with live ALSA and reduced effects, the worker reached 19.11 FPS at 63.8% game speed with fixed pacing. The fixed baseline was 12.58–12.72 FPS at 42.6–42.9% speed. With adaptive pacing the worker reached 18.58 FPS at 93.0% game speed. This first-fight replay still had audio underruns and does not establish full-game or movie parity.

### Optional Vulkan speed switches

Set `GOW_VK_STATE_FILTER=1` to skip Vulkan state commands that repeat within a render pass. Set `GOW_VK_DIRECT_VERTS=1` to decode into mapped vertex upload storage, with the existing upload path as a fallback if it fills. Both switches default off. Each reduced CPU-side work in the R36S test. Individually, they stayed close to the 12.58–12.72 FPS fixed baseline. With both switches and the GE worker, the replay reached 19.81 FPS, compared with 19.11 FPS for the worker alone in one pair.

## First encounter on R36S

Silent 480×272 replay of UCUS98653, 1,260 frames, Mali-G31 g29p1 on dArkOS. Times below use 37.0–41.5 s of guest time at pi_beach_00, before capture readbacks. Speed divides the guest time advanced by the wall time spent on those same frames. Each row is one run. Temperatures and game state varied.

| Build and case | FPS | Speed | GE ms | p95 / p99 host ms |
| --- | ---: | ---: | ---: | ---: |
| Cache trial, base | 9.38 | 31.6% | 61.72 | 150.25 / 167.88 |
| Cache trial, combined | 9.42 | 31.4% | 55.19 | 145.07 / 147.15 |
| Grouping trial, single | 9.94 | 33.6% | 56.17 | 137.69 / 151.33 |
| Grouping trial, grouped | 11.06 | 36.8% | 45.69 | 128.59 / 141.85 |
| Full rebuild, grouped | 11.01 | 37.4% | 45.51 | 127.20 / 167.98 |
| GLES, fixed two vblanks | 21.06 | 70.2% | 39.99 | 75.34 / 79.21 |
| GLES, automatic | 22.37 | 94.7% | 38.63 | 59.63 / 62.57 |

The cache and grouping trials each use a separate same-binary pair. The first saved GE time without a clear FPS gain. In the second, grouping avoided 2,437,319 hardware submissions before command merging across the route. Fight FPS rose 11.3%. The full rebuild recompiled all 22 runtime objects and regenerated both shader headers. The two GLES cases used the same development binary with local changes outside this branch. In 40.0–41.5 s they reached 18.39 and 18.43 FPS respectively, but automatic pacing advanced game time at 97.7% versus 61.3% fixed. That short interval illustrates why FPS alone can mislead.

The verification pass checked 3,985,765 predicted merges and 3,659,463 parameter hits with no mismatch. This checks the caches, not primitive grouping. The grouped and single attack tutorial captures differed by 6.57/255 mean absolute RGB at frame 1240, with 157 ms of guest-time skew. Pixel parity remains open. Test fixed guest-state captures, strip and fan boundaries and longer fights before enabling these switches by default. Vulkan still averages 35 passes and 24 snapshots per fight frame. Profile same-target feedback, off-screen attachment loads and CPU/GPU overlap next. No claim of sustained 30 FPS or audio parity.

## Vulkan attachment and upload experiments

All switches default off and accept 1 to enable. Use the same binary for both sides.

| Variable | Behavior |
| --- | --- |
| `GOW_VK_CLEAR_LOAD` | Fold a proven full-target first draw into SDL load clears. Accept only uniform zero-Z rectangular clears covering the target, including contiguous vertical strips. Preserve all untouched aspects. |
| `GOW_VK_DS_DISCARD` | Omit a depth or stencil store only when the next pass on that same target starts with a proven overwrite of that aspect in this submission. Independent of folding. |
| `GOW_VK_COPY_PROBE` | Count geometry upload bytes, the subset in single writes with 256-byte aligned source offsets, and the subset in split vertex uploads. This does not eliminate copies. |

The pass planner skips MSAA. It rejects partial colour writes, depth-range tests, textured or indexed clears, gaps, partial scissors and masked stencil writes. It relies on non-draw commands touching colour only. Revisit this invariant if depth copies or external depth reads are added. Keep the last depth and stencil stores across submission boundaries.

The supplied NextOS V8 1.0.1 direct-buffer library appears to add vertex, index and storage usage to transfer buffers and substitute source buffers plus offsets on subsequent binds. Its copy path checks for a single region, destination offset zero and a 256-byte aligned source offset. These are observations from the supplied binary, not Vulkan requirements or evidence the path was active. No external shim is required here. Aether can upload a direct vertex prefix and a staged tail. Substituting only the prefix loses data. An eventual implementation must own the upload buffer lifetime through GPU completion, handle SDL cycling, descriptor ranges, host coherency and device alignment, and fall back for split writes. Count candidates before considering a private SDL change.

After building, run the host test from this directory with a Linux host C compiler and the generated shader headers from the build.

```sh
cc -O2 -UNDEBUG -ffunction-sections -fdata-sections -DGOW_HAVE_SDL \
  -I"$OUT/obj" -I"$UPSTREAM/runtime" -I"$GUEST_HEADERS" -I"$SDL_INCLUDE" \
  test_pass_plan.c -Wl,--gc-sections -lm -o "$OUT/pass-test"
"$OUT/pass-test"
```

On a verified Vulkan handheld, first check counters and compare aligned captures with each switch alone. Inspect shadows, transitions and HUD alpha. Skip timing a switch with zero hits. Use normal pacing, ALSA (`AETHER_TEST_AUDIO_DRIVER=alsa`), identical effects and an A/B/B/A sequence with cooldown. Compare game speed, cadence residency, p95/p99 host frame times, audio underruns and GPU wait. Keep diagnostic counters consistent across both arms. No device validation yet.

## GLES ideas in the Vulkan overlay

These three experiments are independent, default off and untested. Rebuild with
`build-vulkan.sh` to generate the new fragment shader header. The previous binary
does not contain these switches. The test launcher records requested values.

| Switch set to 1 | Behavior | Later checks |
| --- | --- | --- |
| `GOW_VK_SPARSE_STENCIL` | After zeroing alpha, write it once per known nonzero stencil value. Track a conservative set across submissions. Masked writes, arithmetic or more than seven distinct values select the original eight bit tests. | Compare alpha readbacks, shadows and captures. Check the resolve and avoided quad counts. |
| `GOW_VK_IDX16` | Rebase indices to each merged draw and pack during upload. A large local range falls back to the original 32-bit stream for the entire submission. The vertex and parameter layouts are unchanged. | Check strip joins, direct vertex spills, mid-frame submissions and wide fallback. Compare upload time and bytes saved against packing cost. |
| `GOW_VK_SUBTLE_GLOW` | At 1x without MSAA, approximate the PSP glow chain with a 120x68 downsample and a softened additive composite preserving destination alpha. Effect mask bit 8 still forces glow off. | Look for missing effects, differences at screen edges, cutscenes and scene changes. Check composite counts against expected glow frames. |

The glow classifier follows framebuffer addresses and the fixed blend factors from
the GLES implementation. It begins skipping intermediate draws before the final
composite is known. A different address chain or a later read of a skipped scratch
target could produce an incorrect picture. Keep this approximation experimental.
It adds two colour-only passes per recognized composite. An exact pixel match is
expected from the index and stencil experiments, while glow needs visual review.
