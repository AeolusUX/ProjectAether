#!/bin/bash
# runtime/gles/rt_hd_load.h without GL, built with AddressSanitizer and UndefinedBehaviorSanitizer, on
# synthetic pictures and packs made here by tests/hdpack/packtool.py and tools/hdpack (no game data)
set -u
d=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$d/../.." && pwd)
command -v gcc >/dev/null && command -v python3 >/dev/null || { echo "skip hd_load: gcc or python3 missing"; exit 0; }
o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
pt() { python3 "$repo/tests/hdpack/packtool.py" "$@"; }
F=$o/f; mkdir -p "$F/raw/real" "$F/rawq" "$F/sel" "$F/nest/UCUS98737" "$F/nest2/UCUS98653" "$F/nest3/UCES01401" "$F/UCUS98653" "$F/noquick"
pt png "$F/raw/ok.png" 256 256 alpha
pt png "$F/raw/k4.png" 4096 4096
pt pnghead "$F/raw/big.png" 8192 8192
pt dds "$F/raw/mips.dds" 2048 2048 12
python3 -c "import struct; d=bytearray(128); d[0:4]=b'DDS '; struct.pack_into('<IIIII',d,4,124,0x1007,8192,8192,0); struct.pack_into('<I',d,28,1); d[84:88]=b'DXT5'; open('$F/raw/flat.dds','wb').write(bytes(d)+b'\0'*4096)"
head -c 2000 "$F/raw/ok.png" >"$F/raw/cut.png"
pt png "$F/out.png" 16 16
ln -s ok.png "$F/raw/link.png"
cp "$F/raw/ok.png" "$F/raw/real/ok.png"; ln -s real "$F/raw/sub"
{ printf '[options]\nhash = quick\n[hashes]\n'
  printf '000000000000000000000001 = missing2.png\n000000000000000000000001 = ok.png\n'
  n=1; for f in k4.png big.png link.png mips.dds flat.dds cut.png missing.png ../out.png sub/ok.png; do n=$((n+1)); printf '0000000000000000%08x = %s\n' $n $f; done; } >"$F/raw/textures.ini"
{ printf '[options]\nhash = quick\n[hashes]\n'; for i in $(seq 1 30); do pt png "$F/rawq/p$i.png" 512 512 alpha $i; printf '0000000000000000%08x = p%d.png\n' $i $i; done; } >"$F/rawq/textures.ini"
cp "$F/raw/textures.ini" "$F/nest/UCUS98737/"; cp "$F/raw/ok.png" "$F/nest/UCUS98737/"
grep -v '^hash' "$F/raw/textures.ini" >"$F/noquick/textures.ini"; cp "$F/raw/ok.png" "$F/noquick/"
gcc -O2 -std=gnu11 -w -pthread "$repo/tools/hdpack/hdpack.c" -o "$o/hdpack" -lm || exit 1
"$o/hdpack" "$F/rawq" "$F/p.aether" 512 2 >/dev/null 2>&1 || { echo "hdpack failed"; exit 1; }
cp "$F/p.aether" "$F/cut.aether"; cp "$F/p.aether" "$F/sel/a.aether"; cp "$F/p.aether" "$F/sel/b.aether"; cp "$F/p.aether" "$F/nest2/UCUS98653/a.aether"; cp "$F/p.aether" "$F/nest3/UCES01401/a.aether"
python3 -c "
import struct
d=bytearray(open('$F/p.aether','rb').read())
a=struct.unpack_from('<I',d,16)[0]; b=struct.unpack_from('<I',d,40)[0]
struct.pack_into('<I',d,16,b); struct.pack_into('<I',d,40,a)
open('$F/bad.aether','wb').write(bytes(d))"
gcc -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-function -pthread -fsanitize=address,undefined -fno-sanitize-recover=all \
  "$d/test_hd_load.c" -o "$o/t" -lm 2>"$o/cc.err" || { cat "$o/cc.err"; exit 1; }
grep -v stb_image "$o/cc.err" | grep -E 'warning' | head
ASAN_OPTIONS=detect_leaks=0 "$o/t" "$F"
st=$?
# the queue between the threads once more under ThreadSanitizer (it needs address randomisation off here)
cp "$F/p.aether" "$F/cut.aether"   # the first run cut it
if gcc -O1 -g -std=gnu11 -w -pthread -fsanitize=thread "$d/test_hd_load.c" -o "$o/tt" -lm 2>/dev/null; then
  if setarch "$(uname -m)" -R true 2>/dev/null; then run=(setarch "$(uname -m)" -R); else run=(); fi
  TSAN_OPTIONS=halt_on_error=1 "${run[@]}" "$o/tt" "$F" >"$o/tsan.txt" 2>&1; ts=$?
  if grep -q 'unexpected memory mapping' "$o/tsan.txt"; then echo "skip ThreadSanitizer: not supported by this kernel's memory layout"
  elif [ $ts = 0 ] && ! grep -q 'WARNING: ThreadSanitizer' "$o/tsan.txt"; then echo "ok   ThreadSanitizer: no data race ($(tail -1 "$o/tsan.txt"))"
  else grep -A20 "WARNING: ThreadSanitizer" "$o/tsan.txt" | head -40; tail -5 "$o/tsan.txt"; echo "FAIL ThreadSanitizer (status $ts)"; st=1; fi
else echo "skip ThreadSanitizer: this gcc cannot build with it"; fi
exit $st
