# shellcheck shell=bash
# Small helpers for the shell tests: tests/run-host-tests.sh runs them in a throwaway container.
# Every fixture lives under a fresh temporary folder: no test reads or writes a real install, save or game file.
T_PASS=0 T_FAIL=0 T_NAME=
REPO=${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}
t_begin() { T_NAME=$1; }
t_ok() { T_PASS=$((T_PASS + 1)); printf 'ok   %s: %s\n' "$T_NAME" "$1"; }
t_bad() { T_FAIL=$((T_FAIL + 1)); printf 'FAIL %s: %s\n' "$T_NAME" "$1"; }
check() { local what=$1; shift; if "$@"; then t_ok "$what"; else t_bad "$what"; fi; }
same() { cmp -s -- "$1" "$2"; }
t_end() {
  echo "$T_PASS passed, $T_FAIL failed"
  [ "$T_FAIL" = 0 ]
}
# a listing of a tree: path, kind and content hash of every entry, to compare two runs
tree_sig() (
  cd "$1" && find . -mindepth 1 \( -name .move-state -o -name move.log \) -prune -o -print0 | LC_ALL=C sort -z | while IFS= read -r -d '' f; do
    if [ -L "$f" ]; then printf '%q L %s\n' "$f" "$(readlink "$f")"
    elif [ -d "$f" ]; then printf '%q D\n' "$f"
    else printf '%q F %s\n' "$f" "$(sha256sum <"$f" | cut -c1-16)"; fi
  done
)
rand_file() { mkdir -p "$(dirname "$1")"; head -c "${2:-1024}" /dev/urandom >"$1"; }
