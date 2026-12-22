#!/bin/bash
# gamefix-pin.sh UPSTREAM: is this gow-psp-recomp checkout the one runtime/gamefix/rt_gamefix.c was made from?
# (DrummingBird1/gow-psp-recomp 0eef207.) Checks the upstream file it is a copy of, that runtime_funcs.json still
# hooks FUN_00261854 at 0x08A65854 for UCUS98737 with it, and that Ghidra's fingerprint of that function is the
# same. Line ends are ignored (a Windows checkout has CRLF). Exit 0: the same; 1: something differs (named on stderr). Runs where package.sh runs; no game data needed.
set -u
U=${1:?usage: gamefix-pin.sh UPSTREAM}
GAMEFIX_SHA256=58d073c66fb0d70f5990558170ee6724dfd46ec1b2a9d9a7e3ceaf89e5e44a3a   # runtime/rt_gamefix.c at 0eef207, LF ends
FUN_FINGERPRINT=00261854,FUN_00261854,75,c4c27edf26ba909c11b6c7cc7d030ec0a46f3070  # re/out/UCUS98737_EBOOT.BIN.fingerprints.csv
bad=0
no() { echo "gamefix-pin: $*" >&2; bad=1; }
got=$( [ -f "$U/runtime/rt_gamefix.c" ] && tr -d '\r' <"$U/runtime/rt_gamefix.c" | sha256sum | cut -c1-64)
[ "$got" = "$GAMEFIX_SHA256" ] ||
  no "upstream's runtime/rt_gamefix.c changed (${got:-missing}): compare it with runtime/gamefix/rt_gamefix.c, carry the change over, then update GAMEFIX_SHA256"
python3 - "$U/recomp/runtime_funcs.json" <<'PY' || bad=1
import json, sys
try:
    h = json.load(open(sys.argv[1], encoding="utf-8")).get("UCUS98737", {})
except (OSError, ValueError) as e:
    sys.exit(f"gamefix-pin: {sys.argv[1]}: {e}")
calls = [a for a, c in h.items() if c.startswith("rt_gos_advance_controller(")]
if calls != ["0x08A65854"] or h["0x08A65854"] != "rt_gos_advance_controller(c)":
    sys.exit(f"gamefix-pin: runtime_funcs.json hooks rt_gos_advance_controller at {calls or 'no address'}, not 0x08A65854 alone")
PY
{ [ -f "$U/re/out/UCUS98737_EBOOT.BIN.fingerprints.csv" ] && tr -d '\r' <"$U/re/out/UCUS98737_EBOOT.BIN.fingerprints.csv" | grep -qxF "$FUN_FINGERPRINT"; } ||
  no "FUN_00261854's fingerprint in re/out/UCUS98737_EBOOT.BIN.fingerprints.csv is not the one the hook was made for"
[ $bad = 0 ] && echo "gamefix-pin: upstream is the one the Vortex fix was made from"
exit $bad
