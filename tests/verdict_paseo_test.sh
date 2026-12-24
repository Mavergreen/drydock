#!/bin/sh
# platform: host-agnostic -- drydock-verdict over Paseo 0.21.5's x64 zip, the real Electron app mavericks-paseo
#   ports, fetched by digest (tests/lib/pinned-input.sh); nothing is built or run but the verdict. Skips (77) only
#   when the zip is neither cached nor fetchable, which no CI job allows (DRYDOCK_REQUIRE_INPUTS=1).
#   usage: verdict_paseo_test.sh   (DRYDOCK_VERDICT names the drydock-verdict to run)
# Its frameworks are symlinks inside the zip, the Electron runtime is not judged member by member, and its native
# addons sit in app.asar.unpacked beside the ASAR that indexes them.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
NAME=Paseo-0.21.5-x64.zip
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-paseo.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }
TABLES="--floor $ROOT/reference/loads/floor.tsv --exports $ROOT/reference/loads/exports.tsv.gz"
REFS="--references $ROOT/reference/objc --resource-references $ROOT/reference/resources"
# The report's digest (tests/lib/report-digest.sh), one for every host.
DIGEST=f05a8609037d19053ed7a1670686cce32d051d04ef5029a3e9b90a516d604524
APP="$NAME!Paseo.app"
RES="$APP/Contents/Resources"
# app.asar's index names node-pty prebuilds for other platforms as unpacked, which the zip does not hold.
ABSENT=7
# Findings on what only the unread Electron runtime loads (Squirrel, Mantle, ReactiveObjC and ShipIt), which cite
# the one electron blocker instead of being blockers of their own.
RUNTIME_ONLY=41

zip=$(sh "$ROOT/tests/lib/pinned-input.sh" fetch "$NAME")
prc=$?
[ "$prc" -eq 0 ] || exit "$prc"
mkdir "$T/stage" || exit 1
(cd "$(dirname "$zip")" && TMPDIR=$T/stage "$V" $TABLES $REFS --depth light --report "$T/r.json" "$NAME") \
  >"$T/r.out" 2>"$T/r.err"
vrc=$?
[ "$vrc" = 1 ] && ok "exit 1, blockers" || bad "exit" "$vrc, wanted 1; stderr $(cat "$T/r.err")"
(cd "$(dirname "$zip")" && TMPDIR=$T/stage "$V" --walk "$NAME") >"$T/walk" 2>"$T/walk.err"
wrc=$?
[ "$wrc" = 1 ] && ok "--walk: exit 1, some member has a problem" || bad "--walk exit" "$wrc, wanted 1; $(cat "$T/walk.err")"
cut -f1 "$T/walk" >"$T/members"

# one line a finding, ADDRESS<TAB>CHECK<TAB>SEVERITY<TAB>SUBJECT; PARSE-ERROR for one it cannot read
rows() {
  awk '{ s = s $0 } END {
    i = index(s, "\"findings\":["); if (!i) { print "PARSE-ERROR no findings"; exit }
    s = substr(s, i + 12); j = index(s, "],\"inputs\":["); if (!j) { print "PARSE-ERROR no inputs"; exit }
    s = substr(s, 1, j - 1); gsub(/\},\{"address":"/, "}\n{\"address\":\"", s); print s }' "$1" |
  awk '{
    if (!match($0, /^\{"address":"[^"]*"/)) { print "PARSE-ERROR " $0; next }
    a = substr($0, 13, RLENGTH - 13)
    if (!match($0, /,"check":"[^"]*"/)) { print "PARSE-ERROR " $0; next }
    c = substr($0, RSTART + 10, RLENGTH - 11)
    if (!match($0, /,"severity":"[^"]*","subject":"[^"]*"\}$/)) { print "PARSE-ERROR " $0; next }
    m = substr($0, RSTART + 13, RLENGTH - 13); k = index(m, "\"")
    printf "%s\t%s\t%s\t%s\n", a, c, substr(m, 1, k - 1), substr(m, k + 13, length(m) - k - 14) }'
}
rows "$T/r.json" >"$T/rows"
grep -q '^PARSE-ERROR' "$T/rows" && bad "reading the report" "$(grep '^PARSE-ERROR' "$T/rows" | head -3)"
[ -s "$T/rows" ] && ok "$(wc -l <"$T/rows" | tr -d ' ') findings read" || bad "findings" "none read"
printf '%s' '{"findings":[{"address":"z!a","check":"loads","evidence":{},"severity":"blocker","subject":"/p/Q"}],"inputs":[]}' \
  >"$T/control.json"
[ "$(rows "$T/control.json")" = "$(printf 'z!a\tloads\tblocker\t/p/Q')" ] && ok "the report's parse reads a finding's four fields" \
  || bad "the report's parse" "$(rows "$T/control.json")"

# ---- Electron ----
got=$(awk -F'\t' '$2 == "electron" && $3 == "blocker" { print $1 }' "$T/rows")
[ "$got" = "$APP" ] && ok "exactly one electron blocker, at $APP" || bad "electron blockers" "[$got]"
# The runtime: Electron Framework.framework and the Helper apps beside it get no finding of their own.
awk -F'\t' -v a="$APP/Contents/Frameworks/" 'index($1, a) == 1 {
    r = substr($1, length(a) + 1)
    if (index(r, "Electron Framework.framework/") == 1 || r ~ /^[^\/]* Helper[^\/]*\.app\//) print }' "$T/rows" >"$T/runtime"
[ ! -s "$T/runtime" ] && ok "no finding inside the Electron runtime" || bad "findings inside the runtime" "$(head -5 "$T/runtime")"
grep -F "$APP/Contents/Frameworks/Paseo Helper (GPU).app/Contents/MacOS/Paseo Helper (GPU)	" "$T/walk" | grep -q '	macho	' \
  && ok "the walk reaches a Helper app's executable, so its silence is the runtime rule's" \
  || bad "the walk" "no Mach-O Paseo Helper (GPU)"

# One cause, one blocker: what only the runtime loads is speculative, citing the electron blocker.
FWS="$APP/Contents/Frameworks"
grep -o '"electron_finding_at":"[^"]*"' "$T/r.json" | sort | uniq -c | sed 's/^ *//' >"$T/cites"
[ "$(cat "$T/cites")" = "$RUNTIME_ONLY \"electron_finding_at\":\"$APP\"" ] \
  && ok "$RUNTIME_ONLY findings cite the electron blocker at $APP" || bad "citations" "$(cat "$T/cites"), pinned $RUNTIME_ONLY"
awk -F'\t' -v a="$FWS/" 'index($1, a) == 1 { r = substr($1, length(a) + 1)
    if (r ~ /^(Squirrel|Mantle|ReactiveObjC)\.framework\// && $3 == "blocker") print }' "$T/rows" >"$T/rt.bad"
[ ! -s "$T/rt.bad" ] && ok "Squirrel, Mantle and ReactiveObjC hold no blocker of their own" \
  || bad "runtime-only frameworks" "$(head -5 "$T/rt.bad")"
awk '{ s = s $0 } END { gsub(/\},\{"address":"/, "}\n{\"address\":\"", s); print s }' "$T/r.json" |
  grep -F '"electron_finding_at":' | sed 's/^{//' | awk -v a="\"address\":\"$FWS/" '{ n++; r = substr($0, length(a) + 1)
    if (index($0, a) != 1 || r !~ /^(Squirrel|Mantle|ReactiveObjC)\.framework\//) out++ }
  END { print n + 0, out + 0 }' >"$T/rt.n"
[ "$(cat "$T/rt.n")" = "$RUNTIME_ONLY 0" ] && ok "and all $RUNTIME_ONLY findings that cite are in one of them" \
  || bad "citing findings elsewhere" "$(cat "$T/rt.n")"
grep -F "$FWS/Squirrel.framework/Versions/A/Resources/ShipIt	" "$T/rows" | grep -q '	speculative	' \
  && ok "ShipIt, inside Squirrel's framework, is among them" || bad "ShipIt" "$(grep -F "/ShipIt	" "$T/rows")"

# ---- native helpers outside the runtime ----
PTY="$RES/app.asar.unpacked/node_modules/node-pty/prebuilds/darwin-x64/pty.node"
ESB="$RES/app.asar.unpacked/node_modules/@esbuild/darwin-x64/bin/esbuild"
awk -F'\t' -v a="$PTY" '$1 == a && $2 == "cxx-runtimes" && $3 == "blocker"' "$T/rows" | grep -q . \
  && ok "node-pty's pty.node: a cxx-runtimes blocker" || bad "pty.node" "$(grep -F "$PTY	" "$T/rows")"
awk -F'\t' -v a="$ESB" '$1 == a && $2 == "floor" && $3 == "blocker" && $4 == "11.0"' "$T/rows" | grep -q . \
  && ok "esbuild: a floor blocker, 11.0" || bad "esbuild" "$(grep -F "$ESB	" "$T/rows")"

# ---- app.asar and its unpacked sibling ----
# Each app.asar member that says "unpacked file not reachable" is a note when app.asar.unpacked holds it, and a
# note too when the zip lacks it and its prebuilds/<platform>-<arch>/ directory is another than darwin-x64.
awk -F'\t' -v p="$RES/app.asar!" 'index($1, p) == 1 && $2 == "examined"' "$T/rows" >"$T/asar"
awk -F'\t' -v p="$RES/app.asar!" -v u="$RES/app.asar.unpacked/" -v m="$T/members" '
  BEGIN { while ((getline l < m) > 0) M[l] = 1 }
  { s = u substr($1, length(p) + 1)
    if ($4 != "unpacked file not reachable") print "subject " $0
    else if ((s in M) && $3 != "note") print "present, not a note: " $0
    else if (!(s in M) && $3 != "note") print "absent, not a note: " $0
    else if (s in M) n++
    else a++ }
  END { print "present " n + 0 > (m ".present"); print "absent " a + 0 > (m ".absent") }' "$T/asar" >"$T/asar.bad"
[ ! -s "$T/asar.bad" ] && ok "every unpacked member is a note, held by app.asar.unpacked or not" \
  || bad "app.asar's unpacked members" "$(head -5 "$T/asar.bad")"
[ "$(cat "$T/members.present")" != "present 0" ] && ok "app.asar: $(cat "$T/members.present") unpacked members found beside it" \
  || bad "app.asar" "no unpacked member found beside it, so the rule above proves nothing"
[ "$(cat "$T/members.absent")" = "absent $ABSENT" ] && ok "app.asar: $ABSENT unpacked members the zip lacks" \
  || bad "app.asar's absent unpacked members" "$(cat "$T/members.absent"), pinned $ABSENT"
grep -o '"address":"[^"]*","alternatives":\[\],"check":"examined","evidence":{[^}]*"platform":"[^"]*"' "$T/r.json" |
  awk -v p="\"address\":\"$RES/app.asar!node_modules/node-pty/prebuilds/" '{
    q = index($0, "\"platform\":\""); d = substr($0, q + 12, length($0) - q - 12)
    if (index($0, p d "/") != 1 || d == "darwin-x64") print "not another platform'"'"'s node-pty prebuild: " $0; else n++ }
  END { print "platform " n + 0 }' >"$T/plat"
[ "$(cat "$T/plat")" = "platform $ABSENT" ] && ok "each absent one is a node-pty prebuild for another platform, saying which" \
  || bad "absent unpacked members" "$(cat "$T/plat")"

# ---- the zip's framework symlinks ----
grep -q '	link	' "$T/walk" && ok "the zip holds symlinks" || bad "the walk" "no link in the zip"
awk -F'\t' '$2 == "loads" && $3 == "blocker" && $4 ~ /^@/' "$T/rows" >"$T/at"
[ ! -s "$T/at" ] && ok "no load through @rpath or @loader_path is a blocker" || bad "@ loads" "$(cat "$T/at")"
grep -F 'not a Mach-O' "$T/r.json" >/dev/null && bad "not a Mach-O" "the report says so of some member" \
  || ok "no member is called not a Mach-O"

got=$(sh "$ROOT/tests/lib/report-digest.sh" "$T/r.json")
[ "$got" = "$DIGEST" ] && ok "the report is the one pinned ($got)" || bad "report digest" "$got, pinned $DIGEST"
[ -z "$(ls -A "$T/stage")" ] && ok "every run removed its stage" || bad "stage left behind" "$(ls -A "$T/stage")"

echo "verdict_paseo_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_paseo_test.sh'
