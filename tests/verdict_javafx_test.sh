#!/bin/sh
# platform: host-agnostic -- drydock-verdict over javafx-graphics-25.0.5.1-mac.jar, the real jar binary-backports'
#   javafx-25 recipe ports to 10.9, fetched by digest (tests/lib/pinned-input.sh); nothing is built or run but the
#   verdict. Skips (77) only when the jar is neither cached nor fetchable, which no CI job allows
#   (DRYDOCK_REQUIRE_INPUTS=1).
#   usage: verdict_javafx_test.sh   (DRYDOCK_VERDICT names the drydock-verdict to run)
# The recipe, tests/fixtures/verdict/javafx-25, and the report must agree (its correspondence.tsv): each line of
# the recipe answers blockers the report names, or says why it answers none, and each blocker is answered by a
# line, by the recipe declining its member, or is one UNADDRESSED lists below with the reason.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
RECIPE=$ROOT/tests/fixtures/verdict/javafx-25
NAME=javafx-graphics-25.0.5.1-mac.jar
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-javafx.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }
TABLES="--floor $ROOT/reference/loads/floor.tsv --exports $ROOT/reference/loads/exports.tsv.gz"
REFS="--references $ROOT/reference/objc --resource-references $ROOT/reference/resources"
# The report digests (tests/lib/report-digest.sh), one for every host.
DIGEST_LIGHT=9308676ec75b73e1aa260e225380e53f692113dec164a2c42e707325352a03d1
DIGEST_FULL=3c58a7c36f7df545b639ed3b115c20a2f9f913582767ad6b5d7172acfab21b3a
# How many blockers set.recipe's decline of libprism_mtl.dylib answers, at each depth.
DECLINED_LIGHT=13
DECLINED_FULL=909

jar=$(sh "$ROOT/tests/lib/pinned-input.sh" fetch "$NAME")
prc=$?
[ "$prc" -eq 0 ] || exit "$prc"
# Blockers no recipe line answers: ADDRESS<TAB>CHECK<TAB>SUBJECT-PREFIX<TAB>COUNT<TAB>REASON, an empty prefix taking any
# subject; COUNT is how many blockers at full depth the entry answers (none at light).
cat >"$T/unaddressed" <<EOF
$NAME!libglass.dylib	objc	indirect-objc-entry @	136	drydock-objc models no entry it reaches indirectly; the recipe's proof of glass is its run on 10.9
$NAME!libglass.dylib	objc	computed-class-producer @	1	NSClassFromString of a computed name, which no static check resolves
$NAME!libprism_es2.dylib	objc		19	open sends drydock-objc cannot close statically; no recipe statement answers a send
EOF
mkdir "$T/stage" || exit 1

# verdict DEPTH: the report in $T/DEPTH.json, the jar named as NAME so its addresses are NAME!member; sets vrc.
verdict() {
  (cd "$(dirname "$jar")" && TMPDIR=$T/stage "$V" $TABLES $REFS --depth "$1" --report "$T/$1.json" "$NAME") \
    >"$T/$1.out" 2>"$T/$1.err"
  vrc=$?
}
# rows DEPTH: one line a finding, ADDRESS<TAB>CHECK<TAB>SEVERITY<TAB>SUBJECT; PARSE-ERROR for one it cannot read
rows() {
  awk '{ s = s $0 } END {
    i = index(s, "\"findings\":["); if (!i) { print "PARSE-ERROR no findings"; exit }
    s = substr(s, i + 12); j = index(s, "],\"inputs\":["); if (!j) { print "PARSE-ERROR no inputs"; exit }
    s = substr(s, 1, j - 1); gsub(/\},\{"address":"/, "}\n{\"address\":\"", s); print s }' "$T/$1.json" |
  awk '{
    if (!match($0, /^\{"address":"[^"]*"/)) { print "PARSE-ERROR " $0; next }
    a = substr($0, 13, RLENGTH - 13)
    if (!match($0, /,"check":"[^"]*"/)) { print "PARSE-ERROR " $0; next }
    c = substr($0, RSTART + 10, RLENGTH - 11)
    if (!match($0, /,"severity":"[^"]*","subject":"[^"]*"\}$/)) { print "PARSE-ERROR " $0; next }
    m = substr($0, RSTART + 13, RLENGTH - 13); k = index(m, "\"")
    printf "%s\t%s\t%s\t%s\n", a, c, substr(m, 1, k - 1), substr(m, k + 13, length(m) - k - 14) }'
}

for d in light full; do
  verdict "$d"
  [ "$vrc" = 1 ] && ok "$d: exit 1, blockers" || bad "$d: exit" "$vrc, wanted 1; stderr $(cat "$T/$d.err")"
  rows "$d" >"$T/$d.rows"
  grep -q '^PARSE-ERROR' "$T/$d.rows" && bad "$d: reading the report" "$(grep '^PARSE-ERROR' "$T/$d.rows" | head -3)"
  awk -F'\t' '$3 == "blocker"' "$T/$d.rows" >"$T/$d.blockers"
  [ -s "$T/$d.blockers" ] && ok "$d: $(wc -l <"$T/$d.blockers" | tr -d ' ') blockers read" || bad "$d: blockers" "none read"
done
# The parse, against a finding written out by hand.
printf '%s' '{"draft_recipe":[{"address":"x","lines":[]}],"findings":[{"address":"j!a","alternatives":[{"kind":"k"}],"check":"loads","evidence":{"detail":"d"},"lowered":false,"remedy":null,"severity":"blocker","subject":"/p/Q"},{"address":"j!b","alternatives":[],"check":"objc","evidence":{},"lowered":true,"remedy":{"tool":"t"},"severity":"note","subject":"s @0x1"}],"inputs":[{"address":"j"}],"tool":"x"}' >"$T/control.json"
[ "$(rows control | tr '\t\n' '|;')" = 'j!a|loads|blocker|/p/Q;j!b|objc|note|s @0x1;' ] && ok "the report's parse reads a finding's four fields" \
  || bad "the report's parse" "$(rows control)"

# ---- correspondence ----
grep -v '^#' "$RECIPE/correspondence.tsv" >"$T/corr"
# each row: its script and line exist, the line is a statement, and a statement row names a blocker at both depths
awk -F'\t' -v dir="$RECIPE" -v lb="$T/light.blockers" -v fb="$T/full.blockers" '
  BEGIN { while ((getline l < lb) > 0) { split(l, f, "\t"); L[f[1] "\t" f[2] "\t" f[4]] = 1 }
          while ((getline l < fb) > 0) { split(l, f, "\t"); F[f[1] "\t" f[2] "\t" f[4]] = 1 } }
  NF != 5 { print "row " NR ": " NF " fields"; next }
  {
    p = dir "/" $1
    if (!(p in N)) { N[p] = 0; while ((getline l < p) > 0) { N[p]++; S[p, N[p]] = l } close(p) }
    if (N[p] == 0) { print "row " NR ": no recipe file " $1; next }
    line = S[p, $2]
    if ($2 < 1 || $2 > N[p] || line == "" || line ~ /^#/) { print "row " NR ": " $1 " line " $2 " is no statement"; next }
    if ($4 == "outside") { if ($3 != "-" || $5 == "") print "row " NR ": an outside row needs - and a reason"; next }
    k = $3 "\t" $4 "\t" $5
    if (!(k in F)) print "row " NR ": no blocker " k " at full depth"
    if ($4 != "objc" && !(k in L)) print "row " NR ": no blocker " k " at light depth"
    if ($4 == "floor" || $4 == "format") { if (line !~ /^target /) print "row " NR ": a " $4 " row on " line }
    else if ($4 == "loads") { if (index(line, " " $5 " ") == 0) print "row " NR ": " line " names no " $5 }
    else if ($4 == "symbol") { sym = $5; sub(/ from .*/, "", sym); lib = $5; sub(/.* from /, "", lib)
      if (index(line, " " sym " ") == 0 && index(line, " " lib " ") == 0) print "row " NR ": " line " names neither " sym " nor " lib }
    else print "row " NR ": check " $4
  }' "$T/corr" >"$T/corr.bad"
[ ! -s "$T/corr.bad" ] && ok "correspondence: each of its $(wc -l <"$T/corr" | tr -d ' ') rows is a statement's blocker, or outside with a reason" \
  || bad "correspondence rows" "$(cat "$T/corr.bad")"
# each statement of the recipe has a row
for p in "$RECIPE"/*.dd "$RECIPE/set.recipe"; do
  s=$(basename "$p")
  awk -v s="$s" '!/^#/ && NF { print s "\t" NR }' "$p"
done >"$T/statements"
cut -f1,2 "$T/corr" | sort -u >"$T/covered"
missing=$(sort -u "$T/statements" | comm -23 - "$T/covered")
[ -z "$missing" ] && [ -s "$T/statements" ] && ok "correspondence: every one of the recipe's $(wc -l <"$T/statements" | tr -d ' ') statements has a row" \
  || bad "correspondence: statements without a row" "$missing"
# each blocker is a row's, a declined member's, or UNADDRESSED's
awk '$1 == "decline" { print $2 }' "$RECIPE/set.recipe" >"$T/declined"
[ "$(cat "$T/declined")" = libprism_mtl.dylib ] && ok "the recipe declines libprism_mtl.dylib alone" || bad "declined" "$(cat "$T/declined")"
for d in light full; do
  awk -F'\t' -v corr="$T/corr" -v dec="$T/declined" -v un="$T/unaddressed" -v jar="$NAME" -v used="$T/$d.used" '
    BEGIN { while ((getline l < corr) > 0) { split(l, f, "\t"); if (f[4] != "outside") R[f[3] "\t" f[4] "\t" f[5]] = 1 }
            while ((getline l < dec) > 0) D[jar "!" l] = 1
            n = 0; while ((getline l < un) > 0) { n++; split(l, f, "\t"); UA[n] = f[1]; UC[n] = f[2]; UP[n] = f[3]; UN[n] = f[4]; U[n] = 0 } }
    {
      if (($1 "\t" $2 "\t" $4) in R) next
      if ($1 in D) { nd++; next }
      for (i = 1; i <= n; i++) if ($1 == UA[i] && $2 == UC[i] && index($4, UP[i]) == 1) { U[i]++; next }
      print
    }
    END { for (i = 1; i <= n; i++) print i "\t" UC[i] "\t" U[i] "\t" UN[i] "\t" UA[i] " " UC[i] " " UP[i] > used
          print nd + 0 > (used ".declined") }' "$T/$d.blockers" >"$T/$d.unanswered"
  [ ! -s "$T/$d.unanswered" ] && ok "$d: every blocker is answered by a row, a decline or UNADDRESSED" \
    || bad "$d: blockers nothing answers" "$(head -20 "$T/$d.unanswered")"
done
awk -F'\t' '$2 != "objc" || $3 != 0' "$T/light.used" >"$T/light.wrong"
awk -F'\t' '$2 != "objc" || $3 != $4' "$T/full.used" >"$T/full.wrong"
[ ! -s "$T/light.wrong" ] && [ ! -s "$T/full.wrong" ] \
  && ok "UNADDRESSED holds only objc blockers, none at light and each its pinned count at full" \
  || bad "UNADDRESSED" "light: $(cat "$T/light.wrong"); full: $(cat "$T/full.wrong")"
while IFS='	' read -r i c got want what; do
  [ "$got" = "$want" ] && ok "full: UNADDRESSED's $what answers $want blockers" \
    || bad "full: UNADDRESSED's $what" "answers $got blockers, pinned $want"
done <"$T/full.used"
for d in light full; do
  got=$(cat "$T/$d.used.declined")
  case $d in light) want=$DECLINED_LIGHT ;; *) want=$DECLINED_FULL ;; esac
  [ "$got" = "$want" ] && ok "$d: the decline of libprism_mtl.dylib answers $want blockers" \
    || bad "$d: the decline of libprism_mtl.dylib" "answers $got blockers, pinned $want"
done

# ---- ask 6a and 6b, at full depth ----
G="$NAME!libglass.dylib"
awk -F'\t' -v g="$G" '$1 == g && $2 == "objc"' "$T/full.rows" >"$T/glass.objc"
if [ ! -s "$T/glass.objc" ]; then bad "ask 6a" "libglass has no objc finding at all"
elif grep -q '	unclassified-objc-runtime-import' "$T/glass.objc"; then
  bad "ask 6a" "$(grep '	unclassified-objc-runtime-import' "$T/glass.objc" | head -3)"
else ok "ask 6a: libglass has objc findings, and none unclassified-objc-runtime-import"; fi
n=$(awk -F'\t' '$3 == "blocker" && index($4, "indirect-objc-entry @0x") == 1' "$T/glass.objc" | wc -l | tr -d ' ')
[ "$n" = 136 ] && ok "ask 6b: libglass has 136 indirect-objc-entry blockers" || bad "ask 6b" "$n indirect-objc-entry blockers, not 136"

# ---- the reports, pinned ----
for d in light full; do
  got=$(sh "$ROOT/tests/lib/report-digest.sh" "$T/$d.json")
  case $d in light) want=$DIGEST_LIGHT ;; *) want=$DIGEST_FULL ;; esac
  [ "$got" = "$want" ] && ok "$d: the report is the one pinned ($got)" || bad "$d: report digest" "$got, pinned $want"
done
[ -z "$(ls -A "$T/stage")" ] && ok "every run removed its stage" || bad "stage left behind" "$(ls -A "$T/stage")"

echo "verdict_javafx_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_javafx_test.sh'
