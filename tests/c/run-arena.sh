#!/bin/bash
# runtime/gles/rt_gpu_arena.h with a stand-in GL (test_arena.c), with AddressSanitizer and UndefinedBehaviorSanitizer
set -u
d=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$d/../.." && pwd)
command -v gcc >/dev/null || { echo "skip arena: no gcc"; exit 0; }
[ -f /usr/include/GLES3/gl32.h ] || { echo "skip arena: no GLES 3.2 headers"; exit 0; }
o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
gcc -std=gnu11 -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -I "$repo/runtime/gles" \
  "$d/test_arena.c" -o "$o/t" 2>"$o/cc.err" || { cat "$o/cc.err"; exit 1; }
grep warning "$o/cc.err" | head
"$o/t"
