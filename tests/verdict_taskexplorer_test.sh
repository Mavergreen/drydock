#!/bin/sh
# platform: host-agnostic -- drydock-verdict over a TaskExplorer release zip from Objective-See, real and fetched by
#   digest (tests/lib/pinned-input.sh); nothing is built or run but the verdict. Skips (77) only when the zip is
#   neither cached nor fetchable, which no CI job allows (DRYDOCK_REQUIRE_INPUTS=1).
#   usage: verdict_taskexplorer_test.sh   (DRYDOCK_VERDICT names the drydock-verdict to run)
# The light-depth report must be tests/fixtures/verdict/taskexplorer.report.json byte for byte, both with their
# top-level "tool" blanked (report-digest.sh --blank). A person reviewed that report once before it was pinned.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
NAME=TaskExplorer_2.1.0.zip
GOLDEN=$ROOT/tests/fixtures/verdict/taskexplorer.report.json
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-taskexplorer.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }
TABLES="--floor $ROOT/reference/loads/floor.tsv --exports $ROOT/reference/loads/exports.tsv.gz"
REFS="--references $ROOT/reference/objc --resource-references $ROOT/reference/resources"

zip=$(sh "$ROOT/tests/lib/pinned-input.sh" fetch "$NAME")
prc=$?
[ "$prc" -eq 0 ] || exit "$prc"
mkdir "$T/stage" || exit 1
(cd "$(dirname "$zip")" && TMPDIR=$T/stage "$V" $TABLES $REFS --depth light --report "$T/r.json" "$NAME") \
  >"$T/r.out" 2>"$T/r.err"
vrc=$?
[ "$vrc" = 1 ] && ok "exit 1, blockers" || bad "exit" "$vrc, wanted 1; stderr $(cat "$T/r.err")"
[ -z "$(ls -A "$T/stage")" ] && ok "the run removed its stage" || bad "stage left behind" "$(ls -A "$T/stage")"

sh "$ROOT/tests/lib/report-digest.sh" --blank "$T/r.json" >"$T/blank.json" || bad "blanking the report" "report-digest.sh refused it"
[ "$(shasum -a 256 <"$T/blank.json" | cut -c1-64)" = "$(sh "$ROOT/tests/lib/report-digest.sh" "$T/r.json")" ] \
  && ok "the blanked report is what report-digest.sh digests" || bad "--blank" "its output is not what report-digest.sh digests"
tail -c 12 "$GOLDEN" | grep -qF ',"tool":""}' && ok "the golden is committed with its tool blanked" \
  || bad "the golden" "does not end ,\"tool\":\"\"}"
if cmp -s "$T/blank.json" "$GOLDEN"; then
  ok "the report is the golden, byte for byte ($(wc -c <"$GOLDEN" | tr -d ' ') bytes)"
else
  # where they part, one finding a line
  split() { awk '{ s = s $0 } END { gsub(/\},\{"address":"/, "}\n{\"address\":\"", s); print s }' "$1"; }
  split "$GOLDEN" >"$T/golden.lines"
  split "$T/blank.json" >"$T/got.lines"
  bad "the report" "differs from $GOLDEN; first lines only in either: $(diff "$T/golden.lines" "$T/got.lines" | grep '^[<>]' | head -6 | cut -c1-300)"
fi

echo "verdict_taskexplorer_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_taskexplorer_test.sh'
