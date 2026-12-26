#!/bin/bash
# port/gamefix-pin.sh against copies of the upstream checkout (UPSTREAM, /upstream in the test container), each
# changed in one of the ways that must stop the package. Uses upstream's own source and Ghidra export only.
set -u
source "$(dirname "$0")/../lib.sh"
U=${UPSTREAM:-/upstream}
[ -f "$U/runtime/rt_gamefix.c" ] || { echo "skip test-gamefix-pin: no upstream checkout at $U"; exit 0; }
command -v python3 >/dev/null || { echo "skip test-gamefix-pin: python3 is missing"; exit 0; }
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
fresh() {
  rm -rf "$W/u"; mkdir -p "$W/u/runtime" "$W/u/recomp" "$W/u/re/out"
  cp "$U/runtime/rt_gamefix.c" "$W/u/runtime/"; cp "$U/recomp/runtime_funcs.json" "$W/u/recomp/"
  cp "$U/re/out/UCUS98737_EBOOT.BIN.fingerprints.csv" "$W/u/re/out/"
}
pin() { bash "$REPO/port/gamefix-pin.sh" "$W/u" >"$W/out" 2>&1; }

t_begin "pinned"
fresh; pin; check "the upstream checkout it was made from passes" test $? = 0
check "the copy in this repository differs from upstream's only by its checks" grep -q "rt_gamefix_span_ok" "$REPO/runtime/gamefix/rt_gamefix.c"

t_begin "changed"
fresh; sed -i 's/\r$//' "$W/u/runtime/rt_gamefix.c" "$W/u/re/out/UCUS98737_EBOOT.BIN.fingerprints.csv"; pin
check "the same files with LF line ends pass too" test $? = 0
fresh; echo "/* changed */" >>"$W/u/runtime/rt_gamefix.c"; pin
check "a changed upstream rt_gamefix.c stops the package" test $? = 1
check "saying what to do" grep -q "carry the change over" "$W/out"
fresh; sed -i 's/0x08A65854/0x08A65858/' "$W/u/recomp/runtime_funcs.json"; pin
check "the hook at another address stops it" test $? = 1
fresh; python3 - "$W/u/recomp/runtime_funcs.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1])); d["UCUS98737"]["0x08A70000"] = "rt_gos_advance_controller(c)"; json.dump(d, open(sys.argv[1], "w"))
PY
pin; check "the hook at a second address stops it" test $? = 1
fresh; sed -i 's/^00261854,FUN_00261854,75,c4c2/00261854,FUN_00261854,76,c4c2/' "$W/u/re/out/UCUS98737_EBOOT.BIN.fingerprints.csv"; pin
check "another function at the hook's address stops it" test $? = 1
fresh; rm "$W/u/re/out/UCUS98737_EBOOT.BIN.fingerprints.csv"; pin
check "a missing Ghidra export stops it" test $? = 1
fresh; echo "{" >"$W/u/recomp/runtime_funcs.json"; pin
check "a damaged runtime_funcs.json stops it" test $? = 1

t_begin "manifest"
M=$REPO/port/setup/executables.txt
check "every line of executables.txt is a game ID and a SHA-256" \
  bash -c "! grep -v '^#' '$M' | grep -v '^\$' | grep -Ev '^UCUS9(8653|8737) [0-9a-f]{64} .+'"
check "Ghost of Sparta has a program listed (the hook would otherwise never go in)" grep -Eq '^UCUS98737 [0-9a-f]{64} ' "$M"
check "translate.py leaves the hook out for a program not listed" grep -q 'KNOWN_ONLY = ("rt_gos_advance_controller("' "$REPO/port/setup/translate.py"
check "setup.sh passes the list" grep -q -- '--executables setup/executables.txt' "$REPO/port/setup/setup.sh"
check "package.sh ships it and counts it in CODE_VERSION" bash -c "grep -Eq '^cp .*setup/\{([^}]*,)?executables\.txt[,}]' '$REPO/port/package.sh' && grep -Eq '^cat .*setup/\{([^}]*,)?executables\.txt[,}].* >.*CODE_VERSION$' '$REPO/port/package.sh'"
check "package.sh builds this repository's copy, after the pin check" bash -c "grep -q 'gamefix-pin.sh /work/upstream' '$REPO/port/package.sh' && grep -q '/work/repo/runtime/gamefix/rt_gamefix.c' '$REPO/port/package.sh' && ! grep -q '/work/upstream/runtime/rt_gamefix.c' '$REPO/port/package.sh'"
t_end
