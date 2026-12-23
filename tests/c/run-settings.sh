#!/bin/bash
# rt_settings_parse.h (test_settings.c), and that rt_host.c still has the option lists the test uses and reads
# its settings and switches through it
set -u
d=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$d/../.." && pwd)
command -v gcc >/dev/null || { echo "skip settings: no gcc"; exit 0; }
o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
st=0
gcc -std=gnu11 -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -I "$repo/runtime/gles" "$d/test_settings.c" -o "$o/t" || exit 1
"$o/t" || st=1
h=$repo/runtime/gles/rt_host.c
for l in 'static const char \*const o_onoff\[\]' '    \*const o_rate\[\]' '    \*const o_volume\[\]' '    \*const o_btn\[\]'; do
  a=$(grep -m1 "^$l" "$h"); b=$(grep -m1 "^$l" "$d/test_settings.c")
  if [ -n "$a" ] && [ "$a" = "$b" ]; then echo "ok   rt_host.c has the same option list: ${l//\\/}"; else echo "FAIL rt_host.c's option list differs: ${l//\\/}"; st=1; fi
done
for p in 'st_split(line, key' 'st_value(o == o_onoff' 'st_env("OSD"' 'st_env("LIFT"'; do
  if grep -qF "$p" "$h"; then echo "ok   rt_host.c uses $p"; else echo "FAIL rt_host.c does not use $p"; st=1; fi
done
exit $st
