#!/bin/bash
# The move from the old aether-coo / aether-gos folders (port/setup/game.sh move_old_install) and the launcher's
# handling of it (port/launcher/play.sh), on disposable fixtures only.
#   XDEV_DIR: a folder whose subfolder aethercoo is a separate mount (a real cross-device move)
#   SMALL_DIR: the same with a mount too small for the fixture's ISO (a real ENOSPC)
#   CI_DIR: a folder on a case-insensitive file system (vfat or exfat), mounted for the test
set -u
source "$(dirname "$0")/../lib.sh"
W=$(mktemp -d)
trap 'chmod -R u+w "$W" 2>/dev/null; rm -rf "$W"' EXIT

# a package folder as package.sh makes it, with stand-in program files; FLAVOUR changes them (an older package)
make_package() {
  local d=$1 g=$2 flavour=${3:-new} id
  [ "$g" = gos ] && id=UCUS98737 || id=UCUS98653
  mkdir -p "$d"/{setup,lib,tools/bin,gamedata,textures,licenses}
  cp "$REPO/port/setup/game.sh" "$REPO/port/launcher/settings-default.txt" "$d/setup/"
  cp "$REPO/port/launcher/play.sh" "$d/"
  echo "$id" >"$d/setup/game-id"
  echo "Put your own ISO ($id) in this folder. ($flavour)" >"$d/gamedata/README.txt"
  echo "HD textures for $id ($flavour)" >"$d/textures/README.txt"
  echo "$flavour" >"$d/tools/bin/cc1"; echo "lib $flavour" >"$d/lib/libSDL3.so.0"; echo licence >"$d/licenses/a.txt"
  (cd "$d" && find . -type f ! -name VERSION | LC_ALL=C sort | xargs sha256sum | sha256sum | cut -c1-16 >"$W/v.tmp" && mv "$W/v.tmp" VERSION)
}
# the player's data in an old install
fill_old() {
  local o=$1
  rand_file "$o/gamedata/God of War.iso" 4096
  rand_file "$o/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN" 2048
  rand_file "$o/save/PSP/SAVEDATA/UCUS98653DATA00/ICON0.PNG" 512
  rand_file "$o/save/..hidden" 64; rand_file "$o/save/.hidden" 64
  rand_file "$o/save/my save.bin" 64; rand_file "$o/save/-dash.bin" 64; rand_file "$o/save/$(printf 'new\nline').bin" 64
  mkdir -p "$o/save/empty folder"
  rand_file "$o/textures/UCUS98653/textures.ini" 128; rand_file "$o/textures/UCUS98653/new/a.png" 256
  rand_file "$o/build/textures.aether" 1024
  printf 'show_fps=on\nshadows=on\n' >"$o/settings.txt"
  echo BIFROST_AFFINITY=1 >"$o/test-switches.txt"
  echo 'cross=a' >"$o/controls.txt"
  echo 'old log' >"$o/play.log"; echo 'old log' >"$o/setup.log"
}
# ports/aether-XXX next to ports/aethercoo: PORTS GAME [old flavour]
fixture() {
  local p=$1 g=$2 id=coo
  [ "$g" = gos ] && id=gos
  mkdir -p "$p"
  make_package "$p/aether$id" "$g"
  make_package "$p/aether-$id" "$g" old
  fill_old "$p/aether-$id"
}
migrate() { (cd "$1" && source setup/game.sh && move_old_install) >/dev/null 2>&1; }
user_sig() (  # the player's files of an old install, wherever they are now
  cd "$1" && for f in gamedata/'God of War.iso' save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN save/..hidden save/.hidden \
    'save/my save.bin' save/-dash.bin "save/$(printf 'new\nline').bin" textures/UCUS98653/new/a.png build/textures.aether \
    settings.txt test-switches.txt controls.txt; do printf '%s %s\n' "$f" "$(sha256sum <"$f" | cut -c1-16)"; done
)

for g in coo gos; do
  t_begin "basic-$g"
  P=$W/basic-$g; fixture "$P" $g
  N=$P/aether$g; O=$P/aether-$g
  before=$(user_sig "$O")
  readme=$(cat "$N/gamedata/README.txt")
  migrate "$N"; check "first run succeeds" test $? = 0
  check "the player's files are all moved, unchanged" test "$(user_sig "$N")" = "$before"
  check "the verified old package and its folder are gone" test ! -e "$O"
  check "the new package's README stays" test "$(cat "$N/gamedata/README.txt")" = "$readme"
  check "an empty folder is kept" test -d "$N/save/empty folder"
  sig=$(tree_sig "$N"); log=$(wc -l <"$N/move.log")
  migrate "$N"; check "second run succeeds" test $? = 0
  check "second run changes nothing" test "$(tree_sig "$N")" = "$sig"
  check "second run writes no more log" test "$(wc -l <"$N/move.log")" = "$log"
done

t_begin "unknown-files"
P=$W/unknown; fixture "$P" coo; N=$P/aethercoo; O=$P/aether-coo
echo "my own notes" >"$O/gamedata/README.txt"     # a custom README: the old package no longer matches its VERSION
rand_file "$O/screenshots/shot1.png" 100; rand_file "$O/save.bak/DATA.BIN" 100; rand_file "$O/backup.zip" 100
before=$(user_sig "$O")
migrate "$N"; check "succeeds: nothing in the way of the game" test $? = 0
check "the player's files are moved" test "$(user_sig "$N")" = "$before"
check "the custom README stays in the old folder" test "$(cat "$O/gamedata/README.txt")" = "my own notes"
check "screenshots, backups and the unverified package stay" test -f "$O/screenshots/shot1.png" -a -f "$O/save.bak/DATA.BIN" -a -f "$O/backup.zip" -a -f "$O/tools/bin/cc1"
check "move.log says the old folder can be deleted" grep -q "you can delete it" "$N/move.log"
log=$(wc -l <"$N/move.log"); osig=$(tree_sig "$O")
for i in 1 2 3 4; do migrate "$N" || t_bad "repeat run $i failed"; done
check "repeated launches do not grow move.log" test "$(wc -l <"$N/move.log")" = "$log"
check "repeated launches leave the old folder alone" test "$(tree_sig "$O")" = "$osig"

t_begin "conflicts"
P=$W/conflict; fixture "$P" coo; N=$P/aethercoo; O=$P/aether-coo
mkdir -p "$N/save/PSP/SAVEDATA/UCUS98653DATA00"; echo "a newer save" >"$N/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN"
cp "$N/setup/settings-default.txt" "$N/settings.txt"   # made by an older launcher before the move
echo 'cross=b' >"$N/controls.txt"
olds=$(sha256sum <"$O/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN"); oldset=$(cat "$O/settings.txt")
migrate "$N"; check "a differing save blocks: status 1" test $? = 1
check "both saves survive" test "$(cat "$N/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN")" = "a newer save" -a "$(sha256sum <"$O/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN")" = "$olds"
check "default settings.txt gives way to the player's" test "$(cat "$N/settings.txt")" = "$oldset"
check "both controls.txt survive" test "$(cat "$N/controls.txt")" = cross=b -a "$(cat "$O/controls.txt")" = cross=a
check "move.log names the conflict" grep -q 'DATA.BIN: differs' "$N/move.log"
check "the old package is not removed while data is left" test -f "$O/tools/bin/cc1"
sig=$(tree_sig "$P"); log=$(wc -l <"$N/move.log")
migrate "$N"; check "second run still blocks" test $? = 1
check "second run changes nothing and logs nothing" test "$(tree_sig "$P")" = "$sig" -a "$(wc -l <"$N/move.log")" = "$log"
rm "$O/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN" "$O/controls.txt"
migrate "$N"; check "once the player resolves them, the move finishes" test $? = 0 -a ! -e "$O"

t_begin "interrupted"
P=$W/interrupted; fixture "$P" coo; N=$P/aethercoo; O=$P/aether-coo
mkdir -p "$N/save/PSP/SAVEDATA/UCUS98653DATA00"
cp "$O/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN" "$N/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN"   # published, not yet removed
echo partial >"$N/save/PSP/SAVEDATA/UCUS98653DATA00/.aether-migrate.123.456"                         # cut off before publication
before=$(user_sig "$O")
migrate "$N"; check "an interrupted move finishes" test $? = 0
check "identical copy kept once, data intact" test "$(user_sig "$N")" = "$before" -a ! -e "$O"
check "the unpublished staging copy is removed" test ! -e "$N/save/PSP/SAVEDATA/UCUS98653DATA00/.aether-migrate.123.456"

t_begin "links"
P=$W/links; fixture "$P" coo; N=$P/aethercoo; O=$P/aether-coo
mkdir -p "$W/elsewhere"; echo keep >"$W/elsewhere/target.bin"
ln -s "$W/elsewhere/target.bin" "$O/save/link.bin"; ln -s /nonexistent/x "$O/save/dangling.bin"
mkdir -p "$O/gamedata/links"; ln -s "$W/elsewhere/target.bin" "$O/gamedata/links/l.bin"
mkdir -p "$N/save"   # an existing save folder: the old one is merged file by file
migrate "$N"; check "links in the player's data block (status 1)" test $? = 1
check "the links stay where they were, unfollowed" test -L "$O/save/link.bin" -a -L "$O/save/dangling.bin" -a "$(cat "$W/elsewhere/target.bin")" = keep
check "no link was moved" test ! -e "$N/save/link.bin" -a ! -L "$N/save/dangling.bin"
check "a folder renamed whole keeps its link as it was" test "$(readlink "$N/gamedata/links/l.bin")" = "$W/elsewhere/target.bin"
P=$W/links2; fixture "$P" coo; N=$P/aethercoo; O=$P/aether-coo
mkdir -p "$W/isos"; rand_file "$W/isos/game.iso" 100; rm -rf "$O/gamedata"; ln -s "$W/isos" "$O/gamedata"
migrate "$N"; check "a linked gamedata folder is refused" test $? = 1
check "its target is untouched" test -f "$W/isos/game.iso" -a -L "$O/gamedata"
P=$W/links3; mkdir -p "$P" "$W/realold"; make_package "$P/aethercoo" coo; fill_old "$W/realold"; ln -s "$W/realold" "$P/aether-coo"
s0=$(tree_sig "$W/realold")
migrate "$P/aethercoo"; check "a linked old folder is refused" test $? = 1
check "nothing in it is touched" test "$(tree_sig "$W/realold")" = "$s0"
check "settings are not made before the player decides" test ! -e "$P/aethercoo/settings.txt"
rm "$P/aether-coo"; ln -s /nonexistent/old "$P/aether-coo"
migrate "$P/aethercoo"; check "a dangling old-folder link does not block" test $? = 0
check "and is kept" test -L "$P/aether-coo"
rm "$P/aether-coo"; ln -s aethercoo "$P/aether-coo"
migrate "$P/aethercoo"; check "a link to the new folder itself is ignored" test $? = 0 -a -L "$P/aether-coo"
P=$W/links4; fixture "$P" coo; N=$P/aethercoo; mkdir -p "$W/savelink"; ln -s "$W/savelink" "$N/save"
migrate "$N"; check "a linked destination save folder is refused" test $? = 1 -a -z "$(ls -A "$W/savelink")"

t_begin "copy-across-cards (simulated: AETHER_MIGRATE_COPY=1)"
P=$W/copy; fixture "$P" coo; N=$P/aethercoo; O=$P/aether-coo
before=$(user_sig "$O")
(cd "$N" && source setup/game.sh && AETHER_MIGRATE_COPY=1 move_old_install) >/dev/null 2>&1
check "copies succeed" test $? = 0
check "data intact, old folder gone" test "$(user_sig "$N")" = "$before" -a ! -e "$O"
check "no staging copies left" test -z "$(find "$N" -name '.aether-migrate.*')"

if [ -n "${XDEV_DIR:-}" ] && [ -d "$XDEV_DIR/aethercoo" ]; then
  t_begin "cross-device (real mount)"
  P=$XDEV_DIR; make_package "$P/aethercoo" coo; make_package "$P/aether-coo" coo old; fill_old "$P/aether-coo"
  check "really two file systems" test "$(stat -c %d "$P/aethercoo")" != "$(stat -c %d "$P/aether-coo")"
  before=$(user_sig "$P/aether-coo")
  migrate "$P/aethercoo"; check "the move across mounts succeeds" test $? = 0
  check "data intact" test "$(user_sig "$P/aethercoo")" = "$before" -a ! -e "$P/aether-coo"
  check "no staging copies left" test -z "$(find "$P/aethercoo" -name '.aether-migrate.*')"
else echo "skip cross-device (real mount): XDEV_DIR not set"; fi

if [ -n "${SMALL_DIR:-}" ] && [ -d "$SMALL_DIR/aethercoo" ]; then
  t_begin "card full (real ENOSPC)"
  P=$SMALL_DIR; make_package "$P/aethercoo" coo; make_package "$P/aether-coo" coo old; fill_old "$P/aether-coo"
  rand_file "$P/aether-coo/gamedata/God of War.iso" $((3 << 20))
  iso=$(sha256sum <"$P/aether-coo/gamedata/God of War.iso")
  migrate "$P/aethercoo"; check "a full card blocks (status 1)" test $? = 1
  check "the ISO is intact in the old folder" test "$(sha256sum <"$P/aether-coo/gamedata/God of War.iso")" = "$iso"
  check "no partial ISO or staging copy in the new one" test ! -e "$P/aethercoo/gamedata/God of War.iso" -a -z "$(find "$P/aethercoo" -name '.aether-migrate.*')"
  check "move.log says why" grep -q 'could not be copied' "$P/aethercoo/move.log"
else echo "skip card full (real ENOSPC): SMALL_DIR not set"; fi

if [ "$(id -u)" != 0 ]; then
  t_begin "permission"
  P=$W/perm; fixture "$P" coo; N=$P/aethercoo; O=$P/aether-coo
  mkdir -p "$N/save/PSP"; chmod 555 "$N/save/PSP"
  migrate "$N"; check "an unwritable destination blocks" test $? = 1
  check "the save stays in the old folder" test -f "$O/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN"
  chmod 755 "$N/save/PSP"
else echo "skip permission: running as root"; fi

if [ -n "${CI_DIR:-}" ] && [ -d "$CI_DIR" ]; then
  t_begin "case-insensitive card (real $(stat -f -c %T "$CI_DIR" 2>/dev/null))"
  make_package "$CI_DIR/aethercoo" coo; make_package "$CI_DIR/aether-coo" coo old; fill_old "$CI_DIR/aether-coo"
  mkdir -p "$CI_DIR/aethercoo/save"
  echo lower >"$CI_DIR/aethercoo/save/data.bin"; echo upper >"$CI_DIR/aether-coo/save/DATA.bin"
  echo other >"$CI_DIR/aethercoo/save/other.bin"; echo other >"$CI_DIR/aether-coo/save/OTHER.bin"
  migrate "$CI_DIR/aethercoo"; check "a case-only name clash that differs blocks" test $? = 1
  check "both spellings survive" test "$(cat "$CI_DIR/aethercoo/save/data.bin")" = lower -a "$(cat "$CI_DIR/aether-coo/save/DATA.bin")" = upper
  check "a case-only clash with the same content is kept once" test ! -e "$CI_DIR/aether-coo/save/OTHER.bin" -a "$(cat "$CI_DIR/aethercoo/save/other.bin")" = other
  rm -rf "$CI_DIR/aethercoo" "$CI_DIR/aether-coo"
else echo "skip case-insensitive card: CI_DIR not set"; fi

t_begin "lock"
P=$W/lock; make_package "$P/aethercoo" coo; N=$P/aethercoo
if command -v flock >/dev/null; then
  (cd "$N" && source setup/game.sh && lock_install && sleep 3) & holder=$!; sleep 1
  (cd "$N" && source setup/game.sh && lock_install); check "flock: a second launch is refused while one runs" test $? = 1
  wait $holder
  (cd "$N" && source setup/game.sh && lock_install); check "flock: free again once it ends" test $? = 0
fi
NOFLOCK=$W/noflock-bin; mkdir -p "$NOFLOCK"
for c in $(compgen -c | sort -u); do p=$(command -v "$c" 2>/dev/null) || continue; case "$p" in /*) [ "$c" = flock ] || ln -sf "$p" "$NOFLOCK/$c" 2>/dev/null ;; esac; done
PATH=$NOFLOCK bash -c 'cd "$1" && source setup/game.sh && lock_install && sleep 3' _ "$N" & holder=$!; sleep 1
(cd "$N" && PATH=$NOFLOCK && source setup/game.sh && lock_install); check "mkdir lock: a second launch is refused" test $? = 1
wait $holder
check "mkdir lock: a dead launcher's lock is taken over" bash -c "cd '$N' && PATH='$NOFLOCK' && source setup/game.sh && lock_install && unlock_install && test ! -e .aether.lock.d"

# --- the launcher: nothing is made before the move has worked ---------------------------------------------------
stub_launcher() {  # a setup-ui that notes what it shows, a setup that does nothing
  local n=$1
  printf '#!/bin/sh\n[ -f "$1" ] && cat "$1" >>"$(dirname "$0")/ui-shown.txt"\nsleep "${UI_SLEEP:-0}"\nexit 1\n' >"$n/setup-ui"
  printf '#!/bin/sh\nexit 1\n' >"$n/setup/setup.sh"
  chmod +x "$n/setup-ui"
}
t_begin "launcher"
P=$W/launch; fixture "$P" coo; N=$P/aethercoo; O=$P/aether-coo; stub_launcher "$N"
mkdir -p "$N/save/PSP/SAVEDATA/UCUS98653DATA00"; echo "a newer save" >"$N/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN"
bash "$N/play.sh" >/dev/null 2>"$W/err"; check "a conflict stops the launch" test $? = 1
check "the screen shows the reason" grep -q "move.log" "$N/ui-shown.txt"
check "and stderr too" grep -q "move.log" "$W/err"
check "settings.txt is the player's, never the defaults" test "$(cat "$N/settings.txt")" = "$(printf 'show_fps=on\nshadows=on')"
check "the gamedata folder was moved, not made empty" test -f "$N/gamedata/God of War.iso"
rm "$O/save/PSP/SAVEDATA/UCUS98653DATA00/DATA.BIN"; rm -f "$N/ui-shown.txt"
bash "$N/play.sh" >/dev/null 2>&1
check "once resolved: the player's settings are in place" test "$(cat "$N/settings.txt")" = "$(printf 'show_fps=on\nshadows=on')"
check "and the move error is not shown" bash -c "! grep -q move.log '$N/ui-shown.txt' 2>/dev/null"
P=$W/launch2; mkdir -p "$P"; make_package "$P/aethercoo" coo; N=$P/aethercoo; stub_launcher "$N"
ln -s "$W/nowhere/settings.txt" "$N/settings.txt"
bash "$N/play.sh" >/dev/null 2>&1
check "a dangling settings.txt link is not followed" test ! -e "$W/nowhere"
rm "$N/settings.txt"; bash "$N/play.sh" >/dev/null 2>&1
check "a fresh install gets the default settings" same "$N/settings.txt" "$N/setup/settings-default.txt"
check "and its folders" test -d "$N/save" -a -d "$N/build" -a -d "$N/textures" -a -d "$N/gamedata"
rm -rf "$N/build"; ln -s /nonexistent/build "$N/build"; rm -f "$N/ui-shown.txt"
bash "$N/play.sh" >/dev/null 2>&1; check "a build folder that cannot be made is reported" test $? = 1
check "on the screen" grep -q "build could not be made" "$N/ui-shown.txt"
rm "$N/build"
(cd "$N" && UI_SLEEP=3 bash play.sh >/dev/null 2>&1) & first=$!; sleep 1
bash "$N/play.sh" >/dev/null 2>"$W/err2"; check "a second launch while one runs is refused" test $? = 1
check "with a message" grep -q "already running" "$W/err2"
wait $first
# Select + Start during the setup: every process of it is gone before the launcher returns
printf '#!/bin/bash\nsleep 300 & sleep 300 & echo "$!" >"$1/child.pid"\nwait\n' >"$N/setup/setup.sh"
printf '#!/bin/sh\nsleep 1\nexit 2\n' >"$N/setup-ui"
bash "$N/play.sh" >/dev/null 2>&1; st=$?
child=$(cat "$N/child.pid" 2>/dev/null)
check "a stopped setup ends the launch" test $st = 1
check "and none of its processes is left" test -n "$child" -a ! -d "/proc/$child"

t_end
