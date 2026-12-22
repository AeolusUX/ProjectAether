#!/bin/bash
# First launch: builds the game's program from the player's own ISO. setup.sh PORT_DIR
# Writes "PERCENT<tab>TEXT" to build/status for the setup screen; "done" or "failed<tab>REASON" at the end.
# Can be stopped at any time: the next run continues with the files that are missing.
port=$1; cd "$port" || exit 1
set -o pipefail
export LC_ALL=C.UTF-8 port
T=$port/tools; B=$port/build; export T B
mkdir -p "$B/src" "$B/obj"
status() { printf '%s\t%s\n' "$1" "$2" >"$B/status.tmp" && mv -f "$B/status.tmp" "$B/status"; }
fail() { echo "FAILED: $1"; status failed "$1"; exit 1; }
tool() { local t=$1; shift; "$T/lib/ld-linux-aarch64.so.1" --library-path "$T/lib" "$T/bin/$t" "$@"; }
export -f tool
SECONDS=0
say() { echo "[$SECONDS s] $*"; }

# follow TEXT FROM TO TOTAL COUNT_COMMAND: runs until the background job $! ends, moving the percentage on
follow() {
  local job=$! text=$1 from=$2 to=$3 total=$4 n; shift 4
  while kill -0 $job 2>/dev/null; do
    n=$("$@" | wc -l); status $((from + (to - from) * n / total)) "$text"; sleep 1
  done
  wait $job
}
count() { ls "$B/obj" 2>/dev/null | grep "^$1_.*\.o$"; }
# pool N FUNCTION: FUNCTION on each line of stdin, N at a time; fails when one of them fails.
# For BusyBox's xargs, which has no -d (muOS may have it); GNU xargs (dArkOS, KNULLI) builds as before.
pool() {
  local n=$1 fn=$2 f p st=0 pids=()
  while IFS= read -r f; do
    "$fn" "$f" & pids+=($!)
    if [ ${#pids[@]} -ge "$n" ]; then wait "${pids[0]}" || st=1; pids=("${pids[@]:1}"); fi
  done
  for p in "${pids[@]}"; do wait "$p" || st=1; done
  return $st
}
gnu_xargs=0
printf 'x\n' | xargs -d '\n' -P 2 -I{} true {} 2>/dev/null && gnu_xargs=1

status 0 "Looking for your game"
free=$(df -Pm "$port" | awk 'NR==2 {print $4}')
[ "$free" -ge 250 ] || fail "Not enough free space: 250 MB are needed, $free MB are free."
command -v python3 >/dev/null || fail "Python 3 is missing on this system."
source setup/game.sh || fail "Unknown package game ID."
iso=$(find_disc)
if [ -z "$iso" ]; then
  shopt -s nullglob nocaseglob
  images=(gamedata/*.iso gamedata/*.chd)
  cso=(gamedata/*.cso)
  [ ${#images[@]} -gt 0 ] && fail "Expected the US version of $game_title ($game_id)."
  [ ${#cso[@]} -gt 0 ] && fail "CSO files do not work yet. Please convert yours to ISO."
  fail "Put your $game_title ISO (US) in ports/$port_id/gamedata."
fi
say "game: $iso"
[ $gnu_xargs = 1 ] || say "xargs has no -d: building with the shell's own job pool"

# the objects stay valid until the translation itself changes: an update of the port only links again
code=$(cat setup/CODE_VERSION)
if [ "$(cat "$B/code-version" 2>/dev/null)" != "$code" ]; then
  rm -rf "$B/src" "$B/obj" "$B/translated" "$B/compiled" "$B/image.bin"; mkdir -p "$B/src" "$B/obj"
  echo "$code" >"$B/code-version"
fi

total_files=48
jobs=3
if [ "$game_id" = UCUS98737 ]; then jobs=2; fi
if [ ! -f "$B/compiled" ]; then
  if [ ! -f "$B/translated" ]; then
    status 2 "Reading the game's program"
    tool gow_disc --disc "$iso" --decrypt-eboot "$B/${game_id}_EBOOT.BIN" || fail "The ISO could not be read. Is it damaged?"
    : >"$B/translate.progress"
    python3 -I setup/translate.py --elf "$B/${game_id}_EBOOT.BIN" --game-id "$game_id" --ghidra "setup/$game_id.recomp.json" \
      --nids setup/psp_nids.tsv --hot setup/hot-functions.txt --recomp setup/recomp --out "$B/src" --progress "$B/translate.progress" --jobs "$jobs" &
    follow "Translating the game" 3 30 $total_files cat "$B/translate.progress" || fail "Translating the game failed."
    mv -f "$B/src/image.bin" "$B/image.bin"; rm -f "$B/${game_id}_EBOOT.BIN"
    touch "$B/translated"; say "translated"
  fi
  fast() { # everything but the busiest functions
    b=$(basename "$1" .c); [ -f "$B/obj/$b.o" ] && return
    tool tcc -nostdinc -c -I setup/include-tcc -I setup/include -I "$B/src" "$1" -o "$B/obj/$b.tmp" && mv -f "$B/obj/$b.tmp" "$B/obj/$b.o"
  }
  full() { # the busiest functions, fully optimised
    b=$(basename "$1" .c); [ -f "$B/obj/$b.o" ] && return
    tool cc1 -quiet -nostdinc -std=c11 -O1 -mcpu=cortex-a35 -fno-strict-aliasing -ffp-contract=off -fno-pie -w \
      -I setup/include-gcc -I setup/include -I "$B/src" "$1" -o "$B/obj/$b.s" &&
      tool as "$B/obj/$b.s" -o "$B/obj/$b.tmp" && rm -f "$B/obj/$b.s" && mv -f "$B/obj/$b.tmp" "$B/obj/$b.o"
  }
  export -f fast full
  if [ $gnu_xargs = 1 ]; then
    ls "$B"/src/cold_*.c "$B/src/stubs.c" "$B/src/table.c" "$B/src/module_info.c" | xargs -d '\n' -P "$jobs" -I{} bash -c 'fast "$1"' _ {} &
  else
    ls "$B"/src/cold_*.c "$B/src/stubs.c" "$B/src/table.c" "$B/src/module_info.c" | pool "$jobs" fast &
  fi
  follow "Building the game (1 of 2)" 30 35 32 count cold || fail "Building the game failed."
  say "fast part built"
  # three at a time: kinder to the chip's temperature and to memory than all four cores
  if [ $gnu_xargs = 1 ]; then
    ls -S "$B"/src/hot_*.c | xargs -d '\n' -P "$jobs" -I{} bash -c 'full "$1"' _ {} &
  else
    ls -S "$B"/src/hot_*.c | pool "$jobs" full &
  fi
  follow "Building the game (2 of 2)" 35 97 16 count hot || fail "Building the game failed."
  say "optimised part built"
  touch "$B/compiled"; rm -rf "$B/src" "$B/translate.progress"
fi

status 97 "Putting it together"
(cd runtime && tool ld.bfd -o "$B/$port_id.tmp" $(sed "s#@GAME@#$B/obj/*.o#" link.rsp)) || fail "Putting the game together failed."
chmod +x "$B/$port_id.tmp" && mv -f "$B/$port_id.tmp" "$B/$port_id" && cp VERSION "$B/version" || fail "The game could not be saved. Is the card full?"
sync
say "ready"
status done "Ready"
