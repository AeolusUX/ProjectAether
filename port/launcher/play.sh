#!/bin/bash
# Sets the game up if it is new or the port was updated, then plays it. Select+Start quits.
# BIFROST_TEST_ARGS: more game arguments, for tests. BIFROST_OSD=1 or 0: the frame rate display, whatever settings.txt says.
cd "$(dirname "$0")" || exit 1
port=$PWD
source setup/game.sh || exit 1
export AETHER_GAME_TITLE="$game_title" AETHER_PORT_ID="$port_id"
mkdir -p save gamedata build textures
# the player's settings: made from the defaults when missing, so an update leaves them alone
[ -f settings.txt ] || cp setup/settings-default.txt settings.txt
export LD_LIBRARY_PATH="$port/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" MESA_SHADER_CACHE_DISABLE=true
if [ -f test-switches.txt ]; then
  while IFS= read -r line || [ -n "$line" ]; do
    case "${line%$'\r'}" in
      BIFROST_AFFINITY=0) export BIFROST_AFFINITY=0 ;;
      BIFROST_AFFINITY=1) export BIFROST_AFFINITY=1 ;;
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
    # on the R36S (RK3326), a lower top clock for the processor meanwhile, as for the first launch
    cpu=/sys/devices/system/cpu/cpu0/cpufreq; cpu_old=
    if grep -qa rk3326 /proc/device-tree/compatible && grep -qw 1008000 $cpu/scaling_available_frequencies 2>/dev/null; then
      cpu_old=$(cat $cpu/scaling_max_freq); [ "${cpu_old:-0}" -gt 1008000 ] || cpu_old=
    fi
    cpu_restore() { [ -n "$cpu_old" ] && echo "$cpu_old" | sudo -n tee $cpu/scaling_max_freq >/dev/null 2>&1; }
    trap cpu_restore EXIT; trap "exit 143" TERM INT HUP
    [ -n "$cpu_old" ] && echo 1008000 | sudo -n tee $cpu/scaling_max_freq >/dev/null 2>&1
    ./hdpack "$d" build/textures.aether 512 3 build/pack-status >textures.log 2>&1 & pid=$!
    ./setup-ui build/pack-status $pid pack >>setup-ui.log 2>&1; ui=$?
    [ $ui = 2 ] && kill -TERM $pid 2>/dev/null
    wait $pid; todo=$?
    cpu_restore; trap - EXIT TERM INT HUP
    [ $ui = 2 ] && exit 1
  fi
  # not converted (a full card, for example): the game reads the pack as it is
  [ $todo = 0 ] && hd=build/textures.aether
  break
done
[ -f play.log ] && mv -f play.log play.log.old
# on the R36S (RK3326), a lower top clock for the graphics chip while playing (less heat, ~5% faster); put back on exit
gpu=$(ls -d /sys/class/devfreq/*gpu* 2>/dev/null | head -1)
gpu_old=$(tr " " "\n" <"$gpu/available_frequencies" 2>/dev/null | sort -n | tail -1)
gpu_restore() { [ -n "$gpu_old" ] && echo "$gpu_old" | sudo -n tee "$gpu/max_freq" >/dev/null; }
if grep -qa rk3326 /proc/device-tree/compatible && [ "${gpu_old:-0}" -gt 400000000 ]; then trap gpu_restore EXIT; trap "exit 143" TERM INT HUP; echo 400000000 | sudo -n tee "$gpu/max_freq" >/dev/null; fi
BIFROST_GE_THREAD=1 BIFROST_GL_THREAD=1 BIFROST_MULTITEX=1 BIFROST_PRESENT_THREAD=1 BIFROST_FLIP_VBLANKS=auto \
BIFROST_SETTINGS=settings.txt BIFROST_AUDIO_STRETCH=1 BIFROST_HD=$hd "./build/$port_id" --disc "$iso" --image build/image.bin --ms0 save \
  --boot --window --fullscreen --scale 1 --nearest --renderer gpu --controls setup/controls.txt $BIFROST_TEST_ARGS >play.log 2>&1
echo "play_exit=$?" >>play.log
