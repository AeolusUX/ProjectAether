#!/bin/bash
# runtime/gles/gl_proxy.c's fences, thread start-up and core pinning with a stand-in GL and SDL (test_glproxy.c),
# with AddressSanitizer and UndefinedBehaviorSanitizer, then ThreadSanitizer. Needs the GLES and SDL3 headers.
set -u
d=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$d/../.." && pwd)
command -v gcc >/dev/null || { echo "skip glproxy: no gcc"; exit 0; }
U=${UPSTREAM:-/upstream}
[ -f "$U/runtime/rt_gpu.h" ] || { echo "skip glproxy: no upstream checkout at $U"; exit 0; }
[ -f /usr/include/GLES3/gl32.h ] && [ -f /usr/include/SDL3/SDL.h ] || { echo "skip glproxy: no GLES 3.2 or SDL3 headers"; exit 0; }
o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
st=0
# the wrappers are made from gl_proxy.spec: the files in the repository must be what the generator makes
if command -v perl >/dev/null; then
  perl "$repo/runtime/gles/gen_gl_proxy.pl" "$repo/runtime/gles/gl_proxy.spec" "$o/gl_proxy.h" "$o/gl_proxy_gen.inc"
  if cmp -s "$o/gl_proxy.h" "$repo/runtime/gles/gl_proxy.h" && cmp -s "$o/gl_proxy_gen.inc" "$repo/runtime/gles/gl_proxy_gen.inc"; then
    echo "ok   gl_proxy.h and gl_proxy_gen.inc are what gen_gl_proxy.pl makes from gl_proxy.spec"
  else echo "FAIL gl_proxy.h or gl_proxy_gen.inc differ from what gen_gl_proxy.pl makes"; st=1; fi
fi
build() {  # NAME FLAGS...
  local n=$1; shift
  gcc -std=gnu11 -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-unused-variable "$@" -I "$repo/runtime/gles" -I "$U/runtime" \
    "$d/test_glproxy.c" -o "$o/$n" -lGLESv2 -lSDL3 -lm -ldl -pthread 2>"$o/$n.err" || { cat "$o/$n.err"; return 1; }
  grep 'warning' "$o/$n.err" | grep 'test_glproxy\|gl_proxy.c' | head
}
build asan -fsanitize=address,undefined -fno-sanitize-recover=all || exit 1
ASAN_OPTIONS=detect_leaks=0 "$o/asan" || st=1
if build tsan -fsanitize=thread; then
  echo "--- ThreadSanitizer"
  TSAN_OPTIONS=halt_on_error=1 setarch "$(uname -m)" -R "$o/tsan" >"$o/tsan.out" 2>&1; t=$?
  tail -n 1 "$o/tsan.out"
  if [ $t != 0 ] || grep -q "ThreadSanitizer" "$o/tsan.out"; then grep -A20 "WARNING: ThreadSanitizer\|FAIL" "$o/tsan.out" | head -60; st=1; fi
else st=1; fi
exit $st
