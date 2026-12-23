#!/bin/bash
# Makes the port folder (no game data in it): runs in an arm64 debian:trixie container, after docker/arm64-build/build.sh.
#   /work/in, /work/out: as for build.sh   /work/repo: this repository   /work/upstream: gow-psp-recomp   /work/pkg: the result
set -euo pipefail
target=${1:-coo}
case "$target" in
    coo) port_id=aethercoo; game_id=UCUS98653; eu_ids=UCES00842; title='Chains of Olympus'; releasedate=20080304T000000 ;;
    gos) port_id=aethergos; game_id=UCUS98737; eu_ids='UCES01401 or UCES01473'; title='Ghost of Sparta'; releasedate=20101102T000000 ;;
    *) echo "Usage: $0 [coo|gos]" >&2; exit 2 ;;
esac
A=/work/pkg/$port_id
launcher="Aether $title.sh"
if [ -e "$A" ] || [ -e "/work/pkg/$launcher" ]; then
    echo "Choose a fresh output directory for $port_id." >&2
    exit 1
fi
export DEBIAN_FRONTEND=noninteractive
apt-get update >/dev/null
apt-get install -y --no-install-recommends gcc-14 binutils tcc libc6-dev libstdc++-14-dev libgles-dev python3 >/dev/null
R=/work/in/.local/share/project-bifrost
L=/usr/lib/aarch64-linux-gnu; G=/usr/lib/gcc/aarch64-linux-gnu/14
# glibc 2.28 from Debian 10 (docker/glibc-2.28/get.sh), as the Dragon's Crown port: the game and the setup screen link against it,
# so they also start on firmwares older than this container
O=/work/in/glibc-2.28
[ -f $O/libc.so.6 ] || { echo "Run docker/glibc-2.28/get.sh first: $O is missing." >&2; exit 1; }
# the oldest userspace supported (Debian 10's glibc, libstdc++ and libgcc_s), to check the result against: never shipped
REF=/work/in/abi-ref
[ -f $REF/libc.so.6 ] && [ -f $REF/libstdc++.so.6 ] && [ -f $REF/libgcc_s.so.1 ] || { echo "Run docker/abi-ref/get.sh first: $REF is missing." >&2; exit 1; }
OLD_GLIBC="-include /work/repo/runtime/gles/glibc-compat.h -B $O -L $O"
mkdir -p $A/{gamedata,textures,lib,runtime,tools/bin,tools/lib,setup/recomp,setup/include,setup/include-gcc,setup/include-tcc,licenses}
cp "/work/repo/port/launcher/$launcher" /work/pkg/
cp /work/repo/port/launcher/play.sh /work/repo/port/ui/RussoOne-Regular.ttf $A/
# the first-launch logo, with the game's name under it
if [ "$port_id" = aethercoo ]; then cp /work/repo/port/ui/logo.png "$A/"; else cp /work/repo/port/ui/logo-gos.png "$A/logo.png"; fi
cp /work/repo/port/launcher/{settings-default,controls,controls-knulli}.txt $A/setup/
cp /work/repo/runtime/gles/roboto-LICENSE.txt $A/licenses/Roboto-Apache-2.0.txt
cp /work/repo/port/setup/{setup.sh,translate.py,analyze.py,vfpu_aot.py,game.sh,executables.txt} $A/setup/
cp /work/repo/port/setup/include/*.h $A/setup/include/
cp /work/upstream/recomp/{allegrex,emitc,pspelf}.py /work/upstream/recomp/runtime_funcs.json $A/setup/recomp/
printf '%s\n' "$game_id" >"$A/setup/game-id"
cp "/work/upstream/re/out/recomp/${game_id}_EBOOT.BIN.recomp.json" "$A/setup/$game_id.recomp.json"
if [ "$port_id" = aethergos ]; then
    # UCUS98737 guest functions sampled on the Atlantis deck and during the opening fight.
    cp /work/repo/port/setup/hot-functions-gos.txt "$A/setup/hot-functions.txt"
else
    cp /work/repo/port/setup/hot-functions.txt "$A/setup/"
fi
cp /work/upstream/re/out/psp_nids_ppsspp.tsv $A/setup/psp_nids.tsv
cp $R/coo-first-boot.bdG6Ku/inl-include/psp_rt.h $A/setup/include-gcc/
# tcc inlines neither functions nor memcpy: its guest memory access is plain macros
python3 - $A/setup/include-gcc/psp_rt.h $A/setup/include-tcc/psp_rt.h <<'PY'
import sys
s = open(sys.argv[1]).read()
a = s.index("static inline __attribute__((always_inline)) uint8_t *rt_ptr"); b = s.index("static inline uint32_t rt_lwl")
open(sys.argv[2], "w").write(s[:a] + """#define rt_ptr(a) (rt_mem + ((a) & RT_ADDR_MASK))
#define rt_r32(a) (*(uint32_t *)rt_ptr(a))
#define rt_r16(a) ((uint32_t)*(uint16_t *)rt_ptr(a))
#define rt_r8(a) ((uint32_t)*rt_ptr(a))
#define rt_w32(a, v) ((void)(*(uint32_t *)rt_ptr(a) = (v)))
#define rt_w16(a, v) ((void)(*(uint16_t *)rt_ptr(a) = (uint16_t)(v)))
#define rt_w8(a, v) ((void)(*rt_ptr(a) = (uint8_t)(v)))

""" + s[b:])
PY
# build tools, started through their own loader and libraries
cp -L /usr/libexec/gcc/aarch64-linux-gnu/14/cc1 /usr/bin/as /usr/bin/ld.bfd /usr/bin/tcc $A/tools/bin/
cp /work/tools-in/gow_disc $A/tools/bin/
for f in $A/tools/bin/*; do ldd "$f" | awk '/=> \//{print $3}'; done | sort -u | xargs -I{} cp -L {} $A/tools/lib/
cp -L /lib/ld-linux-aarch64.so.1 $A/tools/lib/
# the runtime's objects and the libraries to link against
cp /work/out/rt/{rt_host,rt_gpu_gles,gl_proxy,bifrost_timeline,bifrost_prof,rt_audio-r36s,rt_stretch,rt_hle-r36s,rt_gesoft-r36s,rt_thread-r36s,rt_ge,rt_vfpu,rt_sas,rt_mpeg-r36s,rt_frames-r36s,bifrost_runinfo}.o $A/runtime/
cp $R/ge-rebuild.CeQYHJ/bundle/lib/*.a $A/runtime/
if [ "$port_id" = aethergos ]; then
    # The Vortex fix: this repository's copy of upstream's rt_gamefix.c, with its guest-memory checks. It hooks
    # FUN_00261854 of the GoS program, so the upstream checkout must still be the one it was made from: the same
    # rt_gamefix.c, the hook at the same address, and the same function there (its fingerprint from upstream's
    # Ghidra export). A different checkout stops the package here, to be looked at, instead of shipping a hook
    # for a function that moved.
    bash /work/repo/port/gamefix-pin.sh /work/upstream || exit 1
    aarch64-linux-gnu-gcc-14 -O2 -ffp-contract=off -include /work/repo/runtime/gles/glibc-compat.h -I /work/upstream/runtime \
        -c /work/repo/runtime/gamefix/rt_gamefix.c -o "$A/runtime/rt_gamefix.o"
fi
cp $O/{crt1,crti,crtn}.o $O/libc_nonshared.a $G/{crtbegin.o,crtend.o,libgcc.a} $A/runtime/
cp -L $O/{libc.so.6,libm.so.6,libpthread.so.0,libdl.so.2} $A/runtime/
cp -L $L/{libgcc_s.so.1,libstdc++.so.6,libGLESv2.so.2} $A/runtime/
cp /work/in/usr/lib/aarch64-linux-gnu/libSDL3.so.0.4.16 $A/lib/libSDL3.so.0
# KNULLI on the H700 and A133 have a framebuffer and no KMS/DRM display: a second SDL 3.4.16 with a framebuffer
# video driver (docker/sdl3-fbdev/build.sh), which play.sh puts first on those handhelds
F=/work/in/sdl3-fbdev
[ -f $F/libSDL3.so.0 ] || { echo "Run docker/sdl3-fbdev/build.sh first: $F/libSDL3.so.0 is missing." >&2; exit 1; }
mkdir -p $A/lib/fbdev
cp $F/libSDL3.so.0 $A/lib/fbdev/
# a .a with the same members as a replaced object is searched last, as in build.sh
libs=$(while IFS= read -r i; do case "$i" in lib/lib*.a) echo "${i#lib/}";; esac; done <$R/ge-rebuild.CeQYHJ/bundle/link-inputs.txt | tr '\n' ' ')
objs=$(cd $A/runtime && ls rt_*.o gl_proxy.o bifrost_*.o | tr '\n' ' ')
echo "-dynamic-linker /lib/ld-linux-aarch64.so.1 --hash-style=gnu --eh-frame-hdr --allow-shlib-undefined -z noexecstack --strip-debug crt1.o crti.o crtbegin.o @GAME@ $objs $libs ../lib/libSDL3.so.0 libGLESv2.so.2 libstdc++.so.6 libm.so.6 libgcc.a libgcc_s.so.1 libpthread.so.0 libdl.so.2 libc.so.6 libc_nonshared.a libgcc.a crtend.o crtn.o" >$A/runtime/link.rsp
aarch64-linux-gnu-gcc-14 -O2 $OLD_GLIBC -I $R/ge-rebuild.CeQYHJ/include /work/repo/port/ui/setup-ui.c -o $A/setup-ui $A/lib/libSDL3.so.0 -lm -Wl,--allow-shlib-undefined
aarch64-linux-gnu-gcc-14 -O3 -std=gnu11 -w -mcpu=cortex-a35 -pthread $OLD_GLIBC /work/repo/tools/hdpack/hdpack.c -o $A/hdpack -lm
# fail here rather than on an older handheld: what each program and library needs, against the oldest userspace,
# with either SDL; and a game linked as setup.sh links it there, with a stand-in for the game's own code
printf 'int aether_abi_stand_in;\n' | aarch64-linux-gnu-gcc-14 -x c -c - -o /tmp/abi-stand-in.o
(cd $A/runtime && ${LD:-ld.bfd} -o /tmp/abi-game $(sed "s#@GAME@#/tmp/abi-stand-in.o#" link.rsp) --unresolved-symbols=ignore-all) || { echo "The trial link of the game failed." >&2; exit 1; }
bash /work/repo/port/abi-check.sh --ref $REF --lib $A/lib $A/setup-ui $A/hdpack $A/lib/libSDL3.so.0 /tmp/abi-game
bash /work/repo/port/abi-check.sh --ref $REF --lib $A/lib/fbdev $A/lib/fbdev/libSDL3.so.0 $A/setup-ui
bash /work/repo/port/abi-check.sh --private $A/tools  # the build tools, with their own loader and libraries
rm -f /tmp/abi-game /tmp/abi-stand-in.o
cp /work/upstream/LICENSE $A/licenses/gow-psp-recomp-GPL-3.0.txt
cp /work/repo/port/ui/RussoOne-OFL.txt $A/licenses/
cp $O/libc6-copyright.txt $A/licenses/glibc-2.28.txt
for p in gcc-14 binutils tcc libc6 libgmp10 libmpfr6 libmpc3 libisl23 libzstd1 zlib1g; do [ -f /usr/share/doc/$p/copyright ] && cp -L /usr/share/doc/$p/copyright $A/licenses/$p.txt; done
# one LICENSE.<component>.txt per bundled library PortMaster checks for by name
cp /work/in/usr/share/doc/libsdl3-0/copyright $A/licenses/LICENSE.sdl3.txt
cp $F/LICENSE.sdl3.txt $A/licenses/sdl3-fbdev-zlib.txt  # lib/fbdev: SDL with docker/sdl3-fbdev/sdl3-mali-fbdev.patch
cp -L /usr/share/doc/libc6/copyright $A/licenses/LICENSE.ld-linux-aarch64.txt
cp -L /usr/share/doc/libbinutils/copyright $A/licenses/LICENSE.bfd.txt
cp -L /usr/share/doc/libsframe1/copyright $A/licenses/LICENSE.sframe.txt
cp -L /usr/share/doc/libjansson4/copyright $A/licenses/LICENSE.jansson.txt
echo "Put your own God of War: $title ISO in this folder: the US version ($game_id), or the European one ($eu_ids, not yet tried on a European disc)." >$A/gamedata/README.txt
cat >$A/textures/README.txt <<T
HD textures (optional). Put a PPSSPP texture pack for $game_id here: its textures.ini and the folders next to it,
or the whole $game_id folder. The next launch converts it, which takes a few minutes, and then starts the game.
After a change to the pack only the changed pictures are converted. Empty this folder to go back to the game's
own textures. Only packs with .png or .dds (DXT5) files and "hash = quick" work.
A .aether file made with tools/hdpack on a PC works too, without a pack next to it.
T
# PortMaster's layout: its metadata files go inside the port folder, as PortMaster places them on install

# the cover: box art from /work/in/cover-coo.jpg (640x480, kept out of the repository: it is Sony's art),
# else the Aether logo with the game's name
if [ -f "/work/in/cover-$target.jpg" ]; then cp "/work/in/cover-$target.jpg" "$A/cover.jpg"; else cp "/work/repo/port/portmaster/cover-$target.jpg" "$A/cover.jpg"; fi
# a real capture from the handheld, kept outside the repository: /work/in/screenshot-coo.jpg, 640x480; else the cover
if [ -f "/work/in/screenshot-$target.jpg" ]; then cp "/work/in/screenshot-$target.jpg" "$A/screenshot.jpg"; else cp "$A/cover.jpg" "$A/screenshot.jpg"; fi
desc="God of War: $title, as a native ARM64 port with OpenGL ES. The first launch builds the game from your own ISO."
inst="Put your own God of War: $title ISO or CHD (US version $game_id, or European $eu_ids as a preview) in ports/$port_id/gamedata. The first launch builds the game on the handheld, which takes a few minutes."
cat >"$A/port.json" <<J
{
    "version": 4,
    "name": "$port_id.zip",
    "items": ["$launcher", "$port_id"],
    "items_opt": [],
    "attr": {
        "title": "God of War: $title (Project Aether)",
        "porter": ["AeolusUX"],
        "desc": "$desc",
        "inst": "$inst",
        "genres": ["action", "adventure"],
        "image": {"screenshot": "screenshot.jpg", "cover": "cover.jpg"},
        "rtr": false,
        "exp": false,
        "runtime": [],
        "store": [],
        "availability": "paid",
        "reqs": [],
        "arch": ["aarch64"],
        "min_glibc": "2.28"
    }
}
J
cat >"$A/gameinfo.xml" <<X
<?xml version="1.0"?>
<gameList>
  <game>
    <path>./$launcher</path>
    <name>God of War: $title</name>
    <desc>$desc</desc>
    <developer>Project Aether</developer>
    <releasedate>$releasedate</releasedate>
    <genre>Action</genre>
    <image>./$port_id/cover.jpg</image>
  </game>
</gameList>
X
cat >"$A/README.md" <<M
## Notes

Project Aether: God of War: $title on Linux handhelds. Not an official PortMaster port.

$inst Supply only a disc image of a copy you own: the package contains no game files and no game code.

Thanks to the gow-psp-recomp project, which this port builds on, and to the PortMaster team for the launcher conventions.
Source and issues: https://github.com/AeolusUX/ProjectAether

## Controls

| Button | Action |
|--|--|
| FN, or L2 + R2 | Settings menu |
| Hold R2 | Fast forward |
| Select + Start | Close the game (hold for a second during a load) |
M
cat $A/setup/{translate.py,analyze.py,vfpu_aot.py,executables.txt,hot-functions.txt,game-id,"$game_id".recomp.json,recomp/*,include/*,include-gcc/*,include-tcc/*} $A/tools/bin/{cc1,tcc} | sha256sum | cut -c1-16 >$A/setup/CODE_VERSION
(cd $A && find . -type f ! -name VERSION | sort | xargs sha256sum | sha256sum | cut -c1-16 >/tmp/v && mv /tmp/v VERSION)
chmod +x "/work/pkg/$launcher" $A/*.sh $A/setup/*.sh $A/setup-ui $A/hdpack $A/tools/bin/* $A/tools/lib/ld-linux-aarch64.so.1
du -sh $A $A/*
