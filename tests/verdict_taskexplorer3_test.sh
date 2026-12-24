#!/bin/sh
# platform: host-agnostic -- drydock-verdict over TaskExplorer 3.1.1's release zip, Objective-See's SwiftUI rewrite,
#   real and fetched by digest (tests/lib/pinned-input.sh); nothing is built or run but the verdict. Skips (77) only
#   when the zip is neither cached nor fetchable, which no CI job allows (DRYDOCK_REQUIRE_INPUTS=1).
#   usage: verdict_taskexplorer3_test.sh   (DRYDOCK_VERDICT names the drydock-verdict to run)
# A second TaskExplorer proof, by counts alone: no person reviewed this report, so no golden or digest is pinned.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
NAME=TaskExplorer_3.1.1.zip
BLOCKERS=839
FLOOR=14.0
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-taskexplorer3.XXXXXX") || exit 1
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

# one line a finding: CHECK<TAB>SEVERITY<TAB>SUBJECT, from the canonical report
awk '{ s = s $0 } END {
    i = index(s, "\"findings\":["); if (!i) exit
    s = substr(s, i + 12); j = index(s, "],\"inputs\":["); if (!j) exit
    s = substr(s, 1, j - 1); gsub(/\},\{"address":"/, "}\n{\"address\":\"", s); print s }' "$T/r.json" |
  awk '{
    if (!match($0, /,"check":"[^"]*"/)) { print "PARSE-ERROR"; next }
    c = substr($0, RSTART + 10, RLENGTH - 11)
    if (!match($0, /,"severity":"[^"]*","subject":"[^"]*"\}$/)) { print "PARSE-ERROR"; next }
    m = substr($0, RSTART + 13, RLENGTH - 13); k = index(m, "\"")
    printf "%s\t%s\t%s\n", c, substr(m, 1, k - 1), substr(m, k + 13, length(m) - k - 14) }' >"$T/rows"
grep -q '^PARSE-ERROR' "$T/rows" && bad "reading the report" "$(grep -c '^PARSE-ERROR' "$T/rows") findings unread"
n=$(awk -F'\t' '$2 == "blocker"' "$T/rows" | wc -l | tr -d ' ')
[ "$n" = "$BLOCKERS" ] && ok "$BLOCKERS blockers" || bad "blockers" "$n, pinned $BLOCKERS"
head -1 "$T/r.out" | grep -qF "$NAME: $BLOCKERS blockers," && ok "the summary says $BLOCKERS blockers" \
  || bad "the summary" "$(head -1 "$T/r.out")"
awk -F'\t' -v f="$FLOOR" '$1 == "floor" && $2 == "blocker" && $3 == f' "$T/rows" | grep -q . \
  && ok "a floor blocker at $FLOOR" || bad "floor" "$(awk -F'\t' '$1 == "floor"' "$T/rows")"

echo "verdict_taskexplorer3_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_taskexplorer3_test.sh'
