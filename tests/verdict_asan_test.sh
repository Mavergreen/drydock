#!/bin/sh
# platform: host-agnostic -- drydock-verdict built with -fsanitize=address,undefined; CMake registers it only where
#   such a build runs (DRYDOCK_ASAN_RUNS), so it never skips.
#   usage: verdict_asan_test.sh                  every committed walk and verdict fixture, walked, and judged at both depths
#          verdict_asan_test.sh SCRIPT [ARG...]  SCRIPT, a verdict test, run on the trees it builds
#   (DRYDOCK_VERDICT names the sanitized drydock-verdict)
# A sanitizer report fails it, whatever the exit: any log file the sanitizers write here, a sweep run's stderr
# naming one, or exit 86, the sanitizers' here.
set -u
: "${DRYDOCK_VERDICT:?names the sanitized drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-asan.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }
mkdir "$T/san" || exit 1
# exitcode 86 is no verdict's; a forked child logs to its own pid's file
ASAN_OPTIONS="log_path=$T/san/asan:exitcode=86:detect_stack_use_after_return=1"
UBSAN_OPTIONS="log_path=$T/san/ubsan:print_stacktrace=1:halt_on_error=1:exitcode=86"
export ASAN_OPTIONS UBSAN_OPTIONS
# reports: the sanitizer logs, which name what they caught
reports() { ls "$T/san"; }

# The binary is the sanitized one.
nm_has() { grep -q "$1" "$V" 2>/dev/null; }
nm_has __asan_init && nm_has __ubsan_handle && ok "$(basename "$V") carries the ASan and UBSan runtimes' hooks" \
  || bad "the binary" "$V has no __asan_init or no __ubsan_handle: it is not the sanitized build"

if [ $# -gt 0 ]; then
  # SCRIPT under the sanitized verdict: its own pass is required, and no report.
  "$@"
  src=$?
  [ "$src" = 0 ] && ok "$(basename "$1") passed with the sanitized verdict" || bad "$(basename "$1")" "exited $src"
else
  TABLES="--floor $ROOT/reference/loads/floor.tsv --exports $ROOT/reference/loads/exports.tsv.gz"
  REFS="--references $ROOT/reference/objc --resource-references $ROOT/reference/resources"
  n=0
  mkdir "$T/stage" "$T/reports" || exit 1
  for f in "$ROOT"/tests/fixtures/walk/* "$ROOT"/tests/fixtures/verdict/*; do
    [ -f "$f" ] || continue
    case $f in *.expected | */README.md | */make.sh | */taskexplorer.report.json) continue ;; esac
    b=$(basename "$f")
    n=$((n + 1))
    # run WHAT ARG...: in f's directory, f named as itself; any exit above 4 is the run's failure
    run() {
      what=$1; shift
      (cd "$(dirname "$f")" && TMPDIR=$T/stage "$V" "$@" "$b") >/dev/null 2>"$T/err"
      r=$?
      [ "$r" -le 4 ] || bad "$b $what" "exited $r; $(head -c 300 "$T/err")"
      ! grep -q -E 'runtime error:|Sanitizer' "$T/err" || bad "$b $what: a report on stderr" "$(head -c 600 "$T/err")"
    }
    run walk --walk
    for d in light full; do
      rm -f "$T/reports/r.json"
      run "$d" $TABLES $REFS --depth "$d" --report "$T/reports/r.json"
    done
  done
  [ "$n" -ge 32 ] && ok "$n committed inputs walked, and judged at both depths" || bad "inputs" "only $n found"
  [ -z "$(ls -A "$T/stage")" ] && ok "every run removed its stage" || bad "stage left behind" "$(ls -A "$T/stage")"
fi

if [ -z "$(reports)" ]; then ok "no sanitizer report"
else
  for r in "$T"/san/*; do bad "sanitizer report $(basename "$r")" "$(head -30 "$r")"; done
fi

echo "verdict_asan_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_asan_test.sh'
