# shellcheck shell=bash
# Shared by play.sh and setup.sh, from the package root.
# package_id: the release the package is made for (setup/game-id), whose function map and hot list it carries.
# game_ids: the releases it plays, the package's own first. game_id: the one being played, set from the disc found
# (use_disc); until then the package's own.
package_id=UCUS98653
game_title='Chains of Olympus'
port_id=aethercoo
if [ -f setup/game-id ]; then
  read -r package_id <setup/game-id
fi
case "$package_id" in
  UCUS98653) game_ids=(UCUS98653 UCES00842) ;;
  UCUS98737) game_title='Ghost of Sparta'; port_id=aethergos; game_ids=(UCUS98737 UCES01401 UCES01473) ;;
  *) return 1 ;;
esac
game_id=$package_id
# same_file A B: true when the two files hold the same bytes. Some firmware (PAN4ELEC) has no cmp, nor a BusyBox
# with it, so Python, which the setup needs anyway, compares them there.
same_file() {
  if command -v cmp >/dev/null 2>&1; then
    cmp -s -- "$1" "$2"
  elif command -v busybox >/dev/null 2>&1 && busybox --list 2>/dev/null | grep -qx cmp; then
    busybox cmp -s "$1" "$2"
  else
    python3 -I -c 'import os, sys
a, b = sys.argv[1:3]
if os.path.getsize(a) != os.path.getsize(b): sys.exit(1)
with open(a, "rb") as fa, open(b, "rb") as fb:
    while True:
        x = fa.read(1 << 20)
        if x != fb.read(1 << 20): sys.exit(1)
        if not x: sys.exit(0)' "$1" "$2" 2>/dev/null
  fi
}

# the release a game ID names, for the player's messages
game_region() {
  case "$1" in
    UCUS*) echo US ;;
    UCES*) echo European ;;
    *) echo "$1" ;;
  esac
}
# the releases this package plays, for the player's messages: "US (UCUS98737) or European (UCES01401, UCES01473)"
game_releases() {
  local id us='' eu='' s=''
  for id in "${game_ids[@]}"; do case "$id" in UCUS*) us+="${us:+, }$id" ;; *) eu+="${eu:+, }$id" ;; esac; done
  [ -z "$us" ] || s="US ($us)"
  [ -z "$eu" ] || s="${s:+$s or }European ($eu)"
  printf '%s\n' "$s"
}

disc_tool() {
  local dir="$PWD/tools"
  "$dir/lib/ld-linux-aarch64.so.1" --library-path "$dir/lib" "$dir/bin/gow_disc" "$@"
}

# the disc file of a release this package plays; of several, the earliest in game_ids (the US one first)
find_disc() (
  shopt -s nullglob nocaseglob
  local file id best='' rank best_rank=${#game_ids[@]} i
  for file in gamedata/*.iso gamedata/*.chd; do
    id=$(disc_tool --disc "$file" --id 2>/dev/null) || continue
    rank=
    for i in "${!game_ids[@]}"; do [ "${game_ids[$i]}" = "$id" ] && rank=$i; done
    if [ -n "$rank" ] && [ "$rank" -lt "$best_rank" ]; then best=$file; best_rank=$rank; fi
  done
  [ -n "$best" ] || return 1
  printf '%s\n' "$best"
)
# use_disc FILE: game_id becomes the release on that disc (one of game_ids)
use_disc() {
  local id i
  id=$(disc_tool --disc "$1" --id 2>/dev/null) || return 1
  for i in "${game_ids[@]}"; do
    if [ "$i" = "$id" ]; then game_id=$id; return 0; fi
  done
  return 1
}

# what the game in build/ was translated from: the disc file's name, size and time. A different disc (another
# dump, another revision of the game) is translated again, because the translation and its hooks depend on it.
disc_stamp() { local s; s=$(stat -L -c '%s %Y' -- "$1" 2>/dev/null) && printf '%s %s\n' "${1##*/}" "$s"; }

# One launch at a time for this installation: the move of an old install, the setup, the texture conversion and
# the game. The lock is held on fd 8 by the launcher and the programs it starts, so a setup that is still stopping
# keeps it too. Without flock (some BusyBox systems) a folder made with mkdir, holding the launcher's pid.
lock_install() {
  if command -v flock >/dev/null 2>&1; then
    exec 8>>.aether.lock || return 1
    flock -n 8
    return
  fi
  local d=.aether.lock.d pid=
  mkdir "$d" 2>/dev/null || {
    read -r pid <"$d/pid" 2>/dev/null
    # no pid yet: another launcher is making it right now
    [ -n "$pid" ] && ! kill -0 "$pid" 2>/dev/null || return 1
    mv -- "$d" "$d.stale.$$" 2>/dev/null && rm -rf -- "$d.stale.$$"
    mkdir "$d" 2>/dev/null || return 1
  }
  echo $$ >"$d/pid" || { rmdir "$d" 2>/dev/null; return 1; }
  aether_lock_dir=$d
}
unlock_install() {
  [ -z "${aether_lock_dir:-}" ] || rm -rf -- "$aether_lock_dir"
  aether_lock_dir=
}

# --- the move from the old folders ------------------------------------------------------------------------------
# Until December 2026 the folders were called aether-coo and aether-gos (PortMaster's names have no dashes).
# move_old_install moves the player's files from the old folder: the ISOs, texture packs, saves, build cache,
# settings.txt, test-switches.txt and controls.txt. It never overwrites a file: an identical copy at both places
# (an earlier move that was interrupted) is kept once, a different one stays in the old folder. Within one card a
# file or folder is renamed; across cards a file is copied next to its new place, checked, synced, renamed into
# place and only then removed from the old folder. Links are never followed or moved. The old package's own files
# are removed only when they still add up to its VERSION; anything else stays, and so does the old folder.
# Returns 0 when the player's data is all here (an old folder that stays is fine), 1 when some of it is not:
# move.log says what and why. The same state is written to move.log only once.
_mig_fsync() { sync -- "$1" 2>/dev/null || sync; }
_mig_dev() { stat -c %d -- "$1" 2>/dev/null; }
# _mig_note KIND PATH: something that stays in the old folder. KIND "data": the player's data, which blocks the
# launch; else a leftover that does not.
_mig_note() {
  if [ "$1" = data ]; then _mig_bad+=("$2: $3"); else _mig_kept+=("$2"); fi
}
# what a path of the old install is: data (needed by the game), cache (the build folder) or other
_mig_kind() {
  case "${1#"$_mig_old"/}" in
    gamedata/README.txt|textures/README.txt) echo other ;;
    gamedata|gamedata/*|textures|textures/*|save|save/*|settings.txt|test-switches.txt|controls.txt) echo data ;;
    build|build/*) echo cache ;;
    *) echo other ;;
  esac
}
# _mig_file SRC DST: one regular file, DST missing
_mig_file() {
  local src=$1 dst=$2 tmp
  if [ "${AETHER_MIGRATE_COPY:-0}" != 1 ] && [ "$(_mig_dev "${src%/*}")" = "$(_mig_dev "${dst%/*}")" ]; then
    mv -- "$src" "$dst" 2>/dev/null
    # mv's status alone does not prove it: the file must be at its new place and gone from the old one
    if [ -f "$dst" ] && [ ! -e "$src" ] && [ ! -L "$src" ]; then return 0; fi
    _mig_note "$(_mig_kind "$src")" "$src" "could not be moved"
    return 1
  fi
  tmp="${dst%/*}/.aether-migrate.$$.$RANDOM"
  if [ -e "$tmp" ] || [ -L "$tmp" ] || ! cp -- "$src" "$tmp" 2>/dev/null || ! same_file "$src" "$tmp"; then
    rm -f -- "$tmp"
    _mig_note "$(_mig_kind "$src")" "$src" "could not be copied (is the card full?)"
    return 1
  fi
  touch -r "$src" "$tmp" 2>/dev/null
  _mig_fsync "$tmp"
  if [ -e "$dst" ] || [ -L "$dst" ] || ! mv -f -- "$tmp" "$dst" 2>/dev/null || [ -e "$tmp" ] || ! same_file "$src" "$dst"; then
    rm -f -- "$tmp"
    _mig_note "$(_mig_kind "$src")" "$src" "could not be copied"
    return 1
  fi
  _mig_fsync "${dst%/*}"
  rm -f -- "$src"
}
# _mig_entry SRC DST: a file or folder of the old install to its place in the new one, which may exist already
_mig_entry() {
  local src=$1 dst=$2 x
  [ -n "${_mig_pkg[$src]:-}" ] && return 0                    # the old package's own file: dealt with later
  if [ -L "$src" ]; then _mig_note "$(_mig_kind "$src")" "$src" "is a link, which is left alone"; return 0; fi
  if [ -L "$dst" ]; then _mig_note "$(_mig_kind "$src")" "$src" "goes where ${dst#./} is a link"; return 0; fi
  if [ -e "$dst" ] && [ "$src" -ef "$dst" ]; then _mig_note other "$src"; return 0; fi
  if [ -d "$src" ]; then
    if [ ! -e "$dst" ]; then
      if [ "${AETHER_MIGRATE_COPY:-0}" != 1 ] && [ "$(_mig_dev "$src")" = "$(_mig_dev "${dst%/*}")" ]; then
        mv -- "$src" "$dst" 2>/dev/null
        if [ -d "$dst" ] && [ ! -e "$src" ]; then return 0; fi
        [ -e "$src" ] || { _mig_note "$(_mig_kind "$src")" "$src" "could not be moved"; return 1; }
      fi
      [ -d "$dst" ] || mkdir -- "$dst" 2>/dev/null || { _mig_note "$(_mig_kind "$src")" "$src" "could not be made in the new folder"; return 1; }
    elif [ ! -d "$dst" ]; then
      _mig_note "$(_mig_kind "$src")" "$src" "is a folder, ${dst#./} is not"; return 0
    fi
    rm -f -- "$dst"/.aether-migrate.*                         # copies of an interrupted move, never published
    for x in "$src"/*; do _mig_entry "$x" "$dst/${x##*/}"; done
    rmdir -- "$src" 2>/dev/null
    return 0
  fi
  if [ ! -f "$src" ]; then _mig_note "$(_mig_kind "$src")" "$src" "is not a regular file"; return 0; fi
  if [ -e "$dst" ]; then
    # the same file at both places: an earlier move that was cut off before it removed the old one
    if [ -f "$dst" ] && same_file "$src" "$dst"; then rm -f -- "$src"; return 0; fi
    _mig_note "$(_mig_kind "$src")" "$src" "differs from ${dst#./}"
    return 0
  fi
  _mig_file "$src" "$dst"
}
# the old package's own files, when they still add up to its VERSION: printed one per line, else nothing
_mig_package_files() (
  cd -- "$_mig_old" 2>/dev/null && [ -f VERSION ] || exit 0
  local want f sums
  read -r want <VERSION
  # the player's folders are not looked into (their names may be anything), but for the package's two READMEs
  sums=$( { find . \( -path ./save -o -path ./build -o -path ./gamedata -o -path ./textures \) -prune -o -type f ! -name VERSION -print
             for f in ./gamedata/README.txt ./textures/README.txt; do [ -f "$f" ] && echo "$f"; done; } | LC_ALL=C sort |
    while IFS= read -r f; do
      case "$f" in
        ./settings.txt|./test-switches.txt|./controls.txt|./log.txt|./setup.log|./setup-ui.log|./play.log|./play.log.old|./textures.log|./move.log) continue ;;
      esac
      sha256sum "$f" || exit 1
    done) || exit 0
  [ -n "$sums" ] && [ "$(printf '%s\n' "$sums" | sha256sum | cut -c1-16)" = "$want" ] || exit 0
  printf '%s\n' "$sums" | cut -c67-
  echo ./VERSION
)
move_old_install() (
  shopt -s nullglob dotglob
  _mig_old="../${port_id:0:6}-${port_id:6}"
  _mig_bad=() _mig_kept=()
  declare -A _mig_pkg=()
  local x f state
  if [ -L "$_mig_old" ]; then
    [ "$_mig_old" -ef . ] && return 0                          # a link to this very folder
    if [ ! -e "$_mig_old" ]; then
      _mig_kept+=("$_mig_old (a link to nothing)")
    else
      _mig_bad+=("$_mig_old: is a link; move its files to ports/$port_id yourself")
    fi
  elif [ ! -d "$_mig_old" ] || [ "$_mig_old" -ef . ]; then
    return 0
  else
    while IFS= read -r f; do [ -n "$f" ] && _mig_pkg["$_mig_old/${f#./}"]=1; done < <(_mig_package_files)
    rm -f -- ./.aether-migrate.*
    for x in gamedata textures save build; do
      [ -e "$_mig_old/$x" ] || [ -L "$_mig_old/$x" ] || continue
      if [ -L "$x" ] || { [ -e "$x" ] && [ ! -d "$x" ]; }; then
        _mig_note "$(_mig_kind "$_mig_old/$x")" "$_mig_old/$x" "goes where $x is a link or a file"; continue
      fi
      _mig_entry "$_mig_old/$x" "./$x"
    done
    # a settings.txt that is just the package's defaults (made by a launch before the move) gives way to the player's
    if [ -f "$_mig_old/settings.txt" ] && [ ! -L settings.txt ] && [ -f settings.txt ] &&
       same_file settings.txt setup/settings-default.txt && ! same_file settings.txt "$_mig_old/settings.txt"; then
      rm -f settings.txt
    fi
    for x in settings.txt test-switches.txt controls.txt; do
      [ -e "$_mig_old/$x" ] || [ -L "$_mig_old/$x" ] || continue
      _mig_entry "$_mig_old/$x" "./$x"
    done
    if [ ${#_mig_pkg[@]} -gt 0 ] && [ ${#_mig_bad[@]} = 0 ]; then
      for f in "${!_mig_pkg[@]}"; do [ -f "$f" ] && [ ! -L "$f" ] && rm -f -- "$f"; done
      # the logs the old launcher wrote, which it replaced at every launch itself
      for f in log.txt setup.log setup-ui.log play.log play.log.old textures.log move.log; do
        [ -f "$_mig_old/$f" ] && [ ! -L "$_mig_old/$f" ] && rm -f -- "$_mig_old/$f"
      done
    fi
    # empty folders only, deepest first; the old folder itself last
    find "$_mig_old" -depth -type d 2>/dev/null | while IFS= read -r f; do rmdir -- "$f" 2>/dev/null; done
    if [ -e "$_mig_old" ]; then
      for f in "$_mig_old"/*; do _mig_kept+=("$f"); done
      _mig_kept=("${_mig_kept[@]:0:20}")
    fi
  fi
  # the same outcome as last time: nothing new for move.log
  state=$(printf '%s\n' "${_mig_bad[@]}" -- "${_mig_kept[@]}" | cksum)
  if [ "$state" != "$(cat .move-state 2>/dev/null)" ]; then
    {
      echo "$(date '+%F %T' 2>/dev/null) Moving your files from ports/${_mig_old#../} to ports/$port_id"
      [ ${#_mig_bad[@]} = 0 ] || printf 'Not moved: %s\n' "${_mig_bad[@]}"
      if [ -e "$_mig_old" ] || [ -L "$_mig_old" ]; then
        [ ${#_mig_kept[@]} = 0 ] || printf 'Left in the old folder: %s\n' "${_mig_kept[@]}"
        [ ${#_mig_bad[@]} -gt 0 ] || echo "Your files are all in ports/$port_id now. ports/${_mig_old#../} stays because of the files above; you can delete it."
      else
        echo "Done: ports/${_mig_old#../} is removed."
      fi
    } >>move.log 2>&1
    printf '%s\n' "$state" >.move-state 2>/dev/null
  fi
  [ ${#_mig_bad[@]} = 0 ]
)
