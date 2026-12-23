#!/bin/bash
# port/setup/vfpu_aot.py against upstream's VFPU interpreter (UPSTREAM: a gow-psp-recomp checkout, /upstream in
# the test container): the same words both ways, bit for bit, built as the handheld builds the game (gcc -O1 for
# the busy functions, tcc for the rest, when tcc is installed) and with the sanitizers
set -u
d=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$d/../.." && pwd)
U=${UPSTREAM:-/upstream}
[ -f "$U/runtime/rt_vfpu.c" ] || { echo "skip vfpu_aot: no upstream checkout at $U"; exit 0; }
command -v gcc >/dev/null && command -v python3 >/dev/null || { echo "skip vfpu_aot: no gcc or python3"; exit 0; }
o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
python3 -I "$d/vfpu_aot_cases.py" "$repo" "$o/vfpu_aot_cases.h" >/dev/null || { echo "FAIL vfpu_aot: the cases were not written"; exit 1; }
st=0
build() {  # NAME CC FLAGS...: upstream's interpreter with the usual flags, the translated words with the given ones
  local name=$1 cc=$2; shift 2
  gcc -c -O1 -std=gnu11 -w -ffp-contract=off -fno-strict-aliasing -I "$U/runtime" "$U/runtime/rt_vfpu.c" -o "$o/rt_vfpu.o" || return 1
  "$cc" -c "$@" -I "$U/runtime" -I "$o" "$d/test_vfpu_aot.c" -o "$o/t.o" || return 1
  gcc "$o/t.o" "$o/rt_vfpu.o" -o "$o/$name" -lm
}
for v in "gcc gcc -O1 -std=gnu11 -w -ffp-contract=off -fno-strict-aliasing" "gcc-O0 gcc -O0 -std=gnu11 -w -ffp-contract=off" \
         "tcc tcc -w" "asan gcc -O1 -g -std=gnu11 -w -ffp-contract=off -fsanitize=address,undefined -fno-sanitize-recover=all"; do
  set -- $v
  name=$1; command -v "$2" >/dev/null || { echo "skip vfpu_aot ($name): no $2"; continue; }
  if [ "$name" = asan ]; then
    gcc -O1 -g -std=gnu11 -w -ffp-contract=off -fsanitize=address,undefined -fno-sanitize-recover=all -I "$U/runtime" -I "$o" \
      "$d/test_vfpu_aot.c" "$U/runtime/rt_vfpu.c" -o "$o/asan" -lm || { echo "FAIL vfpu_aot ($name): build"; st=1; continue; }
  else
    shift
    build "$name" "$@" || { echo "FAIL vfpu_aot ($name): build"; st=1; continue; }
  fi
  printf '%s: ' "$name"; ASAN_OPTIONS=detect_leaks=0 "$o/$name" "$([ "$name" = asan ] && echo 4 || echo 20)" || st=1
done
exit $st
