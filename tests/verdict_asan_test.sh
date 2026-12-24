#!/bin/sh
# platform: host-agnostic -- drydock-verdict built with -fsanitize=address,undefined; CMake registers it only where
#   such a build runs (DRYDOCK_ASAN_RUNS), so it never skips.
#   usage: verdict_asan_test.sh                  every committed walk and verdict fixture, walked, and judged at both depths
#          verdict_asan_test.sh SCRIPT [ARG...]  SCRIPT, a verdict test, run on the trees it builds
#   (DRYDOCK_VERDICT names the sanitized drydock-verdict; the sweep also needs DRYDOCK_VERDICT_PLAIN, the plain one,
#   and DRYDOCK_SANCONTROL and DRYDOCK_SANCONTROL_PLAIN, tests/verdict_sancontrol.c built each way)
# A sanitizer report fails it, whatever the exit: any log file the sanitizers write here, a sweep run's stderr
# naming one, or exit 86, the sanitizers' here. A report the sanitizers write nowhere still fails the sweep: each of
# its runs must give the plain build's exit and the same bytes.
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
# exitcode 86 is no verdict's. ASan, and clang's UBSan, log to a file per pid, a forked child's too; gcc's UBSan
# ignores log_path and writes to stderr, which the verdict sends to /dev/null in a child.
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
  : "${DRYDOCK_VERDICT_PLAIN:?names the plain drydock-verdict (CTest sets it)}"
  : "${DRYDOCK_SANCONTROL:?names the sanitized control (CTest sets it)}"
  : "${DRYDOCK_SANCONTROL_PLAIN:?names the plain control (CTest sets it)}"
  TABLES="--floor $ROOT/reference/loads/floor.tsv --exports $ROOT/reference/loads/exports.tsv.gz"
  REFS="--references $ROOT/reference/objc --resource-references $ROOT/reference/resources"
  n=0
  mkdir "$T/stage" "$T/s" "$T/p" || exit 1
  # twin VS VP WHAT ARG...: VS then VP, in f's directory, f named as itself, each report (ARG names $T/r.json) kept
  # in $T/s or $T/p; prints what is wrong: VS exiting above 4, a report on its stderr, or VP's exit or output differing
  twin() {
    vs=$1 vp=$2 what=$3; shift 3
    for w in s p; do
      rm -f "$T/r.json" "$T/$w/r.json"
      if [ $w = s ]; then x=$vs; else x=$vp; fi
      (cd "$(dirname "$f")" && TMPDIR=$T/stage "$x" "$@" "$b") >"$T/$w/out" 2>"$T/$w/err"
      eval "r$w=\$?"
      [ ! -f "$T/r.json" ] || mv "$T/r.json" "$T/$w/r.json"
    done
    [ "$rs" -le 4 ] || echo "$b $what: exited $rs; $(head -c 300 "$T/s/err")"
    ! grep -q -E 'runtime error:|Sanitizer' "$T/s/err" || echo "$b $what: a report on stderr: $(head -c 600 "$T/s/err")"
    [ "$rs" = "$rp" ] || echo "$b $what: exit $rs, the plain build's $rp"
    cmp -s "$T/s/out" "$T/p/out" || echo "$b $what: stdout differs from the plain build's"
    if [ -f "$T/s/r.json" ] || [ -f "$T/p/r.json" ]; then
      cmp -s "$T/s/r.json" "$T/p/r.json" || echo "$b $what: the report differs from the plain build's"
    fi
  }
  # The positive control: a child dying of a UBSan fault with its stderr quieted, which gcc's runtime logs nowhere.
  f=$ROOT/tests/fixtures/walk/$(ls "$ROOT/tests/fixtures/walk" | head -1)
  b=$(basename "$f")
  mkdir "$T/csan" || exit 1
  ctl=$(ASAN_OPTIONS="log_path=$T/csan/asan:exitcode=86"; UBSAN_OPTIONS="log_path=$T/csan/ubsan:halt_on_error=1:exitcode=86"
    export ASAN_OPTIONS UBSAN_OPTIONS
    twin "$DRYDOCK_SANCONTROL" "$DRYDOCK_SANCONTROL_PLAIN" control --report "$T/r.json")
  case $ctl in
    *"control: exit 1, the plain build's 0"*"control: the report differs"*)
      ok "the control's dying child is flagged by its exit and report alone ($(ls "$T/csan" | wc -l | tr -d ' ') log file(s))" ;;
    *) bad "the positive control" "not flagged: [$ctl]" ;;
  esac
  for f in "$ROOT"/tests/fixtures/walk/* "$ROOT"/tests/fixtures/verdict/*; do
    [ -f "$f" ] || continue
    case $f in *.expected | */README.md | */make.sh | */taskexplorer.report.json) continue ;; esac
    b=$(basename "$f")
    n=$((n + 1))
    for what in walk light full; do
      case $what in
        walk) got=$(twin "$V" "$DRYDOCK_VERDICT_PLAIN" walk --walk) ;;
        *) got=$(twin "$V" "$DRYDOCK_VERDICT_PLAIN" "$what" $TABLES $REFS --depth "$what" --report "$T/r.json") ;;
      esac
      [ -z "$got" ] || bad "$b $what" "$got"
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
