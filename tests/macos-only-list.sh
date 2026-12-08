#!/bin/sh
# platform: host-agnostic -- reads a configured tree's test list with ctest -N; compare reads two such lists
#   usage: macos-only-list.sh list BUILD_DIR         one line per test: "macos-only NAME" or "run NAME", sorted
#          macos-only-list.sh compare MACOS LINUX     every test MACOS registers is labelled macos-only there or
#                                                     is run (registered unlabelled) by LINUX, and what LINUX labels
#                                                     macos-only MACOS labels so too: modern-smoke runs macOS's
#                                                     macos-only tests alone, so anything else would run on no modern host
set -eu
usage='usage: macos-only-list.sh list BUILD_DIR | compare MACOS LINUX'
fail() { echo "macos-only-list: $*" >&2; exit 1; }
export LC_ALL=C

names() {  # BUILD_DIR [ctest args]: the test names ctest -N prints
  d=$1; shift
  if [ -n "${CTEST:-}" ]; then ct=$CTEST
  elif command -v shipyard-ctest > /dev/null 2>&1; then ct=shipyard-ctest
  else ct=ctest; fi
  "$ct" --test-dir "$d" -N "$@" | sed -n 's/^ *Test *#[0-9]*: //p'
}

list() {
  d=$1
  [ -f "$d/CTestTestfile.cmake" ] || fail "no CTestTestfile.cmake in $d: not a configured build tree"
  labelled=$(mktemp "${TMPDIR:-/tmp}/macos-only.XXXXXX")
  trap 'rc=$?; rm -f "$labelled"; exit $rc' EXIT
  names "$d" -L macos-only | sort > "$labelled"
  names "$d" | sort | while IFS= read -r t; do
    if grep -qxF "$t" "$labelled"; then echo "macos-only $t"; else echo "run $t"; fi
  done
}

compare() {
  mac=$1 lin=$2
  for f in "$mac" "$lin"; do
    [ -s "$f" ] || fail "$f lists no tests"
    bad=$(grep -v -E '^(macos-only|run) [^ ]+$' "$f" || true)
    [ -z "$bad" ] || fail "$f holds a line that is neither 'macos-only NAME' nor 'run NAME': $bad"
  done
  for f in "$mac" "$lin"; do
    grep -q '^macos-only ' "$f" || fail "$f labels no test macos-only"
  done
  n=0 wrong=0
  while read -r how t; do
    if [ "$how" = macos-only ]; then n=$((n + 1)); continue; fi
    if grep -qxF "run $t" "$lin"; then continue; fi
    wrong=$((wrong + 1))
    if grep -qxF "macos-only $t" "$lin"; then echo "Linux labels $t macos-only, and macOS does not" >&2
    else echo "only macOS registers $t, and it is not labelled macos-only" >&2; fi
  done < "$mac"
  [ "$wrong" -eq 0 ] || fail "$wrong test(s) would run on no modern host: modern-smoke runs only macOS's macos-only tests"
  echo "macos-only: $n tests run only on a Mac, labelled alike on macOS and Linux"
}

[ $# -ge 1 ] || { echo "$usage" >&2; exit 2; }
cmd=$1; shift
case "$cmd" in
  list) [ $# -eq 1 ] || { echo "$usage" >&2; exit 2; }; list "$1" ;;
  compare) [ $# -eq 2 ] || { echo "$usage" >&2; exit 2; }; compare "$1" "$2" ;;
  *) echo "$usage" >&2; exit 2 ;;
esac
