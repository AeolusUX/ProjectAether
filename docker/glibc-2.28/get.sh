#!/bin/bash
# The C library files the port links against: glibc 2.28 from Debian 10 (buster), the same floor as
# the Dragon's Crown port, so the game and the setup screen also start on older firmwares
# (ArkOS has 2.30). Run once, before port/package.sh:
#   docker run --rm --platform linux/arm64 -v <repo>:/work/repo -v <inputs>/glibc-2.28:/out debian:buster-slim bash /work/repo/docker/glibc-2.28/get.sh
# package.sh reads the result from /work/in/glibc-2.28.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
# buster has moved to the archive
cat >/etc/apt/sources.list <<S
deb http://archive.debian.org/debian buster main
deb http://archive.debian.org/debian-security buster/updates main
S
rm -f /etc/apt/sources.list.d/*
apt-get -o Acquire::Check-Valid-Until=false update >/dev/null
apt-get install -y --no-install-recommends libc6-dev >/dev/null
[ "$(dpkg-query -W -f '${Version}' libc6)" = "$(dpkg-query -W -f '${Version}' libc6-dev)" ]
L=/usr/lib/aarch64-linux-gnu
cp -L $L/{crt1,crti,crtn}.o $L/libc_nonshared.a /lib/aarch64-linux-gnu/{libc.so.6,libm.so.6,libpthread.so.0,libdl.so.2} /lib/ld-linux-aarch64.so.1 /out/
# what gcc -lc, -lm, -lpthread and -ldl look for, pointing at the files above
echo 'GROUP ( libc.so.6 libc_nonshared.a AS_NEEDED ( ld-linux-aarch64.so.1 ) )' >/out/libc.so
echo 'INPUT ( libm.so.6 )' >/out/libm.so
echo 'INPUT ( libpthread.so.0 )' >/out/libpthread.so
echo 'INPUT ( libdl.so.2 )' >/out/libdl.so
dpkg-query -W libc6 >/out/VERSION
cp /usr/share/doc/libc6/copyright /out/libc6-copyright.txt
ls /out
