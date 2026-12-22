#!/bin/bash
# tools/hdpack/texpack.h on its own, built with AddressSanitizer and UndefinedBehaviorSanitizer
set -u
d=$(dirname "$0")
command -v gcc >/dev/null || { echo "skip texpack: no gcc"; exit 0; }
o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
gcc -O1 -g -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all "$d/test_texpack.c" -o "$o/t" || exit 1
ASAN_OPTIONS=detect_leaks=1 "$o/t"
