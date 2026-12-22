#!/bin/bash
# Host-side regression tests: shell syntax and ShellCheck, then every suite in a throwaway privileged container
# (separate tmpfs mounts for real cross-device and full-card cases, a loop exFAT/vfat image for case-insensitive
# names, BusyBox's utilities as well as GNU's). Uses only disposable fixtures. Run from anywhere:
#   bash tests/run-host-tests.sh
set -u
cd "$(dirname "$0")/.." || exit 1
repo=$(pwd -W 2>/dev/null || pwd)
st=0
for f in port/launcher/play.sh port/setup/setup.sh port/setup/game.sh port/package.sh port/abi-check.sh port/gamefix-pin.sh tests/*.sh tests/c/*.sh tests/port/*.sh tests/hdpack/*.sh; do
  bash -n "$f" || { echo "syntax: $f"; st=1; }
done
MSYS_NO_PATHCONV=1 docker run --rm -v "$repo:/mnt:ro" -w /mnt koalaman/shellcheck:stable -x -S warning -f gcc port/launcher/play.sh port/setup/setup.sh port/setup/game.sh port/package.sh port/abi-check.sh port/gamefix-pin.sh | sed "s/^/shellcheck (not fatal): /"
MSYS_NO_PATHCONV=1 docker run --rm -v "$repo:/mnt:ro" -w /mnt koalaman/shellcheck:stable -x -S error \
  port/launcher/play.sh port/setup/setup.sh port/setup/game.sh port/package.sh port/abi-check.sh port/gamefix-pin.sh || st=1
# the converter of the audited revision (0e5d6a8), for the before/after figures and the old-list upgrade
base=$(mktemp -d); trap 'rm -rf "$base"' EXIT
if git show 0e5d6a8:tools/hdpack/hdpack.c >"$base/hdpack.c" 2>/dev/null; then cp tools/hdpack/stb_image.h "$base/"; else rm -f "$base/hdpack.c"; fi
git show 0e5d6a8:runtime/gles/rt_stretch.c >"$base/rt_stretch.c" 2>/dev/null || rm -f "$base/rt_stretch.c"
baserepo=$(cd "$base" && (pwd -W 2>/dev/null || pwd))
# the gow-psp-recomp checkout the package is built with (its source and Ghidra export only), for the Vortex fix
up=${UPSTREAM:-../gow-psp-recomp}; upm=()
[ -f "$up/runtime/rt_gamefix.c" ] && upm=(-v "$(cd "$up" && (pwd -W 2>/dev/null || pwd)):/upstream:ro")
MSYS_NO_PATHCONV=1 docker run --rm --privileged -v "$repo:/repo:ro" -v "$baserepo:/baseline:ro" "${upm[@]}" debian:trixie-slim bash /repo/tests/in-container.sh || st=1
exit $st
