#!/bin/bash
# Host-side regression tests: shell syntax and ShellCheck, then every suite in a throwaway privileged container
# (separate tmpfs mounts for real cross-device and full-card cases, a loop exFAT/vfat image for case-insensitive
# names, BusyBox's utilities as well as GNU's). Uses only disposable fixtures. Run from anywhere:
#   bash tests/run-host-tests.sh
set -u
cd "$(dirname "$0")/.." || exit 1
repo=$(pwd -W 2>/dev/null || pwd)
st=0
for f in port/launcher/play.sh port/setup/setup.sh port/setup/game.sh port/package.sh tests/*.sh tests/port/*.sh; do
  bash -n "$f" || { echo "syntax: $f"; st=1; }
done
MSYS_NO_PATHCONV=1 docker run --rm -v "$repo:/mnt:ro" -w /mnt koalaman/shellcheck:stable -x -S warning -f gcc port/launcher/play.sh port/setup/setup.sh port/setup/game.sh port/package.sh | sed "s/^/shellcheck (not fatal): /"
MSYS_NO_PATHCONV=1 docker run --rm -v "$repo:/mnt:ro" -w /mnt koalaman/shellcheck:stable -x -S error \
  port/launcher/play.sh port/setup/setup.sh port/setup/game.sh port/package.sh || st=1
MSYS_NO_PATHCONV=1 docker run --rm --privileged -v "$repo:/repo:ro" debian:trixie-slim bash /repo/tests/in-container.sh || st=1
exit $st
