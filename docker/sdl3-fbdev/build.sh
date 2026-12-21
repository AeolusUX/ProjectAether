#!/bin/bash
# Builds the second libSDL3.so.0 of the package, for handhelds with a framebuffer and no KMS/DRM display:
# KNULLI on the Allwinner H700 (Mali-G31) and A133 (PowerVR GE8300). SDL 3.4.16, the release of the
# package's main libSDL3.so.0, plus sdl3-mali-fbdev.patch: a "mali" video driver after the mali-fbdev
# driver KNULLI patches into its SDL2. Video: mali, offscreen, dummy. Audio: PulseAudio, ALSA.
# Runs in an arm64 debian:trixie-slim container, as port/package.sh:
#   docker run --rm --platform linux/arm64 -v <repo>:/work/repo -v <inputs>:/work/in debian:trixie-slim \
#       bash /work/repo/docker/sdl3-fbdev/build.sh
# Reads /work/in/glibc-2.28 (docker/glibc-2.28/get.sh), so it loads on glibc 2.28 like the game, and
# /work/in/SDL3-3.4.16.tar.gz if it is there (otherwise downloads it). Writes /work/in/sdl3-fbdev/libSDL3.so.0,
# where package.sh takes it from.
# On a PC without an arm64 container: CROSS=aarch64-linux-gnu- with the arm64 -dev packages below installed.
set -euo pipefail
IN=${IN:-/work/in}
REPO=${REPO:-/work/repo}
OUT=${OUT:-$IN/sdl3-fbdev}
O=$IN/glibc-2.28
VERSION=3.4.16
SHA256=7322236cd12090c3eb40b9728be4d49c76f66ad17d04369584d4ecad5cf77c68
[ -f "$O/libc.so.6" ] || { echo "Run docker/glibc-2.28/get.sh first: $O is missing." >&2; exit 1; }
if [ -z "${CROSS:-}" ]; then
    export DEBIAN_FRONTEND=noninteractive
    apt-get update >/dev/null
    apt-get install -y --no-install-recommends gcc cmake ninja-build pkgconf patch curl ca-certificates \
        libasound2-dev libpulse-dev libudev-dev binutils >/dev/null
fi
W=$(mktemp -d)
trap 'rm -rf -- "$W"' EXIT
tarball=$IN/SDL3-$VERSION.tar.gz
if [ ! -f "$tarball" ]; then
    curl -fsSL -o "$W/SDL3-$VERSION.tar.gz" "https://github.com/libsdl-org/SDL/releases/download/release-$VERSION/SDL3-$VERSION.tar.gz"
    tarball=$W/SDL3-$VERSION.tar.gz
fi
echo "$SHA256  $tarball" | sha256sum -c - >/dev/null || { echo "$tarball is not the SDL $VERSION release." >&2; exit 1; }
tar xzf "$tarball" -C "$W"
S=$W/SDL3-$VERSION
patch -d "$S" -p1 --quiet <"$REPO/docker/sdl3-fbdev/sdl3-mali-fbdev.patch"
tc=()
if [ -n "${CROSS:-}" ]; then
    cat >"$W/toolchain.cmake" <<T
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER ${CROSS}gcc)
set(CMAKE_LIBRARY_ARCHITECTURE aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu /)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
T
    tc=(-DCMAKE_TOOLCHAIN_FILE="$W/toolchain.cmake")
    export PKG_CONFIG_LIBDIR=/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig
fi
# glibc 2.28's C library to link against, as setup-ui in package.sh; the header keeps glibc 2.38's
# __isoc23_* redirections out. SDL's own checks link the same way, so it uses its own strlcpy and the like.
OLD="-B $O -L $O"
cmake -S "$S" -B "$W/b" -G Ninja "${tc[@]}" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="-include $REPO/runtime/gles/glibc-compat.h ${EXTRA_CFLAGS:-}" \
    -DCMAKE_EXE_LINKER_FLAGS="$OLD" -DCMAKE_SHARED_LINKER_FLAGS="$OLD -Wl,--as-needed" \
    -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_INSTALL=OFF -DSDL_UNIX_CONSOLE_BUILD=ON \
    -DSDL_MALI_FBDEV=ON -DSDL_KMSDRM=OFF -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_VULKAN=OFF -DSDL_OPENGL=OFF \
    -DSDL_OPENGLES=ON -DSDL_GPU=OFF -DSDL_RPI=OFF -DSDL_ROCKCHIP=OFF -DSDL_OPENVR=OFF \
    -DSDL_ALSA=ON -DSDL_ALSA_SHARED=ON -DSDL_PULSEAUDIO=ON -DSDL_PULSEAUDIO_SHARED=ON -DSDL_PIPEWIRE=OFF \
    -DSDL_JACK=OFF -DSDL_SNDIO=OFF -DSDL_HIDAPI=OFF -DSDL_LIBUDEV=ON -DSDL_DBUS=OFF -DSDL_IBUS=OFF \
    -DSDL_FRIBIDI=OFF -DSDL_LIBTHAI=OFF -DSDL_CAMERA=OFF -DSDL_TRAY=OFF >"$W/cmake.log" ||
    { cat "$W/cmake.log" >&2; exit 1; }
grep -E 'Video drivers|Audio drivers|Joystick drivers' "$W/cmake.log"
grep -q 'Video drivers: .*mali' "$W/cmake.log" || { echo "The mali video driver is not in the build." >&2; exit 1; }
ninja -C "$W/b" >"$W/ninja.log" || { tail -40 "$W/ninja.log" >&2; exit 1; }
lib=$(ls "$W"/b/libSDL3.so.0.* | head -1)
if objdump -T "$lib" | grep -qE 'GLIBC_2\.(29|[3-9][0-9])'; then echo "$lib needs glibc newer than 2.28" >&2; exit 1; fi
mkdir -p "$OUT"
${CROSS:-}strip --strip-unneeded -o "$OUT/libSDL3.so.0.tmp" "$lib"
mv -f "$OUT/libSDL3.so.0.tmp" "$OUT/libSDL3.so.0"
cp "$S/LICENSE.txt" "$OUT/LICENSE.sdl3.txt"
sha256sum "$OUT/libSDL3.so.0"
