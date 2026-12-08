#!/bin/sh
# platform: host-agnostic -- a hand-made CTestCostData.txt and a stub ctest
# spec: scripts/slow-label-hint.sh header -- names each test over 120 s that lacks the slow label, as a hint; never fails.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/slowhint.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

mkdir -p "$T/b/Testing/Temporary"
printf 'unlabelled_slow 3 300.5\nlabelled_slow 4 900\nquick_one 9 30\nborderline 2 120\n---\nfailed_one\n' \
  > "$T/b/Testing/Temporary/CTestCostData.txt"
printf '#!/bin/sh\necho "Test project x"\necho "  Test #2: labelled_slow"\necho\necho "Total Tests: 1"\n' > "$T/ctest"
chmod +x "$T/ctest"

rc=0; CTEST="$T/ctest" sh "$HERE/../scripts/slow-label-hint.sh" "$T/b" > "$T/out" 2>&1 || rc=$?
[ "$rc" = 0 ] && pass "it exits 0, a hint and not a failure" || flunk "it exited $rc"
grep -qx 'label slow? unlabelled_slow averages 300 s' "$T/out" && pass "it names an unlabelled test over 120 s" \
  || flunk "unlabelled_slow not named: $(cat "$T/out")"
for t in labelled_slow quick_one borderline failed_one; do
  grep -qw "$t" "$T/out" && flunk "it named $t: $(cat "$T/out")" || pass "it leaves $t alone"
done

printf '#!/bin/sh\necho "ctest: cannot read build dir" >&2\nexit 1\n' > "$T/badctest"; chmod +x "$T/badctest"
rc=0; CTEST="$T/badctest" sh "$HERE/../scripts/slow-label-hint.sh" "$T/b" > "$T/out" 2>&1 || rc=$?
[ "$rc" = 0 ] && grep -q '^slow-label-hint: could not list the slow tests' "$T/out" && ! grep -q 'label slow?' "$T/out" \
  && pass "when ctest cannot list the slow tests it says so, and names nothing" || flunk "failing ctest: exit $rc, $(cat "$T/out")"

rc=0; sh "$HERE/../scripts/slow-label-hint.sh" "$T/nowhere" > "$T/out" 2>&1 || rc=$?
[ "$rc" = 0 ] && grep -q 'no CTestCostData.txt' "$T/out" && pass "with no timings yet it says so and exits 0" \
  || flunk "no timings: exit $rc, $(cat "$T/out")"

[ "$fails" = 0 ] || exit 1
passed=1
echo 'PASS: slow_label_hint_test.sh'
