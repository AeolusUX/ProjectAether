# shellcheck shell=bash
# Shared by play.sh and setup.sh, from the package root.
game_id=UCUS98653
game_title='Chains of Olympus'
port_id=aethercoo
if [ -f setup/game-id ]; then
  read -r game_id <setup/game-id
fi
case "$game_id" in
  UCUS98653) ;;
  UCUS98737) game_title='Ghost of Sparta'; port_id=aethergos ;;
  *) return 1 ;;
esac

disc_tool() {
  local dir="$PWD/tools"
  "$dir/lib/ld-linux-aarch64.so.1" --library-path "$dir/lib" "$dir/bin/gow_disc" "$@"
}

find_disc() (
  shopt -s nullglob nocaseglob
  local file
  for file in gamedata/*.iso gamedata/*.chd; do
    if [ "$(disc_tool --disc "$file" --id 2>/dev/null)" = "$game_id" ]; then
      printf '%s\n' "$file"
      return 0
    fi
  done
  return 1
)

# Until December 2026 the folders were called aether-coo and aether-gos. PortMaster's names have
# no dashes. move_old_install moves the player's files from the old folder once, then removes it.
move_old_install() (
  local old="../${port_id:0:6}-${port_id:6}" d x left=
  [ -d "$old" ] && [ "$old" != ../ ] || return 0
  exec >>move.log 2>&1
  echo "Moving your files from ports/${old#../} to ports/$port_id"
  for d in gamedata textures save build; do
    [ -d "$old/$d" ] || continue
    mkdir -p "$d"
    for x in "$old/$d"/* "$old/$d"/.[!.]*; do
      [ -e "$x" ] || continue
      mv -n "$x" "$d/" 2>/dev/null
      # still there: a file of the same name (the package's README.txt) or a failed move
      [ -e "$x" ] && [ "${x##*/}" != README.txt ] && left="$left ${x#../}"
    done
  done
  for x in settings.txt test-switches.txt; do
    [ -f "$old/$x" ] && { mv -n "$old/$x" . 2>/dev/null; [ -e "$old/$x" ] && left="$left ${old#../}/$x"; }
  done
  if [ -n "$left" ]; then echo "Not moved, so ports/${old#../} stays:$left"; return 1; fi
  rm -rf -- "$old"
)
