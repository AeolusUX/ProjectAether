#!/bin/bash
# Build an isolated Vulkan overlay on d552a18 using private ARM64 inputs.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${UPSTREAM:?path to d552a18 with deps/libchdr and deps/libkirk}"
: "${GUEST_HEADERS:?generated headers}" "${GUEST_OBJECTS:?ARM64 object directory}"
: "${BUNDLE_LIB:?directory with ARM64 static libraries}"
: "${SDL_INCLUDE:?SDL3 include root}" "${SDL_LIBRARY:?private Vulkan-enabled libSDL3.so.0}"
out=${1:?output directory}
cc=${CC:-aarch64-linux-gnu-gcc}
mkdir -p "$out"/{obj,vk}
for name in ge_hw.vert ge_direct.frag subtle_glow.frag; do
    stem=${name%.*}
    glslangValidator -V --target-env vulkan1.0 -Os "$here/$name" -o "$out/obj/$stem.spv"
    spirv-val --target-env vulkan1.0 "$out/obj/$stem.spv"
    {
        echo "static const unsigned char ${stem}_spirv[] = {"
        od -An -tx1 -v "$out/obj/$stem.spv" | sed -E 's/([0-9a-f]{2})/0x\1,/g'
        echo '};'
    } >"$out/obj/${stem}_spirv.h"
done
others=()
for source in "$UPSTREAM"/runtime/rt_*.c; do
    base=$(basename "$source" .c)
    case "$base" in
        rt_gpu) source=$here/rt_gpu_hw.c ;;
        rt_ge) source=$here/rt_ge_runs.c ;;
        rt_gesoft) source=$here/rt_gesoft_hw.c ;;
        rt_host) source=$here/rt_host.c ;;
        rt_hle) source=$here/rt_hle_display.c ;;
        rt_frames) source=$here/rt_frames.c ;;
    esac
    object=$out/obj/$base.o
    "$cc" -std=gnu11 -O2 -mcpu=cortex-a35 -fno-strict-aliasing -ffp-contract=off -pthread -DGOW_HAVE_SDL \
        -I"$out/obj" -I"$UPSTREAM/runtime" -I"$GUEST_HEADERS" -I"$UPSTREAM/deps/libchdr/include" \
        -I"$UPSTREAM/deps/libkirk" -I"$SDL_INCLUDE" -c "$source" -o "$object"
    case "$base" in rt_gpu|rt_gesoft|rt_ge) ;; *) others+=("$object");; esac
done
"$cc" -pthread -o "$out/vk/go.new" "$out"/obj/{rt_gpu,rt_gesoft,rt_ge}.o \
    "${others[@]}" "$GUEST_OBJECTS"/*.o -Wl,--start-group \
    "$BUNDLE_LIB"/lib{chdr-static,at3_standalone,openh264_dec,libkirk,xbrz,chdr-lzma,miniz,zstd}.a \
    -Wl,--end-group "$SDL_LIBRARY" -lstdc++ -ldl -lm
mv "$out/vk/go.new" "$out/vk/go"
cp "$SDL_LIBRARY" "$out/vk/libSDL3.so.0"
cp "$here"/{route.txt,gles-settings.txt,run-case.sh} "$out/"
sha256sum "$out/vk/go" "$out/vk/libSDL3.so.0"
