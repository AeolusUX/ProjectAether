#!/bin/bash
# What the port's programs and libraries need from the handheld, checked against the oldest userspace it supports
# (docker/abi-ref/get.sh: Debian 10's glibc 2.28, libstdc++ of GCC 8 and libgcc_s), at packaging time, on the PC.
# Each ELF's interpreter, DT_NEEDED and symbol version needs: every needed library must be one the port ships
# (--lib), one of the reference (--ref), or one the firmware provides (FIRMWARE, which then must not be needed
# with a version); every version it needs must be defined by that library. A readelf error fails the check.
#   abi-check.sh --ref DIR [--lib DIR]... ELF...      the programs and libraries started on the handheld
#   abi-check.sh --private DIR                       the build tools in DIR/bin, run by DIR/lib's own loader:
#                                                    everything they need comes from DIR/lib
# READELF: the readelf to use (aarch64-linux-gnu-readelf in the build container). Prints a report; status 1 on
# any problem.
set -uo pipefail
READELF=${READELF:-readelf}
# provided by every supported firmware's GPU driver or system, loaded without a version
FIRMWARE=${FIRMWARE:-"libGLESv2.so.2 libEGL.so.1 libGL.so.1 libgbm.so.1 libdrm.so.2 libmali.so libasound.so.2 libudev.so.1"}
INTERP=${INTERP:-/lib/ld-linux-aarch64.so.1}
ref= libs=() private= bad=0
while [ $# -gt 0 ]; do
  case $1 in
    --ref) ref=$2; shift 2 ;;
    --lib) libs+=("$2"); shift 2 ;;
    --private) private=$2; shift 2 ;;
    --) shift; break ;;
    *) break ;;
  esac
done
problem() { echo "ABI: $*" >&2; bad=1; }
# the version needs of ELF, one "LIBRARY VERSION" a line
needs_of() { awk '/^Version needs section/ {n=1; next} /^Version (definition|symbols) section/ {n=0}
  n && /File:/ { for (i = 1; i <= NF; i++) if ($i == "File:") f = $(i+1) }
  n && /Name:/ { for (i = 1; i <= NF; i++) if ($i == "Name:") print f, $(i+1) }' <<<"$1"; }
# the versions LIB defines
defs_of() { awk '/^Version definition section/ {d=1; next} /^Version (needs|symbols) section/ {d=0}
  d && /Name:/ { for (i = 1; i <= NF; i++) if ($i == "Name:") print $(i+1) }' <<<"$1"; }
declare -A DEFS
defs() {  # cached: the versions defined by the library file $1
  if [ -z "${DEFS[$1]+x}" ]; then
    local v
    v=$(LC_ALL=C "$READELF" -W --version-info "$1" 2>&1) || { problem "readelf failed on $1: $v"; DEFS[$1]=; return; }
    DEFS[$1]=$(defs_of "$v" | sort -u | tr '\n' ' ')
  fi
  printf '%s' "${DEFS[$1]}"
}
# where library NAME comes from, among DIRS
find_lib() { local n=$1 d; shift; for d in "$@"; do [ -n "$d" ] && [ -f "$d/$n" ] && { echo "$d/$n"; return 0; }; done; return 1; }
check_elf() {  # FILE INTERPRETER(or -) DIRS...
  local f=$1 want=$2; shift 2
  local info dyn hdr interp lib ver p d
  info=$(LC_ALL=C "$READELF" -W --version-info "$f" 2>&1) || { problem "readelf --version-info failed on $f: $info"; return; }
  dyn=$(LC_ALL=C "$READELF" -Wd "$f" 2>&1) || { problem "readelf -d failed on $f: $dyn"; return; }
  hdr=$(LC_ALL=C "$READELF" -Wl "$f" 2>&1) || { problem "readelf -l failed on $f: $hdr"; return; }
  interp=$(sed -n 's/.*Requesting program interpreter: \([^]]*\)\].*/\1/p' <<<"$hdr")
  if [ -n "$interp" ] && [ "$want" != - ] && [ "$interp" != "$want" ]; then problem "$f: interpreter $interp, not $want"; fi
  local needed
  needed=$(sed -n 's/.*(NEEDED).*Shared library: \[\([^]]*\)\].*/\1/p' <<<"$dyn")
  echo "$(basename "$f"): ${interp:+interpreter $interp, }needs $(echo $needed)"
  for lib in $needed; do
    p=$(find_lib "$lib" "$@") && continue
    case " $FIRMWARE " in *" $lib "*) continue ;; esac
    problem "$f needs $lib, which is neither shipped, nor in the reference, nor a firmware library"
  done
  local worst=
  while read -r lib ver; do
    [ -n "$lib" ] || continue
    if p=$(find_lib "$lib" "$@"); then
      d=$(defs "$p")
      case " $d " in *" $ver "*) ;; *) problem "$f needs $ver of $lib, which $p does not define" ;; esac
    else
      problem "$f needs $ver of $lib, which cannot be checked (not shipped, not in the reference)"
    fi
    case $ver in GLIBC_2.*) worst="$worst $ver" ;; esac
  done < <(needs_of "$info")
  [ -n "$worst" ] && echo "  newest glibc version needed: $(tr ' ' '\n' <<<"$worst" | sort -V | tail -1)"
  while read -r lib ver; do case $ver in GLIBCXX_*|CXXABI_*|GCC_*) echo "  needs $ver of $lib" ;; esac; done < <(needs_of "$info") | sort -u -V
}
if [ -n "$private" ]; then
  [ -f "$private/lib/ld-linux-aarch64.so.1" ] || problem "$private/lib has no ld-linux-aarch64.so.1 to start its tools"
  for f in "$private"/bin/* "$private"/lib/*.so*; do
    [ -f "$f" ] && head -c 4 "$f" | grep -q $'^\x7fELF' || continue
    check_elf "$f" - "$private/lib"
  done
fi
[ -n "$ref" ] || [ $# -eq 0 ] || { echo "abi-check.sh: --ref is needed" >&2; exit 2; }
for f in "$@"; do
  [ -f "$f" ] || { problem "$f is missing"; continue; }
  case $f in *.so|*.so.*) check_elf "$f" - "${libs[@]}" "$ref" ;; *) check_elf "$f" "$INTERP" "${libs[@]}" "$ref" ;; esac
done
[ $bad = 0 ] && echo "ABI: all checked" || echo "ABI: problems found" >&2
exit $bad
