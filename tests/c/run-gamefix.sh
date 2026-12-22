#!/bin/bash
# runtime/gamefix/rt_gamefix.c without the game, against upstream's runtime headers (UPSTREAM: a gow-psp-recomp
# checkout, /upstream in the test container), with AddressSanitizer and UndefinedBehaviorSanitizer
set -u
d=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$d/../.." && pwd)
U=${UPSTREAM:-/upstream}
[ -f "$U/runtime/rt_kernel.h" ] || { echo "skip gamefix: no upstream checkout at $U"; exit 0; }
command -v gcc >/dev/null || { echo "skip gamefix: no gcc"; exit 0; }
o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
gcc -O1 -g -std=gnu11 -Wall -Wextra -Wno-clobbered -fsanitize=address,undefined -fno-sanitize-recover=all -ffp-contract=off -I "$U/runtime" \
  "$repo/runtime/gamefix/rt_gamefix.c" "$d/test_gamefix.c" -o "$o/t" -lm 2>"$o/cc.err" || { cat "$o/cc.err"; exit 1; }
grep 'warning' "$o/cc.err" | grep -v "$U/" | head
ASAN_OPTIONS=detect_leaks=0 "$o/t"; st=$?
# for every state the game's own code makes, the same calls, steps and registers as upstream's own file
gcc -O1 -g -std=gnu11 -w -ffp-contract=off -I "$U/runtime" "$U/runtime/rt_gamefix.c" "$d/test_gamefix.c" -o "$o/up" -lm || exit 1
gcc -O1 -g -std=gnu11 -w -ffp-contract=off -I "$U/runtime" "$repo/runtime/gamefix/rt_gamefix.c" "$d/test_gamefix.c" -o "$o/ours" -lm || exit 1
TRACE=1 "$o/up" >"$o/up.txt"; TRACE=1 "$o/ours" >"$o/ours.txt"
if [ -s "$o/up.txt" ] && cmp -s "$o/up.txt" "$o/ours.txt"; then echo "ok   gamefix: the same $(grep -c '^call' "$o/ours.txt") calls as upstream's rt_gamefix.c"
else echo "FAIL gamefix: not the same as upstream's rt_gamefix.c"; diff "$o/up.txt" "$o/ours.txt" | head; st=1; fi
exit $st
