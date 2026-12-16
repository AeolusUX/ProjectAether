# Shared by play.sh and setup.sh, from the package root.
game_id=UCUS98653
game_title='Chains of Olympus'
port_id=aether-coo
if [ -f setup/game-id ]; then
  read -r game_id <setup/game-id
fi
case "$game_id" in
  UCUS98653) ;;
  UCUS98737) game_title='Ghost of Sparta'; port_id=aether-gos ;;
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
