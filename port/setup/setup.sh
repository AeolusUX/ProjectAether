#!/bin/bash
# First launch: builds the game's program from the player's own ISO. setup.sh PORT_DIR
# Writes "PERCENT<tab>TEXT" to build/status for the setup screen; "done" or "failed<tab>REASON" at the end.
# Can be stopped at any time: the next run continues with the files that are missing.
port=$1; cd "$port" || exit 1
set -o pipefail
export LC_ALL=C.UTF-8 port
T=$port/tools; B=$port/build; export T B
mkdir -p "$B/src" "$B/obj" || exit 1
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
  [ ${#images[@]} -gt 0 ] && fail "Expected the $(game_releases) version of $game_title."
  [ ${#cso[@]} -gt 0 ] && fail "CSO files do not work yet. Please convert yours to ISO."
  fail "Put your $game_title ISO (US or European) in ports/$port_id/gamedata."
fi
use_disc "$iso" || fail "The ISO could not be read. Is it damaged?"
say "game: $iso ($game_id, $(game_region "$game_id"))"
# a release other than the package's own (the European ones) has no function map or hot list made for it here:
# translate.py finds its functions from the program itself, and every function is built the fast way
ghidra="setup/$package_id.recomp.json" hot=setup/hot-functions.txt
if [ "$game_id" != "$package_id" ]; then
  hot=/dev/null
  say "$(game_region "$game_id") release: its functions are found from its own program (preview, see docs/regions.md)"
fi
[ $gnu_xargs = 1 ] || say "xargs has no -d: building with the shell's own job pool"

# from here on the game in build/ is not a finished one: the version is written again at the very end
rm -f "$B/version" && [ ! -e "$B/version" ] || fail "The build folder cannot be changed. Is the card read-only?"
# the objects stay valid until the translation itself changes: an update of the port only links again
code=$(cat setup/CODE_VERSION) || fail "The package is incomplete: setup/CODE_VERSION is missing."
if [ "$(cat "$B/code-version" 2>/dev/null)" != "$code" ]; then
  rm -rf "$B/src" "$B/obj" "$B/translated" "$B/compiled" "$B/image.bin" "$B/image.size" && mkdir -p "$B/src" "$B/obj" &&
    echo "$code" >"$B/code-version.tmp" && mv -f "$B/code-version.tmp" "$B/code-version" || fail "The build folder could not be prepared. Is the card full?"
fi

# another disc than the one the translation was made from: everything from the translation on is made again
stamp=$(disc_stamp "$iso") || fail "The ISO could not be read. Is it damaged?"
# (a disc file only copied or touched holds the same program: then the translation is kept)
program_sha() { python3 -I -c 'import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest())' "$1"; }
if [ -f "$B/disc" ] && [ "$(cat "$B/disc" 2>/dev/null)" != "$stamp" ] && [ -s "$B/executable" ] && [ -f "$B/translated" ]; then
  status 1 "Checking your game"
  read -r _ was _ <"$B/executable"
  if tool gow_disc --disc "$iso" --decrypt-eboot "$B/check_EBOOT.BIN" >/dev/null && [ "$(program_sha "$B/check_EBOOT.BIN")" = "$was" ]; then
    say "the disc file changed but holds the same program: keeping the translation"
    printf '%s\n' "$stamp" >"$B/disc.tmp" && mv -f "$B/disc.tmp" "$B/disc" || fail "The build folder cannot be changed. Is the card read-only?"
  fi
  rm -f "$B/check_EBOOT.BIN"
fi
if [ -f "$B/disc" ] && [ "$(cat "$B/disc" 2>/dev/null)" != "$stamp" ]; then
  say "another disc than last time: translating again"
  rm -rf "$B/src" "$B/obj" "$B/translated" "$B/compiled" "$B/image.bin" "$B/image.size" "$B/executable" && mkdir -p "$B/src" "$B/obj" ||
    fail "The build folder cannot be changed. Is the card read-only?"
fi

total_files=48
# what translate.py makes (HOT_FILES, COLD_FILES there): the objects the link needs
units=(stubs table module_info)
for ((i = 0; i < 16; i++)); do printf -v u hot_%02d "$i"; units+=("$u"); done
for ((i = 0; i < 32; i++)); do printf -v u cold_%02d "$i"; units+=("$u"); done
# the image the translation made, with the size it had then (installs from before 2026-12-22 have no image.size)
image_ok() {
  local want
  [ -s "$B/image.bin" ] || return 1
  [ -f "$B/image.size" ] || return 0
  read -r want <"$B/image.size" && [ "$(wc -c <"$B/image.bin" | tr -d ' ')" = "$want" ]
}
# a stage's marker is trusted only while what it made is still there; a later stage hangs on the earlier ones
objects_ok() { local u; for u in "${units[@]}"; do [ -s "$B/obj/$u.o" ] || return 1; done; }
sources_ok() {
  local u need=0
  for u in "${units[@]}"; do
    [ -s "$B/obj/$u.o" ] && continue
    [ -s "$B/src/$u.c" ] || return 1
    need=1
  done
  [ $need = 0 ] || [ -s "$B/src/funcs.h" ]
}
if [ -f "$B/translated" ] && { ! image_ok || ! sources_ok || [ ! -f "$B/disc" ]; }; then
  say "the translation's files are incomplete: translating again"
  rm -f "$B/translated" "$B/compiled" || fail "The build folder cannot be changed. Is the card read-only?"
fi
if [ -f "$B/compiled" ] && { [ ! -f "$B/translated" ] || ! objects_ok; }; then
  say "objects are missing: building them again"
  rm -f "$B/compiled" || fail "The build folder cannot be changed. Is the card read-only?"
fi
jobs=3
if [ "$port_id" = aethergos ]; then jobs=2; fi
if [ ! -f "$B/compiled" ]; then
  if [ ! -f "$B/translated" ]; then
    status 2 "Reading the game's program"
    tool gow_disc --disc "$iso" --decrypt-eboot "$B/${game_id}_EBOOT.BIN" || fail "The ISO could not be read. Is it damaged?"
    : >"$B/translate.progress"
    python3 -I setup/translate.py --elf "$B/${game_id}_EBOOT.BIN" --game-id "$game_id" --ghidra "$ghidra" \
      --nids setup/psp_nids.tsv --hot "$hot" --recomp setup/recomp --out "$B/src" --progress "$B/translate.progress" --jobs "$jobs" \
      --executables setup/executables.txt &
    follow "Translating the game" 3 30 $total_files cat "$B/translate.progress" || fail "Translating the game failed."
    [ -s "$B/src/executable.txt" ] && say "program: $(head -n 1 "$B/src/executable.txt")" &&
      mv -f "$B/src/executable.txt" "$B/executable" || fail "Translating the game failed: its program could not be identified."
    printf '%s\n' "$stamp" >"$B/disc.tmp" && mv -f "$B/disc.tmp" "$B/disc" || fail "Could not save the translation's progress. Is the card full?"
    [ -s "$B/src/image.bin" ] || fail "Translating the game failed: its memory image is missing."
    wc -c <"$B/src/image.bin" | tr -d ' ' >"$B/image.size.tmp" && mv -f "$B/image.size.tmp" "$B/image.size" &&
      mv -f "$B/src/image.bin" "$B/image.bin" || fail "Could not save the game image. Is the card full?"
    image_ok && sources_ok || fail "The translated game is incomplete."
    rm -f "$B/${game_id}_EBOOT.BIN"
    sync
    : >"$B/translated" || fail "Could not save the translation's progress. Is the card full?"
    say "translated"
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
  objects_ok || fail "Building the game failed: objects are missing."
  sync
  : >"$B/compiled" || fail "Could not save the build's progress. Is the card full?"
  rm -rf "$B/src" "$B/translate.progress"
fi

status 97 "Putting it together"
(cd runtime && tool ld.bfd -o "$B/$port_id.tmp" $(sed "s#@GAME@#$B/obj/*.o#" link.rsp)) || fail "Putting the game together failed."
chmod +x "$B/$port_id.tmp" && mv -f "$B/$port_id.tmp" "$B/$port_id" || fail "The game could not be saved. Is the card full?"
image_ok || fail "The game image is missing."
# the version last, and only once the rest is on the card: play.sh starts the game only when it matches
sync
cp VERSION "$B/version.tmp" && same_file VERSION "$B/version.tmp" && mv -f "$B/version.tmp" "$B/version" ||
  fail "The game could not be saved. Is the card full?"
sync
say "ready"
status done "Ready"
