#!/bin/bash
# Runs the host-side test suites inside a throwaway Debian container (tests/run-host-tests.sh starts it).
# Needs --privileged for the separate mounts and the case-insensitive loop file system; without it those
# cases are skipped and say so.
set -u
export REPO=${REPO:-/repo} DEBIAN_FRONTEND=noninteractive
apt-get update -qq >/dev/null && apt-get install -y -qq --no-install-recommends \
  python3 busybox dosfstools exfatprogs gcc libc6-dev procps util-linux file time strace bc binutils libgles-dev libsdl3-dev >/dev/null || { echo "apt-get failed"; exit 1; }
id t >/dev/null 2>&1 || useradd -m -u 1000 t
mkdir -p /x/xdev/aethercoo /x/small/aethercoo /x/ci /x/hd
chown t /x/xdev /x/small /x
mounts=1
mount -t tmpfs -o size=64m,mode=1777 tmpfs /x/xdev/aethercoo 2>/dev/null &&
  mount -t tmpfs -o size=1m,mode=1777 tmpfs /x/small/aethercoo 2>/dev/null &&
  mount -t tmpfs -o size=3m,mode=1777 tmpfs /x/hd 2>/dev/null || mounts=0
ci=
if [ $mounts = 1 ]; then
  truncate -s 64M /x/ci.img
  if mkfs.exfat /x/ci.img >/dev/null 2>&1 && mount -o loop,uid=1000,gid=1000 /x/ci.img /x/ci 2>/dev/null; then ci=/x/ci
  elif mkfs.vfat /x/ci.img >/dev/null 2>&1 && mount -o loop,uid=1000,gid=1000 /x/ci.img /x/ci 2>/dev/null; then ci=/x/ci; fi
fi
echo "separate mounts: $mounts, case-insensitive: ${ci:-none} $(stat -f -c %T /x/ci 2>/dev/null)"
mkdir -p /bb && for a in $(busybox --list); do case $a in sh|ash|bash) ;; *) ln -sf /bin/busybox /bb/$a ;; esac; done
as_t() { setpriv --reuid=1000 --regid=1000 --init-groups env HOME=/home/t PATH="$PATH" "$@"; }
clean() { rm -rf /x/xdev/aethercoo/* /x/xdev/aethercoo/.[!.]* /x/xdev/aether-coo /x/small/aethercoo/* /x/small/aethercoo/.[!.]* /x/small/aether-coo 2>/dev/null; }
status=0
run() { echo "=== $*"; "$@" || status=1; }
env_t=(env REPO="$REPO")
[ $mounts = 1 ] && env_t+=(XDEV_DIR=/x/xdev SMALL_DIR=/x/small)
[ -n "$ci" ] && env_t+=(CI_DIR="$ci")
clean; run as_t "${env_t[@]}" bash "$REPO/tests/port/test-migration.sh"
clean; run as_t "${env_t[@]}" PATH="/bb:$PATH" bash "$REPO/tests/port/test-migration.sh"   # BusyBox's cp, mv, cmp, find, stat, flock ...
run as_t env REPO="$REPO" bash "$REPO/tests/port/test-setup.sh"
run as_t env REPO="$REPO" PATH="/bb:$PATH" bash "$REPO/tests/port/test-setup.sh"
run as_t env REPO="$REPO" bash "$REPO/tests/port/test-abi.sh"
run as_t env REPO="$REPO" bash "$REPO/tests/port/test-gamefix-pin.sh"
run as_t env REPO="$REPO" bash "$REPO/tests/port/test-translate-regional.sh"
hd_env=(env REPO="$REPO")
[ $mounts = 1 ] && hd_env+=(SMALL_DIR=/x/hd)
[ -f /baseline/hdpack.c ] && hd_env+=(BASELINE_SRC=/baseline/hdpack.c)   # the audited revision's, for before/after
run as_t "${hd_env[@]}" bash "$REPO/tests/hdpack/test-hdpack.sh"
for t in "$REPO"/tests/c/run-*.sh; do [ -f "$t" ] && run as_t env REPO="$REPO" bash "$t"; done
echo "=== overall: $([ $status = 0 ] && echo PASS || echo FAIL)"
exit $status
