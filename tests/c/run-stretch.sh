#!/bin/bash
# runtime/gles/rt_stretch.c against the audited revision's (BASELINE_DIR/rt_stretch.c, /baseline in the test
# container): the same script must give the same output, sample for sample. Then the time per frame of both
# (A B B A), and the current one with AddressSanitizer and UndefinedBehaviorSanitizer.
set -u
d=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$d/../.." && pwd)
command -v gcc >/dev/null || { echo "skip stretch: no gcc"; exit 0; }
o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
st=0
cc() { gcc -std=gnu11 -O2 -Wall -Wextra "$@" -lm 2>&1 | grep -v '^$'; return "${PIPESTATUS[0]}"; }
cc -fsanitize=address,undefined -fno-sanitize-recover=all -I "$repo/runtime/gles" "$repo/runtime/gles/rt_stretch.c" "$d/test_stretch.c" -o "$o/san" || exit 1
"$o/san" "$o/san.raw" || st=1
cc -I "$repo/runtime/gles" "$repo/runtime/gles/rt_stretch.c" "$d/test_stretch.c" -o "$o/new" || exit 1
B=${BASELINE_DIR:-/baseline}
if [ -f "$B/rt_stretch.c" ]; then
  cp "$repo/runtime/gles/rt_stretch.h" "$o/"
  cp "$B/rt_stretch.c" "$o/old.c"
  cc -I "$o" "$o/old.c" "$d/test_stretch.c" -o "$o/old" || exit 1
  "$o/old" "$o/old.raw" >/dev/null; "$o/new" "$o/new.raw" >/dev/null
  if [ -s "$o/old.raw" ] && cmp -s "$o/old.raw" "$o/new.raw" && cmp -s "$o/new.raw" "$o/san.raw"; then
    echo "ok   stretch: the same $(($(wc -c <"$o/new.raw") / 4)) frames as the audited revision, sample for sample"
  else echo "FAIL stretch: the output differs from the audited revision's"; cmp "$o/old.raw" "$o/new.raw" | head -3; st=1; fi
  for v in old new new old; do printf '%s ' "$v"; "$o/$v" /dev/null time | grep figure; done
else echo "skip stretch comparison: no audited revision at $B"; fi
exit $st
