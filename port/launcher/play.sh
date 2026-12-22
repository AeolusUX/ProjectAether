#!/bin/bash
# Sets the game up if it is new or the port was updated, then plays it. Select+Start quits.
# BIFROST_TEST_ARGS: more game arguments, for tests. BIFROST_OSD=1 or 0: the frame rate display, whatever settings.txt says.
cd "$(dirname "$0")" || exit 1
port=$PWD
source setup/game.sh || exit 1
export AETHER_GAME_TITLE="$game_title" AETHER_PORT_ID="$port_id"
move_old_install
mkdir -p save gamedata build textures
# the player's settings: made from the defaults when missing, so an update leaves them alone
[ -f settings.txt ] || cp setup/settings-default.txt settings.txt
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
# controls.txt next to play.sh, if the player made one, replaces the package's buttons (setup/controls.txt)
controls=setup/controls.txt
# KNULLI names the face buttons the other way round, unless its Xbox layout for ports is on
[ "$CFW_NAME" = knulli ] && [ ! -e /var/run/ports_xbox_layout.flag ] && [ -f setup/controls-knulli.txt ] && controls=setup/controls-knulli.txt
[ -f controls.txt ] && controls=controls.txt
# with the glow off the picture is brightened; Ghost of Sparta gets a slightly greener lift, to match the colour its full glow gives
[ "$game_id" = UCUS98737 ] && export BIFROST_LIFT="${BIFROST_LIFT:-1.40,1.52,1.49,0.94}"
if [ -f test-switches.txt ]; then
  while IFS= read -r line || [ -n "$line" ]; do
    case "${line%$'\r'}" in
      BIFROST_AFFINITY=0) export BIFROST_AFFINITY=0 ;;
      BIFROST_AFFINITY=1) export BIFROST_AFFINITY=1 ;;
      BIFROST_MIST_SWITCH=1) export BIFROST_MIST_SWITCH=1 ;;
    esac
  done < test-switches.txt
fi
iso=$(find_disc)
if [ -z "$iso" ] || [ ! -x "build/$port_id" ] || ! cmp -s VERSION build/version; then
  rm -f build/status
  setsid bash setup/setup.sh "$port" >setup.log 2>&1 & pid=$!
  ./setup-ui build/status $pid >>setup-ui.log 2>&1; ui=$?
  # no screen: the setup still runs to its end
  [ $ui = 3 ] && wait $pid
  if [ $ui = 2 ]; then kill -TERM -- -$pid 2>/dev/null; fi
  if [ $ui = 1 ] || [ $ui = 2 ] || ! cmp -s VERSION build/version; then exit 1; fi
  iso=$(find_disc) || exit 1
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
trap gpu_restore EXIT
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
BIFROST_GE_THREAD=1 BIFROST_GL_THREAD=1 BIFROST_MULTITEX=1 BIFROST_PRESENT_THREAD=1 BIFROST_FLIP_VBLANKS=auto \
BIFROST_SETTINGS=settings.txt BIFROST_AUDIO_STRETCH=1 BIFROST_HD=$hd "./build/$port_id" --disc "$iso" --image build/image.bin --ms0 save \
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
