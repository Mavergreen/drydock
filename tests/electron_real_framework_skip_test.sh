#!/bin/sh
# platform: host-agnostic -- electron_real_framework_test.sh, copied beside a stand-in for pinned-input.sh, with a
#   reader that answers nothing: an input that is unavailable skips the test, but never hides a failure before it.
#   usage: electron_real_framework_skip_test.sh
set -u
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/electron-real-framework-skip-test.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
mkdir -p "$T/tests/lib" || exit 1
cp "$ROOT/tests/electron_real_framework_test.sh" "$T/tests/" || exit 1

# check WHAT AVAILABLE WANT: with only the inputs that AVAILABLE, a case pattern's text, names, the test exits WANT
check() {
  printf '%s\n' "case \$2 in $2) echo /dev/null ;; *) exit 77 ;; esac" > "$T/tests/lib/pinned-input.sh"
  rc=0
  DRYDOCK_ELECTRON_FRAMEWORK_TEST=true sh "$T/tests/electron_real_framework_test.sh" > "$T/out" 2>&1 || rc=$?
  if [ "$rc" -eq "$3" ]; then echo "PASS $1"; else echo "FAIL $1: exit $rc, not $3: $(cat "$T/out")"; fails=$((fails + 1)); fi
}
check 'no input' none 77
check 'a wrong reading, then no input' 'electron-*' 1
check 'two wrong readings' '*.zip' 1

[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: electron_real_framework_skip_test.sh'
