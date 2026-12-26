#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
backend=$1 case_name=$2 frames=$3
shift 3
case "$backend" in vk|gles) ;; *) exit 2;; esac
case "$case_name" in *[!a-z0-9-]*|'') exit 2;; esac
[[ -x "$backend/go" && -r "$backend/libSDL3.so.0" && -r image.bin && -r route.txt ]]
[[ -r /roms/ports/gow-psp-stage3/cache/chains-of-olympus.iso ]]
ulimit -c 0
mkdir "$case_name"
mkdir "$case_name"/{save,frames,home}
cp gles-settings.txt "$case_name/settings.txt"
export HOME="$PWD/$case_name/home" XDG_CACHE_HOME="$PWD/$case_name/home"
export MESA_SHADER_CACHE_DISABLE=true SDL_VIDEO_DRIVER=kmsdrm SDL_AUDIO_DRIVER=${AETHER_TEST_AUDIO_DRIVER:-dummy}
export LD_LIBRARY_PATH="$PWD/$backend"
game="./$backend/go"
if [[ $backend = vk ]]; then
    # Private SDL loads GBM by the Mali filename found at configure time.
    mali=/usr/lib/aarch64-linux-gnu/mali/libmali-bifrost-g31-g29p1.so
    [[ -r "$mali" && -r /usr/share/vulkan/icd.d/mali.json ]]
    if [[ ! -e vk/${mali##*/} ]]; then ln -s "$mali" vk/; fi
    [[ vk/${mali##*/} -ef "$mali" ]]
    export GOW_R36S_VULKAN=1 VK_DRIVER_FILES=/usr/share/vulkan/icd.d/mali.json
    export GOW_VK_GE_THREAD=${GOW_VK_GE_THREAD:-1} GOW_VK_FLIP_VBLANKS=${GOW_VK_FLIP_VBLANKS:-auto}
    renderer_args=(--gpu-driver vulkan --fps 30)
    case ${GOW_VK_FLIP_VBLANKS:-1} in
        1) ;;
        2|auto) renderer_args=(--gpu-driver vulkan --fps 60) ;;
        *) echo 'GOW_VK_FLIP_VBLANKS must be 1, 2 or auto' >&2; exit 2 ;;
    esac
    export GOW_M4_HW_VERTEX=${GOW_M4_HW_VERTEX:-1} GOW_M5_DIRECT_TARGET=${GOW_M5_DIRECT_TARGET:-1}
    export GOW_M6_STATE=${GOW_M6_STATE:-0} GOW_M6_REUSE=${GOW_M6_REUSE:-0} GOW_M6_VERIFY=${GOW_M6_VERIFY:-0}
    if [[ ${GOW_M3_PROFILE:-0} = 1 ]]; then
        export GOW_M3_GPU_CSV="$PWD/$case_name/gpu.csv"
    fi
else
    export BIFROST_GE_THREAD=1 BIFROST_GL_THREAD=1 BIFROST_PRESENT_THREAD=1 BIFROST_MULTITEX=1
    export BIFROST_FLIP_VBLANKS=${BIFROST_FLIP_VBLANKS:-2} BIFROST_OSD=0 BIFROST_SETTINGS="$PWD/$case_name/settings.txt"
    # Fixed two-vblank comparison or the production adaptive cadence.
    renderer_args=(--fps 60)
fi

state() {
    for path in /sys/class/thermal/thermal_zone0/temp /sys/class/devfreq/*gpu*/{governor,cur_freq,max_freq} \
        /sys/devices/system/cpu/cpufreq/policy0/{scaling_governor,scaling_cur_freq,scaling_max_freq}; do
        if [[ -r $path ]]; then printf '%s=' "$path"; cat "$path"; fi
    done
}

systemctl is-active emulationstation
masters=$(sudo -n awk 'NR>1 && $4=="y" {print $1}' /sys/kernel/debug/dri/0/clients)
case "$masters" in emulationstatio|emulationstation|'') ;; *) echo "Other DRM master: $masters"; exit 1;; esac
if ps -eo comm | grep -Eiq '^(native-|aether|retroarch|weston|sway|Xorg|gow_rt_)'; then exit 1; fi
restore() {
    status=$?
    trap - EXIT HUP INT TERM
    sudo -n systemctl start emulationstation || status=1
    systemctl is-active emulationstation || status=1
    sleep 2
    sudo -n cat /sys/kernel/debug/dri/0/clients
    exit "$status"
}
trap restore EXIT
trap 'exit 143' HUP INT TERM
sudo -n systemctl stop emulationstation
if sudo -n awk 'NR>1 && $4=="y" {found=1} END {exit !found}' /sys/kernel/debug/dri/0/clients; then exit 1; fi
{
    echo '[inputs]'
    echo "audio_driver=$SDL_AUDIO_DRIVER"
    echo "vk_sparse_stencil=${GOW_VK_SPARSE_STENCIL:-0} vk_idx16=${GOW_VK_IDX16:-0} vk_subtle_glow=${GOW_VK_SUBTLE_GLOW:-0}"
    echo "vk_clear_load=${GOW_VK_CLEAR_LOAD:-0} vk_ds_discard=${GOW_VK_DS_DISCARD:-0} vk_copy_probe=${GOW_VK_COPY_PROBE:-0}"
    echo "vk_effect_mask=${GOW_VK_EFFECT_MASK:-0}"
    echo "vk_flip_vblanks=${GOW_VK_FLIP_VBLANKS:-1}"
    echo "vk_ge_thread=${GOW_VK_GE_THREAD:-0} vk_direct_verts=${GOW_VK_DIRECT_VERTS:-0} vk_state_filter=${GOW_VK_STATE_FILTER:-0}"
    echo "flip_vblanks=${BIFROST_FLIP_VBLANKS:-na}"
    printf 'runs=%s\n' "${GOW_M6_RUNS:-0}"
    printf 'backend=%s hw=%s direct=%s reuse=%s state=%s verify=%s\n' "$backend" "${GOW_M4_HW_VERTEX:-na}" "${GOW_M5_DIRECT_TARGET:-na}" "${GOW_M6_REUSE:-na}" "${GOW_M6_STATE:-na}" "${GOW_M6_VERIFY:-na}"
    sha256sum "$game" "$backend/libSDL3.so.0" image.bin route.txt "$case_name/settings.txt"
    echo '[before]'
    state
} >"$case_name/conditions.txt"
timeout -k 3 180 stdbuf -oL -eL "$game" --boot \
    --disc /roms/ports/gow-psp-stage3/cache/chains-of-olympus.iso --image image.bin --ms0 "$case_name/save" \
    --window --fullscreen --scale 1 --nearest --renderer gpu "${renderer_args[@]}" --vsync \
    --input route.txt --skip-movies --max-frames "$frames" --perf-csv "$case_name/frames.csv" \
    --frames-dir "$case_name/frames" "$@" >"$case_name/run.log" 2>&1 &
pid=$!
sleep 4
sudo -n cat /sys/kernel/debug/dri/0/clients >>"$case_name/conditions.txt"
wait "$pid" && status=0 || status=$?
{
    echo "game_exit=$status"
    echo '[after]'
    state
} >>"$case_name/conditions.txt"
grep -E '^\[(gpu|perf|host)\]|\.WAD|[Ff]ight|[Ss]parta' "$case_name/run.log" | cut -c1-260 | tail -32 || :
find "$case_name/frames" -maxdepth 1 -type f -printf '%f %s\n' | sort
exit "$status"
