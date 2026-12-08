#!/bin/sh
# platform: host-agnostic -- runs stub commands under tests/lib/leaves-no-tmp.sh
# spec: tests/lib/leaves-no-tmp.sh header -- a command's own exit stands, unless it left something in its TMPDIR.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
W="$HERE/lib/leaves-no-tmp.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/leavesnotmp.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }
run() { rc=0; TMPDIR="$T" sh "$W" sh -c "$1" > "$T/out" 2>&1 || rc=$?; }

run 'mkdir "$TMPDIR/x" && rm -rf "$TMPDIR/x"'
[ "$rc" = 0 ] && pass "a command that cleans up passes" || flunk "clean command: exit $rc, $(cat "$T/out")"
run 'mkdir "$TMPDIR/cli_test.123"; echo ran'
[ "$rc" = 1 ] && grep -q '^FAIL: left behind in its TMPDIR: cli_test.123$' "$T/out" && grep -q '^ran$' "$T/out" \
  && pass "a command that leaves a directory fails, naming it, after its own output" || flunk "leaver: exit $rc, $(cat "$T/out")"
run 'mkdir "$TMPDIR/drydock-toolchain-$(id -u)"'
[ "$rc" = 0 ] && pass "toolchain.sh's per-user wrapper directory, reused by every test, is not a leak" || flunk "toolchain dir: exit $rc, $(cat "$T/out")"
run 'mkdir "$TMPDIR/drydock-toolchain-99999"'
[ "$rc" = 1 ] && pass "another user's toolchain directory is" || flunk "other uid: exit $rc"
run 'exit 77'
[ "$rc" = 77 ] && pass "a skip (77) stands" || flunk "skip: exit $rc"
run 'exit 3'
[ "$rc" = 3 ] && pass "a failure keeps its own code" || flunk "failure: exit $rc"
run 'mkdir "$TMPDIR/y"; exit 77'
[ "$rc" = 1 ] && pass "a skip that leaves something fails" || flunk "leaving skip: exit $rc"
[ -z "$(ls "$T" | grep -vx out)" ] && pass "the wrapper's own TMPDIR is removed" || flunk "left in $T: $(ls "$T")"

[ "$fails" = 0 ] || exit 1
passed=1
echo 'PASS: leaves_no_tmp_test.sh'
