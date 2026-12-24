#!/bin/sh
# platform: host-agnostic -- drydock-verdict over Maven Central's kotlin-compiler 2.4.21 jar, real and fetched by
#   digest (tests/lib/pinned-input.sh); nothing is built or run but the verdict. Skips (77) only when the jar is
#   neither cached nor fetchable, which no CI job allows (DRYDOCK_REQUIRE_INPUTS=1).
#   usage: verdict_kotlin_test.sh   (DRYDOCK_VERDICT names the drydock-verdict to run)
# Its JNA library, com/sun/jna/darwin-x86-64/libjnidispatch.jnilib, is what kotlin needs natively on 10.9: the
# verdict must find it in the jar, block on its minos (10.12), and find no load of it missing.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
NAME=kotlin-compiler-2.4.21.jar
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-kotlin.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }
TABLES="--floor $ROOT/reference/loads/floor.tsv --exports $ROOT/reference/loads/exports.tsv.gz"
REFS="--references $ROOT/reference/objc --resource-references $ROOT/reference/resources"
# The report's digest (tests/lib/report-digest.sh), one for every host.
DIGEST=fc62e59078f86e1f6183911973c0c89e22998a067a3b37797060266804db80a0
JNA="$NAME!com/sun/jna/darwin-x86-64/libjnidispatch.jnilib"

jar=$(sh "$ROOT/tests/lib/pinned-input.sh" fetch "$NAME")
prc=$?
[ "$prc" -eq 0 ] || exit "$prc"
mkdir "$T/stage" || exit 1
(cd "$(dirname "$jar")" && TMPDIR=$T/stage "$V" $TABLES $REFS --depth full --report "$T/r.json" "$NAME") >"$T/r.out" 2>"$T/r.err"
vrc=$?
[ "$vrc" = 1 ] && ok "exit 1, blockers" || bad "exit" "$vrc, wanted 1; stderr $(cat "$T/r.err")"
# one line a finding
awk '{ s = s $0 } END {
  i = index(s, "\"findings\":["); if (!i) exit; s = substr(s, i + 12)
  j = index(s, "],\"inputs\":["); s = substr(s, 1, j - 1); gsub(/\},\{"address":"/, "}\n{\"address\":\"", s); print s }' \
  "$T/r.json" >"$T/findings"
grep -F "{\"address\":\"$JNA\"," "$T/findings" >"$T/jna"
[ -s "$T/jna" ] && ok "the report has findings at $JNA" || bad "JNA" "no finding at $JNA; $(head -c 400 "$T/findings")"
grep -E '"check":"floor",.*"severity":"blocker","subject":"10\.12"\}$' "$T/jna" >/dev/null \
  && ok "a floor blocker at the JNA library, subject 10.12" || bad "floor" "$(grep '"check":"floor"' "$T/jna")"
# No load is missing: the JNA library loads Foundation and libSystem, which 10.9 has, and nothing by
# @executable_path, so a missing load here would be the verdict's error.
if grep -F '"check":"loads"' "$T/jna" >/dev/null; then bad "loads" "$(grep -F '"check":"loads"' "$T/jna")"
else ok "no loads finding at the JNA library"; fi
grep -E '"check":"loads",.*"subject":"@executable_path' "$T/findings" | grep -F '"severity":"blocker"' >"$T/exe"
[ ! -s "$T/exe" ] && ok "no @executable_path load anywhere is a blocker" || bad "@executable_path" "$(cat "$T/exe")"
got=$(sh "$ROOT/tests/lib/report-digest.sh" "$T/r.json")
[ "$got" = "$DIGEST" ] && ok "the report is the one pinned ($got)" || bad "report digest" "$got, pinned $DIGEST"
[ -z "$(ls -A "$T/stage")" ] && ok "the run removed its stage" || bad "stage left behind" "$(ls -A "$T/stage")"

echo "verdict_kotlin_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_kotlin_test.sh'
