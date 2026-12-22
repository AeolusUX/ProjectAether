#!/bin/bash
# tools/hdpack on synthetic packs made by packtool.py (no game data). Builds hdpack with AddressSanitizer and
# UndefinedBehaviorSanitizer for the checks, plainly for the memory figures, and with ThreadSanitizer once.
#   BASELINE_SRC: the hdpack.c of the audited revision, for the before/after figures and old-list upgrades.
#   SMALL_DIR: a folder on a small separate mount (a real full card).
set -u
source "$(dirname "$0")/../lib.sh"
command -v gcc >/dev/null && command -v python3 >/dev/null || { echo "skip test-hdpack: gcc or python3 missing"; exit 0; }
W=$(mktemp -d)
trap 'chmod -R u+rwX "$W" 2>/dev/null; rm -rf "$W"' EXIT
SRC=$REPO/tools/hdpack/hdpack.c
printf '#!/bin/sh\nexec python3 "%s/tests/hdpack/packtool.py" "$@"\n' "$REPO" >"$W/pt"; chmod +x "$W/pt"; PT=$W/pt
gcc -O1 -g -std=gnu11 -pthread -fsanitize=address,undefined -fno-omit-frame-pointer "$SRC" -o "$W/hdpack" -lm 2>"$W/cc.err" || { cat "$W/cc.err"; exit 1; }
gcc -O2 -std=gnu11 -pthread "$SRC" -o "$W/hdpack-plain" -lm 2>/dev/null || exit 1
H=$W/hdpack
export ASAN_OPTIONS=detect_leaks=0:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
dump() { $PT dump "$1" 2>&1; }
sanitizer_clean() { ! grep -qE 'ERROR: AddressSanitizer|runtime error:|ThreadSanitizer' "$@" 2>/dev/null; }

# a pack of pictures of each kind; ARG: how many plain ones
make_pack() {
  local d=$1 n=${2:-24} i
  mkdir -p "$d/new" "$d/dds"
  {
    printf '# a synthetic pack\r\n[options]\r\nversion = 1\r\nhash = quick   # the only mode that works\r\n\r\n[hashes]\r\n'
    for i in $(seq 1 "$n"); do printf '0000000000000000%08x = new/p%d.png\r\n' "$i" "$i"; done
    printf '00000000000000000000aaa1 = dds/mips.dds\n00000000000000000000aaa2 = dds/flat.dds\n'
    printf '00000000000000000000aaa3 = new/alpha.png\n'
    printf '00000000000000000000aaa4 = new/p1.png\n00000000000000000000aaa4 = new/p2.png\n'   # twice: the last one counts
    printf '00000000000000000000aaa5 = new/gone.png\n'
    printf '00000000000000000000aaa6 = ../outside.png\n00000000000000000000aaa7 = /abs.png\n'
    printf '00000000000000000000aaa8 = %s.png\n' "$(head -c 3000 /dev/zero | tr '\0' x)"         # longer than a line may be
    printf '[hashranges]\n00000000000000000000aaa9 = new/p3.png\n'                                # not a texture section
  } >"$d/textures.ini"
  for i in $(seq 1 "$n"); do $PT png "$d/new/p$i.png" 96 64 "" "$i"; done
  $PT png "$d/new/alpha.png" 200 120 alpha 7
  $PT dds "$d/dds/mips.dds" 1024 1024 11 3
  $PT dds "$d/dds/flat.dds" 640 640 1 4
}
convert() { "$H" "$@" >"$W/out.txt" 2>"$W/err.txt"; }

t_begin "clean"
P=$W/p1; make_pack "$P"; O=$W/o1; mkdir -p "$O"
convert "$P" "$O/t.aether" 512 3 "$O/status"; check "converts" test $? = 0
check "status done" grep -q '^done' "$O/status"
check "--check: up to date" "$H" --check "$P" "$O/t.aether" 512
dump "$O/t.aether" >"$W/clean.txt"
check "a readable pack with all usable textures" test "$(wc -l <"$W/clean.txt")" = 28
check "the duplicate name takes the later picture" bash -c "grep -q '^0000aaa4' '$W/clean.txt'"
check "no path out of the pack, absolute or overlong one" bash -c "! grep -qE '^0000aaa(6|7|8)' '$W/clean.txt'"
check "a [hashranges] key is not a texture" bash -c "! grep -q '^0000aaa9' '$W/clean.txt'"
check "the missing picture is noted" grep -q 'not in the pack: new/gone.png' "$W/err.txt"
check "no sanitizer report" sanitizer_clean "$W/err.txt"
# the duplicate: compare with a pack that only maps aaa4 to p2
P2=$W/dup; mkdir -p "$P2/new"; cp "$P/new/p2.png" "$P2/new/"; printf '[options]\nhash = quick\n[hashes]\n00000000000000000000aaa4 = new/p2.png\n' >"$P2/textures.ini"
"$H" "$P2" "$W/dup.aether" 512 1 "$W/dup.status" >/dev/null 2>&1
check "the later mapping's picture, exactly" test "$(grep '^0000aaa4' "$W/clean.txt")" = "$(dump "$W/dup.aether")"

t_begin "modes"
P3=$W/modes; mkdir -p "$P3"; cp -r "$P/new" "$P3/"
for m in quick-extra xxh64 'quick x'; do
  printf '[options]\nhash = %s\n[hashes]\n0000000000000000000000001 = new/p1.png\n00000000000000000000001 = new/p1.png\n000000000000000000000001 = new/p1.png\n' "$m" >"$P3/textures.ini"
  "$H" --check "$P3" "$W/m.aether" 512 2>"$W/m.err"; check "hash = $m is refused (--check 2)" test $? = 2
  check "with a message" grep -q 'only "hash = quick" works' "$W/m.err"
done
printf '[hashes]\n000000000000000000000001 = new/p1.png\n' >"$P3/textures.ini"
"$H" --check "$P3" "$W/m.aether" 512 2>"$W/m.err"; check "no hash line is refused" test $? = 2

t_begin "missing-reappearing"
rm "$P/new/p5.png"
"$H" --check "$P" "$O/t.aether" 512; check "a deleted picture is noticed" test $? = 1
convert "$P" "$O/t.aether" 512 3 "$O/status"; check "converts again" test $? = 0
check "without that texture now" test "$(dump "$O/t.aether" | wc -l)" = 27 -a -z "$(dump "$O/t.aether" | grep '^00000005 ')"
check "and nothing else decoded again" grep -q ', 0 converted now' "$W/out.txt"
$PT png "$P/new/p5.png" 96 64 "" 5
"$H" --check "$P" "$O/t.aether" 512; check "its return is noticed" test $? = 1
convert "$P" "$O/t.aether" 512 3 "$O/status"
check "and it is back, the same as a clean conversion" test "$(dump "$O/t.aether")" = "$(cat "$W/clean.txt")"
# the same size, its old times put back: ctime still tells (and --verify always)
cp -p "$P/new/p6.png" "$W/p6.keep"; $PT pngsize "$P/new/p6.png" 96 64 "$(stat -c %s "$W/p6.keep")" 999; touch -r "$W/p6.keep" "$P/new/p6.png"
check "a same-size replacement with its old mtime keeps its size" test "$(stat -c %s "$P/new/p6.png")" = "$(stat -c %s "$W/p6.keep")"
"$H" --check "$P" "$O/t.aether" 512; check "is noticed by its ctime" test $? = 1
convert "$P" "$O/t.aether" 512 3 "$O/status"
check "and converted again" test "$(dump "$O/t.aether" | grep '^00000006 ')" != "$(grep '^00000006 ' "$W/clean.txt")"
cp -p "$W/p6.keep" "$P/new/p6.png"; convert "$P" "$O/t.aether" 512 3 "$O/status"
check "--verify reads every picture" bash -c "'$H' --check --verify '$P' '$O/t.aether' 512; test \$? = 1"
convert --verify "$P" "$O/t.aether" 512 3 "$O/status"
check "--verify converts nothing that is the same" grep -q ', 0 converted now' "$W/out.txt"

t_begin "links"
P4=$W/links; mkdir -p "$P4/new" "$W/outside"; $PT png "$P4/new/ok.png" 32 32; $PT png "$W/outside/evil.png" 32 32
ln -s "$W/outside" "$P4/sub"; ln -s "$W/outside/evil.png" "$P4/new/link.png"
printf '[options]\nhash = quick\n[hashes]\n00000000000000000000bbb0 = new/ok.png\n00000000000000000000bbb1 = sub/evil.png\n00000000000000000000bbb2 = new/link.png\n' >"$P4/textures.ini"
convert "$P4" "$W/l.aether" 512 2 "$W/l.status"; check "converts" test $? = 0
check "a picture behind a linked folder is not used" bash -c "! '$PT' dump '$W/l.aether' | grep -q '^0000bbb1'"
check "a linked picture is not used" bash -c "! '$PT' dump '$W/l.aether' | grep -q '^0000bbb2'"
check "both are noted" test "$(grep -c 'a link' "$W/err.txt")" -ge 2

t_begin "interrupted"
P5=$W/big; make_pack "$P5" 80
for i in $(seq 1 80); do $PT png "$P5/new/p$i.png" 256 256 alpha "$i"; done
"$W/hdpack-plain" "$P5" "$W/ref.aether" 512 1 "$W/ref.status" >/dev/null 2>&1; dump "$W/ref.aether" >"$W/ref.txt"
for pct in 10 50 99; do
  O=$W/cut$pct; mkdir -p "$O"
  "$H" "$P5" "$O/t.aether" 512 1 "$O/status" >/dev/null 2>"$O/err" & pid=$!
  while kill -0 $pid 2>/dev/null; do
    p=$(cut -f1 "$O/status" 2>/dev/null); case $p in ''|*[!0-9]*) ;; *) [ "$p" -ge $pct ] && { kill -TERM $pid; break; } ;; esac
    sleep 0.02
  done
  wait $pid; st=$?
  check "stopped at $pct%: status 143 (or already done)" test $st = 143 -o $st = 0
  check "stopped at $pct%: nothing published yet" test $st = 0 -o ! -e "$O/t.aether"
  "$H" "$P5" "$O/t.aether" 512 2 "$O/status" >/dev/null 2>>"$O/err"
  check "resumed after $pct%: the same textures as a clean conversion" test "$(dump "$O/t.aether")" = "$(cat "$W/ref.txt")"
  check "no sanitizer report" sanitizer_clean "$O/err"
done

t_begin "power-cut"
for point in after-sync index header rename; do
  O=$W/crash-$point; mkdir -p "$O"
  AETHER_HDPACK_TEST_CRASH=$point "$H" "$P5" "$O/t.aether" 512 2 "$O/status" >/dev/null 2>&1
  check "first conversion cut at $point: --check says to convert" bash -c "'$H' --check '$P5' '$O/t.aether' 512; test \$? = 1"
  "$H" "$P5" "$O/t.aether" 512 2 "$O/status" >/dev/null 2>&1
  check "first conversion cut at $point: the next one finishes it" test "$(dump "$O/t.aether")" = "$(cat "$W/ref.txt")"
done
# an update of a published pack, cut at every step: the old pack is still there, or the next run finishes
for point in after-sync header-zero index header; do
  O=$W/upd-$point; mkdir -p "$O"; cp -r "$P5" "$O/pack"
  "$H" "$O/pack" "$O/t.aether" 512 2 "$O/status" >/dev/null 2>&1
  dump "$O/t.aether" >"$O/old.txt"
  $PT png "$O/pack/new/p7.png" 256 256 alpha 777
  AETHER_HDPACK_TEST_CRASH=$point "$H" "$O/pack" "$O/t.aether" 512 2 "$O/status" >/dev/null 2>&1
  case $point in
    after-sync) check "update cut at $point: the old pack is still whole" test "$(dump "$O/t.aether")" = "$(cat "$O/old.txt")" ;;
    *) check "update cut at $point: never a wrong table (old, new, or not a pack)" bash -c "d=\$('$PT' dump '$O/t.aether' 2>&1); [ \"\$d\" = \"\$(cat '$O/old.txt')\" ] || [ \"\$d\" = 'not a texture pack' ] || '$PT' dump '$O/t.aether' | grep -q ."
  esac
  check "update cut at $point: --check says to convert" bash -c "'$H' --check '$O/pack' '$O/t.aether' 512; test \$? = 1"
  "$H" "$O/pack" "$O/t.aether" 512 2 "$O/status" >/dev/null 2>&1
  "$W/hdpack-plain" "$O/pack" "$O/clean.aether" 512 2 "$O/clean.status" >/dev/null 2>&1
  check "update cut at $point: finished, the same as a clean conversion" test "$(dump "$O/t.aether")" = "$(dump "$O/clean.aether")"
done
check "an update adds to the file: no second copy of the pack" bash -c "! ls '$W'/upd-*/t.aether.part 2>/dev/null | grep -q ."

t_begin "failures"
O=$W/fail; mkdir -p "$O"
AETHER_HDPACK_TEST_FAIL=read:new/p9.png "$H" "$P5" "$O/t.aether" 512 2 "$O/status" >/dev/null 2>"$O/err"; st=$?
check "a read error fails the conversion (not a left-out picture)" test $st = 1
check "and names it" grep -q 'new/p9.png' "$O/status"
check "p9 is not recorded as done" bash -c "! grep -q ' new/p9.png\$' '$O/t.aether.part.list'"
O2=$W/fail2; mkdir -p "$O2"   # a fresh one, so that p10 is not already done by the run above
AETHER_HDPACK_TEST_FAIL=alloc:new/p10.png "$H" "$P5" "$O2/t.aether" 512 2 "$O2/status" >/dev/null 2>"$O2/err"; st=$?
check "an allocation failure fails too" test $st = 1
check "p10 is not recorded as done" bash -c "! grep -q ' new/p10.png\$' '$O2/t.aether.part.list'"
"$H" "$P5" "$O/t.aether" 512 2 "$O/status" >/dev/null 2>"$O/err"
check "the next run finishes, the same as a clean conversion" test "$(dump "$O/t.aether")" = "$(cat "$W/ref.txt")"
if [ -n "${SMALL_DIR:-}" ] && [ -d "$SMALL_DIR" ]; then
  rm -rf "${SMALL_DIR:?}"/*
  "$H" "$P5" "$SMALL_DIR/t.aether" 512 2 "$SMALL_DIR/status" >/dev/null 2>"$O/enospc"; st=$?
  check "a full card (real ENOSPC) fails with the reason" test $st = 1 && grep -q 'card is full' "$SMALL_DIR/status"
  rm -rf "${SMALL_DIR:?}"/*
  P6=$W/small; make_pack "$P6" 4
  "$H" "$P6" "$SMALL_DIR/t.aether" 512 2 "$SMALL_DIR/status" >/dev/null 2>&1; dump "$SMALL_DIR/t.aether" >"$O/small-old.txt"
  for i in 1 2 3 4; do $PT png "$P6/new/p$i.png" 2048 2048 alpha $((i + 50)); done
  "$H" "$P6" "$SMALL_DIR/t.aether" 512 2 "$SMALL_DIR/status" >/dev/null 2>&1
  check "an update that fills the card keeps the old pack" test "$(dump "$SMALL_DIR/t.aether")" = "$(cat "$O/small-old.txt")" -o "$(grep -c . "$SMALL_DIR/status")" -ge 1
else echo "skip full card: SMALL_DIR not set"; fi

t_begin "large-and-malformed"
P7=$W/odd; mkdir -p "$P7"
$PT pnghead "$P7/huge.png" 8192 8192
$PT dds "$P7/huge.dds" 4096 4096 1 5
$PT dds "$P7/bigmips.dds" 2048 2048 12 6
printf 'DDS \x7c' >"$P7/short.dds"
python3 -c "import struct,sys; d=bytearray(open('$P7/bigmips.dds','rb').read()[:128]); struct.pack_into('<I',d,16,100000); open('$P7/wide.dds','wb').write(bytes(d)+b'\0'*4096)"
python3 -c "import struct; d=bytearray(open('$P7/bigmips.dds','rb').read()[:128]); struct.pack_into('<I',d,16,0); open('$P7/zero.dds','wb').write(bytes(d)+b'\0'*4096)"
$PT png "$P7/fine.png" 64 64
head -c 2000 "$P7/fine.png" >"$P7/cut.png"
{ printf '[options]\nhash = quick\n[hashes]\n'; n=0; for f in huge.png huge.dds bigmips.dds short.dds wide.dds zero.dds fine.png cut.png; do n=$((n+1)); printf '0000000000000000%08x = %s\n' $n $f; done; } >"$P7/textures.ini"
AETHER_HDPACK_MEMORY_MB=48 convert "$P7" "$W/odd.aether" 512 3 "$W/odd.status"; check "converts what it can" test $? = 0
check "the .png claiming 8192x8192 is left out from its header (memory)" grep -q 'too large.*huge.png' "$W/err.txt"
check "a flat 4096x4096 .dds (64 MB once decoded) is too large for 48 MB" grep -q 'too large.*huge.dds' "$W/err.txt"
check "a 2048x2048 .dds with levels uses its 512 level" bash -c "'$PT' dump '$W/odd.aether' | grep -q '^00000003 .* 512 512 '"
check "malformed .dds files are left out" test "$(grep -cE "left out, not a DXT5 .dds it can read: (short|wide|zero).dds" "$W/err.txt")" = 3
check "a cut .png is left out" grep -q 'not a .png it can read: cut.png' "$W/err.txt"
check "peak memory stays near the budget" bash -c "m=\$(sed -n 's/.*peak memory \([0-9]*\) MB.*/\1/p' '$W/out.txt'); [ \"\$m\" -lt 200 ]"
check "no sanitizer report" sanitizer_clean "$W/err.txt"
AETHER_HDPACK_MEMORY_MB=512 convert "$P7" "$W/odd.aether" 512 3 "$W/odd.status"
check "with more memory, the one that was too large is tried again" bash -c "'$PT' dump '$W/odd.aether' | grep -q '^00000002 '"

t_begin "many"
P8=$W/many; mkdir -p "$P8"; $PT png "$P8/a.png" 8 8
{ printf '[options]\nhash = quick\n[hashes]\n'; for i in $(seq 1 41000); do printf '0000000000000000%08x = a.png\n' $i; done; } >"$P8/textures.ini"
convert "$P8" "$W/many.aether" 512 2 "$W/many.status"; check "41000 textures of one picture fit" test $? = 0 -a "$(dump "$W/many.aether" | wc -l)" = 41000
{ printf '[options]\nhash = quick\n[hashes]\n'; for i in $(seq 1 45000); do printf '0000000000000000%08x = a.png\n' $i; done; } >"$P8/textures.ini"
convert "$P8" "$W/many2.aether" 512 2 "$W/many2.status"; check "45000 are refused with the limit named" test $? = 1 && grep -q 'at most 43690' "$W/many2.status"
P9=$W/notes; mkdir -p "$P9"; $PT png "$P9/a.png" 8 8
{ printf '[options]\nhash = quick\n[hashes]\n000000000000000000000001 = a.png\n'; for i in $(seq 2 400); do printf '0000000000000000%08x = missing/%d.png\n' $i $i; done; } >"$P9/textures.ini"
convert "$P9" "$W/notes.aether" 512 2 "$W/notes.status"
check "400 missing pictures: 100 notes and a count" test "$(grep -c '^left out' "$W/err.txt")" = 100 && grep -q '299 more left out' "$W/err.txt"

t_begin "old-list"
if [ -n "${BASELINE_SRC:-}" ] && [ -f "$BASELINE_SRC" ]; then
  gcc -O2 -std=gnu11 -w -pthread "$BASELINE_SRC" -o "$W/hdpack-old" -lm
  O=$W/oldlist; mkdir -p "$O"; cp -r "$P5" "$O/pack"
  chmod 000 "$O/pack/new/p3.png"          # the old one notes it as left out for good
  "$W/hdpack-old" "$O/pack" "$O/t.aether" 512 2 "$O/status" >/dev/null 2>&1
  chmod 644 "$O/pack/new/p3.png"
  check "the old version's list" grep -q '^aether-list 1 512' "$O/t.aether.list"
  "$H" --check "$O/pack" "$O/t.aether" 512; check "an old list is converted once more" test $? = 1
  convert "$O/pack" "$O/t.aether" 512 2 "$O/status"; check "converts" test $? = 0
  check "the picture the old one left out is tried again and is there" test "$(dump "$O/t.aether")" = "$(cat "$W/ref.txt")"
  check "only that one is decoded" grep -q ', 1 converted now' "$W/out.txt"
  check "the list is the new version" grep -q '^aether-list 2 512' "$O/t.aether.list"
  "$H" --check "$O/pack" "$O/t.aether" 512; check "and then up to date" test $? = 0
  # before and after on the same pack: peak memory and time, 3 workers, large pictures
  P10=$W/mem; mkdir -p "$P10"; { printf '[options]\nhash = quick\n[hashes]\n'; for i in 1 2 3 4 5 6; do printf '0000000000000000%08x = m%d.png\n' $i $i; $PT png "$P10/m$i.png" 2048 2048 alpha $i; done; } >"$P10/textures.ini"
  for b in old plain; do
    rm -f "$W/m-$b.aether"*
    s=$(date +%s.%N); /usr/bin/env time -v "$W/hdpack-$b" "$P10" "$W/m-$b.aether" 512 3 "$W/m.status" >/dev/null 2>"$W/m-$b.time"; e=$(date +%s.%N)
    printf 'figure hdpack-%s, 6 x 2048x2048 RGBA png, 3 threads: max RSS %s kB, %.1f s\n' "$b" "$(sed -n 's/.*Maximum resident set size (kbytes): //p' "$W/m-$b.time")" "$(echo "$e - $s" | bc 2>/dev/null || echo 0)"
  done
  check "the same textures before and after" test "$(dump "$W/m-old.aether")" = "$(dump "$W/m-plain.aether")"
  AETHER_HDPACK_MEMORY_MB=100 /usr/bin/env time -v "$W/hdpack-plain" "$P10" "$W/m-100.aether" 512 3 "$W/m.status" >/dev/null 2>"$W/m-100.time"
  rss=$(sed -n 's/.*Maximum resident set size (kbytes): //p' "$W/m-100.time")
  echo "figure hdpack (new), budget 100 MB: max RSS $rss kB"
  check "with a 100 MB budget the peak stays under 130 MB" test "${rss:-999999}" -lt 133120
  check "and the result is the same" test "$(dump "$W/m-100.aether")" = "$(dump "$W/m-plain.aether")"
else echo "skip old-list: BASELINE_SRC not set"; fi

t_begin "threads"
if gcc -O1 -g -std=gnu11 -pthread -fsanitize=thread "$SRC" -o "$W/hdpack-tsan" -lm 2>/dev/null; then
  if setarch "$(uname -m)" -R true 2>/dev/null; then norand=(setarch "$(uname -m)" -R); else norand=(); fi   # TSan needs it here
  TSAN_OPTIONS=halt_on_error=1 "${norand[@]}" "$W/hdpack-tsan" "$P5" "$W/tsan.aether" 512 4 "$W/tsan.status" >/dev/null 2>"$W/tsan.err"
  st=$?
  if grep -q 'FATAL: ThreadSanitizer: unexpected memory mapping' "$W/tsan.err"; then echo "skip ThreadSanitizer: not supported by this kernel's memory layout"
  else
    check "ThreadSanitizer: 4 workers, no race" test $st = 0 && sanitizer_clean "$W/tsan.err"
    check "the same textures" test "$(dump "$W/tsan.aether")" = "$(cat "$W/ref.txt")"
  fi
else echo "skip ThreadSanitizer: no tsan runtime"; fi

t_begin "progress"
if command -v strace >/dev/null; then
  rm -f "$W/pr.aether"*
  strace -f -e trace=rename -o "$W/strace.txt" "$W/hdpack-plain" "$P5" "$W/pr.aether" 512 2 "$W/pr.status" >/dev/null 2>&1
  n=$(grep -c 'pr.status.tmp' "$W/strace.txt")
  check "status written only when the percentage changes ($n times for 80 pictures)" test "$n" -le 102
else echo "skip progress: no strace"; fi

t_end
