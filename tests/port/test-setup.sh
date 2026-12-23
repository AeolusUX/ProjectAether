#!/bin/bash
# port/setup/setup.sh's stages (translate, compile, link, version) with stand-in tools: no game data, no compiler.
# The stand-in loader runs "tool NAME ..." as a script; FAKE_FAIL=NAME makes that tool fail.
set -u
source "$(dirname "$0")/../lib.sh"
command -v python3 >/dev/null || { echo "skip test-setup: python3 is missing"; exit 0; }
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT

make_setup_package() {
  local d=$1
  mkdir -p "$d"/{setup,tools/lib,tools/bin,runtime,gamedata,build}
  cp "$REPO/port/setup/setup.sh" "$REPO/port/setup/game.sh" "$d/setup/"
  echo UCUS98653 >"$d/setup/game-id"; echo code1 >"$d/setup/CODE_VERSION"; : >"$d/setup/hot-functions.txt"
  echo "version-$RANDOM" >"$d/VERSION"
  head -c 2048 /dev/urandom >"$d/gamedata/game.iso"
  echo '@GAME@' >"$d/runtime/link.rsp"
  for t in gow_disc tcc cc1 as ld.bfd; do : >"$d/tools/bin/$t"; done
  # the stand-in loader: --library-path DIR TOOL ARGS
  cat >"$d/tools/lib/ld-linux-aarch64.so.1" <<'SH'
#!/bin/bash
shift 2; t=${1##*/}; shift
echo "$t" >>"$FAKE_LOG"
[ "${FAKE_FAIL:-}" = "$t" ] && exit 1
if [ "$t" = gow_disc ]; then
  # the "program" on a stand-in disc is the disc file's content
  # the disc's ID: FILE.id next to a stand-in disc, else the package's own
  case "$*" in *--id*) cat "$2.id" 2>/dev/null || cat setup/game-id ;; *--decrypt-eboot*) cat "$2" >"${@: -1}" ;; esac
  exit 0
fi
out=; for ((i = 1; i <= $#; i++)); do [ "${!i}" = -o ] && { j=$((i + 1)); out=${!j}; }; done
[ -n "$out" ] && echo "made by $t" >"$out"
SH
  chmod +x "$d/tools/lib/ld-linux-aarch64.so.1"
  cat >"$d/setup/translate.py" <<'PY'
import hashlib, os, sys, time
a = sys.argv; out = a[a.index("--out") + 1]; prog = a[a.index("--progress") + 1]
assert a[a.index("--executables") + 1] == "setup/executables.txt"
os.makedirs(out, exist_ok=True)
open(os.environ["FAKE_LOG"], "a").write("translate\n")
arg = lambda k: a[a.index(k) + 1]  # noqa: E731
open(os.environ["FAKE_LOG"], "a").write(f"translate-args {arg('--game-id')} {arg('--ghidra')} {arg('--hot')} {arg('--elf').rsplit('/', 1)[-1]}\n")
def put(n, s):
    open(os.path.join(out, n + ".tmp"), "w").write(s); os.replace(os.path.join(out, n + ".tmp"), os.path.join(out, n))
for n in ("funcs.h", "stubs.c", "table.c", "module_info.c"): put(n, "x\n")
names = [f"hot_{k:02d}.c" for k in range(16)] + [f"cold_{k:02d}.c" for k in range(32)]
for i, n in enumerate(names):
    put(n, "x\n")
    open(prog, "a").write(n + "\n")
    if i == 20 and os.environ.get("FAKE_TRANSLATE_SLEEP"): time.sleep(float(os.environ["FAKE_TRANSLATE_SLEEP"]))
open(os.path.join(out, "image.bin"), "wb").write(b"\1" * 4096)
sha = hashlib.sha256(open(a[a.index("--elf") + 1], "rb").read()).hexdigest()
put("executable.txt", f"{arg('--game-id')} {sha} unknown\n")
PY
  : >"$d/setup/executables.txt"
}
run_setup() { (cd "$1" && FAKE_LOG=$1/tools.log bash setup/setup.sh "$1" >"$1/setup.log" 2>&1); }
count() { grep -cx "$2" "$1/tools.log" 2>/dev/null || true; }
ready() { cmp -s "$1/VERSION" "$1/build/version" && [ -x "$1/build/aethercoo" ] && [ -s "$1/build/image.bin" ]; }

t_begin "fresh"
P=$W/fresh; make_setup_package "$P"
run_setup "$P"; check "setup succeeds" test $? = 0
check "the game is ready and the version written" ready "$P"
check "the status says done" grep -q '^done' "$P/build/status"
check "image.size is recorded" test "$(cat "$P/build/image.size")" = 4096

t_begin "image-deleted"
rm "$P/build/image.bin"; : >"$P/tools.log"
run_setup "$P"; check "a missing image.bin with a matching VERSION and compiled marker is rebuilt" test $? = 0
check "ready again" ready "$P"
check "translated again" test "$(count "$P" translate)" = 1
check "but no object compiled again" test "$(count "$P" tcc)" = 0 -a "$(count "$P" cc1)" = 0

t_begin "object-deleted"
rm "$P/build/obj/cold_05.o"; : >"$P/tools.log"
run_setup "$P"; check "a missing object is rebuilt" test $? = 0 -a -s "$P/build/obj/cold_05.o"
check "only that one" test "$(count "$P" tcc)" = 1 -a "$(count "$P" cc1)" = 0
check "ready again" ready "$P"

t_begin "image-truncated"
head -c 100 /dev/zero >"$P/build/image.bin"; : >"$P/tools.log"
run_setup "$P"; check "an image of the wrong size is made again" test $? = 0 -a "$(wc -c <"$P/build/image.bin")" = 4096

t_begin "interrupted-translation"
P=$W/interrupt; make_setup_package "$P"
(cd "$P" && FAKE_LOG=$P/tools.log FAKE_TRANSLATE_SLEEP=30 setsid bash -c 'echo $$ >"$1/pgid"; exec bash setup/setup.sh "$1"' _ "$P" >"$P/setup.log" 2>&1) & pid=$!
for _ in $(seq 1 50); do [ -s "$P/build/src/cold_00.c" ] && [ -s "$P/pgid" ] && break; sleep 0.2; done; sleep 0.5
kill -TERM -- "-$(cat "$P/pgid")" 2>/dev/null
wait $pid 2>/dev/null; sleep 0.5
check "no translated marker after the interruption" test ! -e "$P/build/translated"
run_setup "$P"; check "the next launch finishes" test $? = 0
check "ready" ready "$P"

t_begin "marker-write-fails"
P=$W/marker; make_setup_package "$P"
run_setup "$P"; rm -f "$P/build/translated" "$P/build/compiled" "$P/build/image.bin"; mkdir "$P/build/translated"   # a folder where the marker goes
run_setup "$P"; check "a marker that cannot be written fails the setup" test $? = 1
check "with the reason" grep -q "translation's progress" "$P/build/status"
check "no version: the game is not started" test ! -e "$P/build/version"
rmdir "$P/build/translated"
check "next launch recovers" eval 'run_setup "$P" && ready "$P"'

t_begin "version-write-fails"
P=$W/version; make_setup_package "$P"
mkdir -p "$P/build/version.tmp"
run_setup "$P"; check "a version that cannot be written fails" test $? = 1 -a ! -e "$P/build/version"
rm -rf "$P/build/version.tmp"
check "next launch recovers" eval 'run_setup "$P" && ready "$P"'

t_begin "link-fails"
P=$W/link; make_setup_package "$P"; run_setup "$P"
(cd "$P" && FAKE_LOG=$P/tools.log FAKE_FAIL=ld.bfd bash setup/setup.sh "$P" >"$P/setup.log" 2>&1)
check "a failed link fails" test $? = 1
check "and the old version is withdrawn, so the launcher will not start a half-made game" test ! -e "$P/build/version"
check "next launch recovers" eval 'run_setup "$P" && ready "$P"'

t_begin "disc-identity"
P=$W/disc; make_setup_package "$P"; run_setup "$P"
check "the program's identity is kept with the build" bash -c "read -r g h _ <'$P/build/executable' && test \$g = UCUS98653 -a \$h = \$(sha256sum <'$P/gamedata/game.iso' | cut -c1-64)"
check "and the disc it came from" grep -q "^game.iso 2048 " "$P/build/disc"
check "the program file is not left on the card" bash -c "! ls '$P/build/' | grep -q EBOOT"
touch -d '2001-01-01' "$P/gamedata/game.iso"; : >"$P/tools.log"
run_setup "$P"; check "a disc file only touched (same program) succeeds" test $? = 0
check "without translating again" test "$(count "$P" translate)" = 0 -a "$(count "$P" tcc)" = 0
check "its new time is recorded" grep -qx "game.iso 2048 $(stat -c %Y "$P/gamedata/game.iso")" "$P/build/disc"
check "and the check's copy of the program removed" test ! -e "$P/build/check_EBOOT.BIN"
head -c 2048 /dev/urandom >"$P/gamedata/game.iso"; : >"$P/tools.log"
run_setup "$P"; check "another program on the disc succeeds" test $? = 0
check "and is translated and compiled again" test "$(count "$P" translate)" = 1 -a "$(count "$P" tcc)" -ge 32
check "with its own identity" bash -c "read -r _ h _ <'$P/build/executable' && test \$h = \$(sha256sum <'$P/gamedata/game.iso' | cut -c1-64)"
check "ready" ready "$P"
rm "$P/build/disc"; : >"$P/tools.log"
run_setup "$P"; check "a build from before this check (no disc record) is translated again" test $? = 0 -a "$(count "$P" translate)" = 1

t_begin "european"
P=$W/eu; make_setup_package "$P"; echo UCES00842 >"$P/gamedata/game.iso.id"
run_setup "$P"; check "the European Chains of Olympus sets up" test $? = 0
check "ready" ready "$P"
check "translated as UCES00842, from its own program, with the package's map and no hot list" \
  grep -qx "translate-args UCES00842 setup/UCUS98653.recomp.json /dev/null UCES00842_EBOOT.BIN" "$P/tools.log"
check "setup.log says which release" grep -q "(UCES00842, European)" "$P/setup.log"
check "the build records that release" bash -c "read -r g _ <'$P/build/executable' && test \$g = UCES00842"
check "the program file is not left on the card" bash -c "! ls '$P/build/' | grep -q EBOOT"
P=$W/eu-us; make_setup_package "$P"
run_setup "$P"; check "the US one still gets its hot list" grep -qx "translate-args UCUS98653 setup/UCUS98653.recomp.json setup/hot-functions.txt UCUS98653_EBOOT.BIN" "$P/tools.log"

t_begin "european-gos"
for id in UCES01401 UCES01473; do
  P=$W/eugos-$id; make_setup_package "$P"; echo UCUS98737 >"$P/setup/game-id"; echo "$id" >"$P/gamedata/game.iso.id"
  run_setup "$P"; check "$id sets up in the Ghost of Sparta package" bash -c "test $? = 0 && test -x '$P/build/aethergos'"
  check "$id: translated as $id with Ghost of Sparta's map" grep -qx "translate-args $id setup/UCUS98737.recomp.json /dev/null ${id}_EBOOT.BIN" "$P/tools.log"
done

t_begin "region-choice"
P=$W/both; make_setup_package "$P"; echo UCUS98737 >"$P/setup/game-id"
head -c 2048 /dev/urandom >"$P/gamedata/a.iso"; echo UCES01473 >"$P/gamedata/a.iso.id"
echo UCUS98737 >"$P/gamedata/game.iso.id"
run_setup "$P"; check "with a European and a US disc, the US one is used" grep -q "translate-args UCUS98737 " "$P/tools.log"
rm "$P/gamedata/game.iso"; : >"$P/tools.log"
run_setup "$P"; check "with the US one gone, the European one is translated" grep -q "translate-args UCES01473 " "$P/tools.log"

t_begin "wrong-game"
P=$W/wrong; make_setup_package "$P"; echo UCES01401 >"$P/gamedata/game.iso.id"
run_setup "$P"; check "Ghost of Sparta in the Chains of Olympus package fails" test $? = 1
check "and names the releases that work" grep -q "Expected the US (UCUS98653) or European (UCES00842) version of Chains of Olympus" "$P/build/status"
P=$W/wrong2; make_setup_package "$P"; echo UCUS98737 >"$P/setup/game-id"; echo ULUS10000 >"$P/gamedata/game.iso.id"
run_setup "$P"; check "another game in the Ghost of Sparta package names its three releases" \
  grep -q "Expected the US (UCUS98737) or European (UCES01401, UCES01473) version of Ghost of Sparta" "$P/build/status"

t_begin "launcher-disc-check"
check "play.sh runs the setup when the disc record differs" grep -q 'disc_stamp "\$iso")" != "\$(cat build/disc' "$REPO/port/launcher/play.sh"

t_begin "launcher-owned"
check "play.sh gives the game its texture pack as AETHER_HD too (read first)" grep -q 'AETHER_HD=\$hd BIFROST_HD=\$hd' "$REPO/port/launcher/play.sh"
check "play.sh leaves an AETHER_LIFT of the player's alone" grep -q 'z "\${AETHER_LIFT:-}" ] && export BIFROST_LIFT' "$REPO/port/launcher/play.sh"
check "play.sh holds Ghost of Sparta at 30 fps without the Vortex hook, and sets it for every start" bash -c "grep -q 'aethergos ] && ! grep -q .rt_gos_advance_controller. build/executable' '$REPO/port/launcher/play.sh' && grep -q 'AETHER_30_ONLY=\\\$only30 ' '$REPO/port/launcher/play.sh'"

t_begin "package-target"
check "package.sh uses no positional \$1 after the target is set" bash -c "! sed -n '7,\$p' '$REPO/port/package.sh' | grep -q '\\\$1'"
check "package.sh: no argument means coo" bash -c "sed -n '5,6p' '$REPO/port/package.sh' | grep -q 'target=\${1:-coo}'"
inv=$(cd "$W" && bash "$REPO/port/package.sh" xyz 2>&1); st=$?
check "package.sh: an unknown target is refused with usage (exit 2)" test $st = 2 -a -n "$(echo "$inv" | grep Usage)"

t_end
