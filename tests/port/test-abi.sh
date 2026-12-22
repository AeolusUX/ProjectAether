#!/bin/bash
# port/abi-check.sh on small libraries and programs made here with version scripts (the PC's own architecture):
# a version the reference lacks, a library from nowhere, a versioned firmware library, a readelf failure, the
# interpreter, and the private tools' closure.
set -u
source "$(dirname "$0")/../lib.sh"
command -v gcc >/dev/null && command -v readelf >/dev/null || { echo "skip test-abi: gcc or readelf missing"; exit 0; }
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
C=$REPO/port/abi-check.sh
export INTERP
INTERP=$(readelf -Wl /bin/true | sed -n 's/.*interpreter: \([^]]*\)\].*/\1/p')
mkdir -p "$W/new" "$W/old" "$W/ship" "$W/tools/bin" "$W/tools/lib"
lib() {  # DIR VERSIONS...: libfoo.so.1 defining those versions, each with a function f_<version>
  local d=$1; shift
  { for v in "$@"; do printf '%s { global: f_%s; };\n' "$v" "${v//./_}"; done; } >"$W/v.map"
  for v in "$@"; do printf 'int f_%s(void) { return 1; }\n' "${v//./_}"; done >"$W/foo.c"
  gcc -shared -fPIC -Wl,-soname,libfoo.so.1 -Wl,--version-script="$W/v.map" "$W/foo.c" -o "$d/libfoo.so.1"
}
lib "$W/new" FOO_1.0 FOO_2.0
lib "$W/old" FOO_1.0
printf 'int f_FOO_2_0(void); int main(void) { return !f_FOO_2_0(); }\n' >"$W/p2.c"
printf 'int f_FOO_1_0(void); int main(void) { return !f_FOO_1_0(); }\n' >"$W/p1.c"
gcc "$W/p2.c" -L"$W/new" -l:libfoo.so.1 -o "$W/p2"
gcc "$W/p1.c" -L"$W/new" -l:libfoo.so.1 -o "$W/p1"
sysref=$(dirname "$(gcc -print-file-name=libc.so.6)")

t_begin "versions"
bash "$C" --ref "$sysref" --lib "$W/new" "$W/p2" >"$W/o" 2>&1; check "a version the shipped library defines" test $? = 0
bash "$C" --ref "$sysref" --lib "$W/old" "$W/p2" >"$W/o" 2>&1; st=$?
check "a version the library on the handheld lacks fails" test $st = 1
check "and is named" grep -q 'needs FOO_2.0 of libfoo.so.1' "$W/o"
bash "$C" --ref "$sysref" --lib "$W/old" "$W/p1" >"$W/o" 2>&1; check "an older version it has" test $? = 0
cp "$W/old/libfoo.so.1" "$W/ship/"
bash "$C" --ref "$W/ship" "$W/p2" >"$W/o" 2>&1; check "the reference decides too" test $? = 1

t_begin "libraries"
bash "$C" --ref "$sysref" "$W/p1" >"$W/o" 2>&1; st=$?
check "a library from nowhere fails" bash -c "test $st = 1 && grep -q 'libfoo.so.1, which is neither shipped' '$W/o'"
FIRMWARE=libfoo.so.1 bash "$C" --ref "$sysref" "$W/p1" >"$W/o" 2>&1; st=$?
check "a firmware library needed with a version cannot be checked, so it fails" bash -c "test $st = 1 && grep -q 'cannot be checked' '$W/o'"
printf 'int main(void) { return 0; }\n' | gcc -x c - -o "$W/plain"
bash "$C" --ref "$sysref" "$W/plain" >"$W/o" 2>&1; check "a plain program against its own system" test $? = 0
check "names the newest glibc version" grep -q 'newest glibc version needed: GLIBC_' "$W/o"

t_begin "failures"
echo 'not an ELF' >"$W/junk"
bash "$C" --ref "$sysref" "$W/junk" >"$W/o" 2>&1; check "a readelf failure fails (no false pass)" test $? = 1
bash "$C" --ref "$sysref" "$W/missing" >"$W/o" 2>&1; check "a missing file fails" test $? = 1
INTERP=/lib/ld-other.so bash "$C" --ref "$sysref" "$W/plain" >"$W/o" 2>&1; st=$?
check "another interpreter fails" bash -c "test $st = 1 && grep -q 'interpreter' '$W/o'"
bash "$C" "$W/plain" >"$W/o" 2>&1; check "no reference: refused" test $? = 2

t_begin "private tools"
cp "$W/p1" "$W/tools/bin/"; cp "$W/new/libfoo.so.1" "$W/tools/lib/"
for l in $(ldd "$W/p1" | awk '/=> \//{print $3}'); do cp -L "$l" "$W/tools/lib/"; done
cp -L "$INTERP" "$W/tools/lib/ld-linux-aarch64.so.1"   # the name package.sh gives the loader
cp -L "$INTERP" "$W/tools/lib/$(basename "$INTERP")"   # and the name this libc asks for
bash "$C" --private "$W/tools" >"$W/o" 2>&1; st=$?; [ $st = 0 ] || cat "$W/o"; check "tools whose libraries are all there" test $st = 0
rm "$W/tools/lib/libfoo.so.1"
bash "$C" --private "$W/tools" >"$W/o" 2>&1; check "a library missing from tools/lib fails" test $? = 1
t_end
