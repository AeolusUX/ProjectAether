#!/bin/bash
# runtime/gles/rt_pace.h (test_pace.c), with AddressSanitizer and UndefinedBehaviorSanitizer, and that
# rt_hle-r36s.c still takes the flip's vblanks from it
set -u
d=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$d/../.." && pwd)
command -v gcc >/dev/null || { echo "skip pace: no gcc"; exit 0; }
o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
st=0
gcc -std=gnu11 -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -I "$repo/runtime/gles" "$d/test_pace.c" -o "$o/t" || exit 1
"$o/t" || st=1
if grep -qF 'rt_pace_vblanks(&pace, bifrost_fps60 ? 1 : 2' "$repo/runtime/gles/rt_hle-r36s.c"; then echo "ok   rt_hle-r36s.c paces its flips with rt_pace_vblanks"
else echo "FAIL rt_hle-r36s.c does not pace its flips with rt_pace_vblanks"; st=1; fi
exit $st
