#!/bin/bash
# The oldest userspace the port supports, for port/abi-check.sh only (nothing of it is shipped or linked):
# Debian 10 (buster) arm64's glibc 2.28, libstdc++ (GCC 8) and libgcc_s, the floor the port is built for.
# Runs in an amd64 or arm64 debian:buster-slim container; downloads the packages without installing them:
#   docker run --rm --platform linux/amd64 -v <repo>:/work/repo -v <inputs>/abi-ref:/out debian:buster-slim bash /work/repo/docker/abi-ref/get.sh
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
cat >/etc/apt/sources.list <<S
deb http://archive.debian.org/debian buster main
deb http://archive.debian.org/debian-security buster/updates main
S
rm -f /etc/apt/sources.list.d/*
dpkg --add-architecture arm64
apt-get -o Acquire::Check-Valid-Until=false update >/dev/null
cd /tmp
apt-get download libc6:arm64 libstdc++6:arm64 libgcc1:arm64 >/dev/null
rm -rf /tmp/x && mkdir /tmp/x
for d in ./*.deb; do dpkg-deb -x "$d" /tmp/x; done
for f in lib/aarch64-linux-gnu/libc.so.6 lib/aarch64-linux-gnu/libm.so.6 lib/aarch64-linux-gnu/libpthread.so.0 \
         lib/aarch64-linux-gnu/libdl.so.2 lib/aarch64-linux-gnu/librt.so.1 lib/aarch64-linux-gnu/libgcc_s.so.1 \
         usr/lib/aarch64-linux-gnu/libstdc++.so.6 lib/ld-linux-aarch64.so.1; do cp -L "/tmp/x/$f" /out/; done
ls ./*.deb | sed 's|^\./||' >/out/VERSION
ls /out
