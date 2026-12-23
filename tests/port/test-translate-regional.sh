#!/bin/bash
# translate.py on a European release: a made-up program (tests/port/regional_fixture.py, no game data) that the
# function map doesn't fit is translated from its own code, with its jump table, its coroutine switch as the
# runtime's and no Vortex hook. Needs upstream's allegrex.py and emitc.py: UPSTREAM (or /upstream), else skipped.
set -u
source "$(dirname "$0")/../lib.sh"
U=${UPSTREAM:-/upstream}
[ -f "$U/recomp/emitc.py" ] || { echo "skip test-translate-regional: no upstream checkout (UPSTREAM)"; exit 0; }
command -v python3 >/dev/null || { echo "skip test-translate-regional: python3 is missing"; exit 0; }
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/setup/recomp" "$W/out"
cp "$REPO/port/setup/translate.py" "$REPO/port/setup/analyze.py" "$REPO/port/setup/vfpu_aot.py" "$REPO/port/setup/executables.txt" "$W/setup/"
cp "$U/recomp/allegrex.py" "$U/recomp/emitc.py" "$U/recomp/runtime_funcs.json" "$W/setup/recomp/"
want=$(python3 -I "$REPO/tests/port/regional_fixture.py" "$W/setup/recomp" "$W/EBOOT.BIN")
# a function map of another program: its .text is another size
printf '{"image_base": "0x0", "text": ["0x0", "0xFFF"], "functions": [], "jumptables": []}\n' >"$W/map.json"
: >"$W/nids.tsv"; echo f_08804040 >"$W/hot.txt"
trans() { python3 -I "$W/setup/translate.py" --elf "$W/EBOOT.BIN" --ghidra "$W/map.json" --nids "$W/nids.tsv" --recomp "$W/setup/recomp" \
         --executables "$W/setup/executables.txt" --jobs 2 "$@"; }
co=$(printf '%s' "$want" | python3 -I -c 'import json,sys; print("%08X" % json.load(sys.stdin)["co"])')
sw=$(printf '%s' "$want" | python3 -I -c 'import json,sys; print("%08X" % json.load(sys.stdin)["swap"])')

t_begin "European Chains of Olympus"
trans --game-id UCES00842 --hot /dev/null --out "$W/out" >"$W/log" 2>&1; check "translates" test $? = 0
check "says it found the functions itself" grep -q "finding the functions from the program itself" "$W/log"
check "finds the entry, the two callees and the callback" bash -c "grep -c '^void f_0880' '$W/out/funcs.h' | grep -qx 4"
check "the jump table's cases are not functions" bash -c "! grep -q 'f_08804060\\|f_08804068\\|f_08804070' '$W/out/funcs.h'"
check "the callback through .data is a function" grep -q "f_08804200" "$W/out/funcs.h"
check "the coroutine switch is the runtime's" bash -c "cat '$W'/out/cold_*.c '$W'/out/hot_*.c | grep -q 'void f_$co(RtCtx \\*c) { rt_co_switch(c, 0x${sw}u, 0x'"
check "the program is recorded as unknown, without hooks left out" bash -c "head -n1 '$W/out/executable.txt' | grep -q '^UCES00842 [0-9a-f]\\{64\\} unknown\$' && ! grep -q left-out '$W/out/executable.txt'"
check "the module says which release" grep -q 'RT_GAME_ID = "UCES00842"' "$W/out/module_info.c"
check "the image is written" test -s "$W/out/image.bin"
check "every file is there" bash -c "ls '$W'/out/hot_*.c | wc -l | grep -qx 16 && ls '$W'/out/cold_*.c | wc -l | grep -qx 32"
check "the switch's jump table is used" bash -c "cat '$W'/out/*.c | grep -q '08804060'"

t_begin "European Ghost of Sparta, both releases"
for id in UCES01401 UCES01473; do
  rm -rf "$W/out"; trans --game-id "$id" --hot /dev/null --out "$W/out" >"$W/log" 2>&1
  check "$id translates without the Vortex hook" bash -c "grep -q '^$id ' '$W/out/executable.txt' && ! grep -q rt_gos_advance_controller '$W'/out/*.c"
done

t_begin "the US releases keep the map"
rm -rf "$W/out"; trans --game-id UCUS98653 --hot "$W/hot.txt" --out "$W/out" >"$W/log" 2>&1; st=$?
check "a US program that doesn't fit the map still stops, as before" bash -c "test $st != 0 && grep -q 'not the one this port was made for' '$W/log'"

t_begin "no coroutine switch"
python3 -I - "$W/EBOOT.BIN" <<'PY'
import json, sys
d = json.load(open(sys.argv[1])); d["code"]["256"] = 0; json.dump(d, open(sys.argv[1], "w"))
PY
rm -rf "$W/out"; trans --game-id UCES00842 --hot /dev/null --out "$W/out" >"$W/log" 2>&1; st=$?
check "a European program without one stops, and says why" bash -c "test $st != 0 && grep -q 'coroutine switch was not found' '$W/log'"
t_end
