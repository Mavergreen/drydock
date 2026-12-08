#!/bin/sh
# platform: host-agnostic -- runs macos-only-list.sh compare on hand-made lists, and list on a directory with no tests
# spec: tests/macos-only-list.sh header -- every test macOS registers is labelled macos-only there or run by Linux,
#   and what Linux labels macos-only is labelled so on macOS: else it would run on no modern host.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
L="$HERE/macos-only-list.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/mol.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }
accepts() {  # WHAT MACOS LINUX TEXT
  sh "$L" compare "$2" "$3" > "$T/out" 2>&1 && grep -qF "$4" "$T/out" && pass "$1" || flunk "$1: $(cat "$T/out")"
}
refuses() {  # WHAT MACOS LINUX TEXT
  if sh "$L" compare "$2" "$3" > "$T/out" 2>&1; then flunk "$1: accepted"
  elif grep -qF "$4" "$T/out"; then pass "$1"
  else flunk "$1: refused without '$4': $(cat "$T/out")"; fi
}
printf 'macos-only a\nmacos-only b\nrun c\nrun d\n' > "$T/mac"
printf 'macos-only a\nmacos-only b\nrun c\nrun d\nrun linux-only\n' > "$T/lin"
accepts "the same labels on both, and a test only Linux registers" "$T/mac" "$T/lin" "macos-only: 2 tests run only on a Mac, labelled alike"

printf 'macos-only a\nmacos-only b\nrun c\nrun d\nrun e\n' > "$T/mac-extra"
refuses "a test only macOS registers, unlabelled" "$T/mac-extra" "$T/lin" "only macOS registers e, and it is not labelled macos-only"

printf 'macos-only a\nrun b\nrun c\nrun d\n' > "$T/mac-unl"
refuses "a test Linux labels macos-only, unlabelled on macOS" "$T/mac-unl" "$T/lin" "Linux labels b macos-only, and macOS does not"

printf 'macos-only a\nmacos-only b\nmacos-only c\nrun d\n' > "$T/mac-more"
accepts "a test both run, labelled macos-only on macOS alone, is still run by Linux" "$T/mac-more" "$T/lin" "3 tests run only on a Mac"

: > "$T/empty"
refuses "an empty macOS list" "$T/empty" "$T/lin" "lists no tests"
refuses "an empty Linux list" "$T/mac" "$T/empty" "lists no tests"
printf 'run c\nrun d\n' > "$T/nolabel"
refuses "a macOS list with no macos-only test" "$T/nolabel" "$T/lin" "labels no test macos-only"
refuses "a Linux list with no macos-only test: its label query failed, and every test would read as run there" "$T/mac" "$T/nolabel" "labels no test macos-only"
printf 'macos-only a\nbogus c\n' > "$T/bad"
refuses "a line neither macos-only nor run" "$T/bad" "$T/lin" "bogus c"

mkdir "$T/notatree"
if sh "$L" list "$T/notatree" > "$T/out" 2>&1; then flunk "list accepted a directory with no tests"
else grep -qF "no CTestTestfile.cmake" "$T/out" && pass "list refuses a directory with no tests" || flunk "list's refusal: $(cat "$T/out")"; fi

[ "$fails" = 0 ] || exit 1
passed=1
echo 'PASS: macos_only_list_test.sh'
