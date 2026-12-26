#!/bin/bash
# Sets the game up if it is new or the port was updated, then plays it. Select+Start quits.
# BIFROST_TEST_ARGS: more game arguments, for tests. AETHER_OSD (or BIFROST_OSD) =1 or 0: the frame rate display, whatever settings.txt says.
cd "$(dirname "$0")" || exit 1
port=$PWD
source setup/game.sh || exit 1
export AETHER_GAME_TITLE="$game_title" AETHER_PORT_ID="$port_id" AETHER_GAME_ID="$game_id"
# one launch at a time: a second one (or a setup that is still stopping) would work on the same files
if ! lock_install; then
  echo "Project Aether: $port_id is already running or still stopping. Try again in a moment." >&2
  exit 1
fi
trap unlock_install EXIT
export LD_LIBRARY_PATH="$port/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" MESA_SHADER_CACHE_DISABLE=true
# a framebuffer and no KMS/DRM display (KNULLI on the H700 and A133, and muOS): the SDL in lib/fbdev draws through the
# GPU driver's own fbdev EGL. AETHER_FBDEV=1 or 0 decides it instead.
display=kms
fbdev=${AETHER_FBDEV:-}
if [ -z "$fbdev" ]; then
  fbdev=0
  if [ -e /dev/fb0 ]; then
    fbdev=1
    for s in /sys/class/drm/card*-*/status; do
      [ -f "$s" ] && [ "$(cat "$s" 2>/dev/null)" != disconnected ] && fbdev=0
    done
  fi
fi
if [ "$fbdev" = 1 ] && [ -f lib/fbdev/libSDL3.so.0 ]; then
  display=fbdev
  export LD_LIBRARY_PATH="$port/lib/fbdev:$LD_LIBRARY_PATH" SDL_VIDEO_DRIVER=mali
  unset SDL_VIDEODRIVER
fi
# a problem before the game can start: on the screen until a button is pressed, and on stderr (log.txt)
show_error() {
  echo "Project Aether: $1" >&2
  printf 'failed\t%s\n' "$1" >.launch-status 2>/dev/null && ./setup-ui .launch-status $$ >>setup-ui.log 2>&1
  rm -f .launch-status
  exit 1
}
# before anything is made here: the player's files from the old aether-coo or aether-gos folder
move_old_install ||
  show_error "Some of your files are still in ports/${port_id:0:6}-${port_id:6}: see ports/$port_id/move.log. Move or delete them, then start again."
for d in save gamedata build textures; do
  mkdir -p -- "$d" 2>/dev/null && [ -d "$d" ] && [ -w "$d" ] || show_error "ports/$port_id/$d could not be made. Is the card read-only or full?"
done
# the player's settings: made from the defaults when missing, so an update leaves them alone (never through a link)
if [ ! -e settings.txt ] && [ ! -L settings.txt ]; then
  cp setup/settings-default.txt settings.txt.tmp 2>/dev/null && mv -f settings.txt.tmp settings.txt ||
    { rm -f settings.txt.tmp; show_error "ports/$port_id/settings.txt could not be made. Is the card full?"; }
fi
# controls.txt next to play.sh, if the player made one, replaces the package's buttons (setup/controls.txt)
controls=setup/controls.txt
# KNULLI names the face buttons the other way round, unless its Xbox layout for ports is on
[ "$CFW_NAME" = knulli ] && [ ! -e /var/run/ports_xbox_layout.flag ] && [ -f setup/controls-knulli.txt ] && controls=setup/controls-knulli.txt
[ -f controls.txt ] && controls=controls.txt
# with the glow off the picture is brightened; Ghost of Sparta gets a slightly greener lift, to match the colour its full glow gives
[ "$port_id" = aethergos ] && [ -z "${AETHER_LIFT:-}" ] && export BIFROST_LIFT="${BIFROST_LIFT:-1.40,1.52,1.49,0.94}"
if [ -f test-switches.txt ]; then
  while IFS= read -r line || [ -n "$line" ]; do
    case "${line%$'\r'}" in
      BIFROST_AFFINITY=0) export BIFROST_AFFINITY=0 ;;
      BIFROST_AFFINITY=1) export BIFROST_AFFINITY=1 ;;
      BIFROST_MIST_SWITCH=1) export BIFROST_MIST_SWITCH=1 ;;
    esac
  done < test-switches.txt
fi
# stops the setup's process group and waits until all of it is gone, so that the next launch never meets a part
# of it still writing
stop_setup() {
  local _ guard
  kill -TERM -- "-$1" 2>/dev/null
  ( sleep 20; kill -KILL -- "-$1" 2>/dev/null ) & guard=$!
  wait "$1" 2>/dev/null
  for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
    kill -0 -- "-$1" 2>/dev/null || break
    sleep 1
  done
  kill -KILL -- "-$1" 2>/dev/null
  kill "$guard" 2>/dev/null; wait "$guard" 2>/dev/null
}
iso=$(find_disc) && use_disc "$iso" && export AETHER_GAME_ID="$game_id"
if [ -z "$iso" ] || [ ! -s build/image.bin ] || [ ! -x "build/$port_id" ] || ! same_file VERSION build/version ||
  [ "$(disc_stamp "$iso")" != "$(cat build/disc 2>/dev/null)" ]; then
  rm -f build/status
  # in a process group of its own, so that stop_setup reaches all of it: setsid, or BusyBox's, or else bash's job
  # control (firmware without either, as PAN4ELEC)
  if command -v setsid >/dev/null 2>&1; then
    setsid bash setup/setup.sh "$port" >setup.log 2>&1 & pid=$!
  elif command -v busybox >/dev/null 2>&1 && busybox --list 2>/dev/null | grep -qx setsid; then
    busybox setsid bash setup/setup.sh "$port" >setup.log 2>&1 & pid=$!
  else
    set -m
    bash setup/setup.sh "$port" </dev/null >setup.log 2>&1 & pid=$!
    set +m
  fi
  ./setup-ui build/status $pid >>setup-ui.log 2>&1; ui=$?
  # no screen: the setup still runs to its end
  [ $ui = 3 ] && wait $pid
  if [ $ui = 2 ]; then stop_setup $pid; fi
  if [ $ui = 1 ] || [ $ui = 2 ] || ! same_file VERSION build/version; then exit 1; fi
  iso=$(find_disc) && use_disc "$iso" || exit 1
  export AETHER_GAME_ID="$game_id"
fi
# Ghost of Sparta without the Vortex fix (a program it was not checked against, as a European one): frame_rate=60
# stays at 30 there, as the Vortex's timeline does not move at 60 (docs/regions.md)
only30=
if [ "$port_id" = aethergos ] && ! grep -q 'rt_gos_advance_controller' build/executable 2>/dev/null; then
  only30=vortex
fi
# a PPSSPP texture pack in the textures folder: converted once, and again when it changes (only what changed)
hd=textures
for d in textures "textures/$game_id"; do
  [ -f "$d/textures.ini" ] || continue
  hd=$d
  ./hdpack --check "$d" build/textures.aether 2>/dev/null; todo=$?
  if [ $todo = 1 ]; then
    rm -f build/pack-status
    ./hdpack "$d" build/textures.aether 512 3 build/pack-status >textures.log 2>&1 & pid=$!
    ./setup-ui build/pack-status $pid pack >>setup-ui.log 2>&1; ui=$?
    [ $ui = 2 ] && kill -TERM $pid 2>/dev/null
    wait $pid; todo=$?
    [ $ui = 2 ] && exit 1
  fi
  # not converted (a full card, for example): the game reads the pack as it is
  [ $todo = 0 ] && hd=build/textures.aether
  break
done
[ -f play.log ] && mv -f play.log play.log.old
: >play.log
echo "launcher: display $display, controls $controls${CFW_NAME:+, firmware $CFW_NAME}${DEVICE_NAME:+, device $DEVICE_NAME}" >>play.log
[ -z "$only30" ] || echo "launcher: no Vortex fix for this Ghost of Sparta program, so the frame rate stays at 30" >>play.log
gpu=/sys/class/devfreq/ff400000.gpu
gpu_original_min=
game_pid=
stop_status=
gpu_restore() {
  if [ -n "$gpu_original_min" ]; then
    if printf '%s\n' "$gpu_original_min" | sudo -n tee "$gpu/min_freq" >/dev/null &&
       [ "$(cat "$gpu/min_freq")" = "$gpu_original_min" ]; then
      echo "gpu_min_restored=$gpu_original_min" >>play.log
    else
      echo "Could not restore GPU minimum to $gpu_original_min" >>play.log
      return 1
    fi
  fi
}
stop_game() {
  stop_status=$1
  # the frontend or the system asks the game to close: in the log, for support
  echo "launcher: the system asked the game to close (signal $(($1 - 128)))" >>play.log
  [ -z "$game_pid" ] || kill -TERM "$game_pid" 2>/dev/null || true
}
trap 'gpu_restore; unlock_install' EXIT
trap 'stop_game 129' HUP
trap 'stop_game 130' INT
trap 'stop_game 143' TERM

# Use the tested floor with the stock governor and ceiling on the R36S.
if grep -qax 'rockchip,rk3326-r36s-linux' <(tr '\0' '\n' </proc/device-tree/compatible 2>/dev/null) &&
   [ -d "$gpu" ]; then
  if ! { command -v flock >/dev/null && exec 9>/tmp/aether-r36s-gpu.lock && flock -n 9; }; then
    echo "Could not acquire the R36S GPU lock" >>play.log
    exit 1
  fi
  gpu_min=$(cat "$gpu/min_freq" 2>/dev/null)
  if [[ "$gpu_min" =~ ^[0-9]+$ ]] &&
     [ "$gpu_min" != 300000000 ] &&
     [ "$(cat "$gpu/governor" 2>/dev/null)" = simple_ondemand ] &&
     [ "$(cat "$gpu/max_freq" 2>/dev/null)" = 520000000 ] &&
     grep -qw 300000000 "$gpu/available_frequencies" 2>/dev/null; then
    gpu_original_min=$gpu_min
    if printf '%s\n' 300000000 | sudo -n tee "$gpu/min_freq" >/dev/null &&
       [ "$(cat "$gpu/min_freq")" = 300000000 ]; then
      echo "gpu_min=300000000 gpu_max=520000000" >>play.log
    else
      echo "Could not set the R36S GPU minimum to 300 MHz" >>play.log
    fi
  fi
fi
[ -z "$stop_status" ] || exit "$stop_status"
# The bundled SDL3 uses ALSA for muOS audio when the firmware requests PipeWire.
case "${CFW_NAME,,}:${SDL_AUDIO_DRIVER:-${SDL_AUDIODRIVER:-}}" in
  muos:|muos:pipewire) export SDL_AUDIO_DRIVER=alsa ;;
esac
# The launcher's own: the tested threads and timing, the settings file, whether 60 fps is allowed, the texture pack it chose (AETHER_HD too,
# which the game reads first, so that one left in the environment cannot point it elsewhere) and the game's
# identity above. The player's choices are in settings.txt; AETHER_OSD or BIFROST_OSD and AETHER_LIFT or
# BIFROST_LIFT from the environment go over it (docs/settings.md).
BIFROST_GE_THREAD=1 BIFROST_GL_THREAD=1 BIFROST_MULTITEX=1 BIFROST_PRESENT_THREAD=1 BIFROST_FLIP_VBLANKS=auto \
BIFROST_SETTINGS=settings.txt BIFROST_AUDIO_STRETCH=1 AETHER_30_ONLY=$only30 AETHER_HD=$hd BIFROST_HD=$hd "./build/$port_id" --disc "$iso" --image build/image.bin --ms0 save \
  --boot --window --fullscreen --scale 1 --nearest --renderer gpu --controls "$controls" $BIFROST_TEST_ARGS 9>&- >>play.log 2>&1 &
game_pid=$!
if [ -n "$stop_status" ]; then stop_game "$stop_status"; fi
wait "$game_pid"
game_status=$?
if [ -n "$stop_status" ]; then
  wait "$game_pid" 2>/dev/null
  game_status=$stop_status
fi
echo "play_exit=$game_status" >>play.log
exit "$game_status"
