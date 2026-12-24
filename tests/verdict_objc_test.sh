#!/bin/sh
# platform: host-agnostic -- drydock-verdict's check 8 (objc) at --depth full, on tests/objc/fixtures images built
#   here with clang22 against the pinned 10.9 SDK, with the committed reference set and floor tables; nothing it
#   builds is run
#   usage: verdict_objc_test.sh   (DRYDOCK_VERDICT names the drydock-verdict to run, DRYDOCK_MAKEFAT the makefat)
# Report assertions are on the report's exact bytes: one finding per line.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
: "${DRYDOCK_MAKEFAT:?names the built makefat (CTest sets it)}"
V=$DRYDOCK_VERDICT
MAKEFAT=$DRYDOCK_MAKEFAT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
FX=$ROOT/tests/objc/fixtures
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-objc.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }
. "$ROOT/tests/lib/toolchain.sh"
TABLES="--floor $ROOT/reference/loads/floor.tsv --exports $ROOT/reference/loads/exports.tsv.gz"
REFS=$ROOT/reference/objc

# verdict NAME ARG...: run in $T/run, the report in $T/NAME.json; sets vrc.
verdict() {
  name=$1; shift
  rm -f "$T/$name.json"
  (cd "$T/run" && TMPDIR=$T/stage "$V" $TABLES --report "$T/$name.json" "$@") >"$T/$name.out" 2>"$T/$name.err"
  vrc=$?
}
findings() {  # NAME: the report's findings, one a line
  [ -f "$T/$1.json" ] || return 0
  awk '{ s = s $0 } END {
    i = index(s, "\"findings\":["); if (!i) exit; s = substr(s, i + 12)
    j = index(s, "],\"inputs\":["); s = substr(s, 1, j - 1)
    while ((k = index(s, "},{\"address\":")) > 0) { print substr(s, 1, k); s = substr(s, k + 2) }
    if (s != "") print s }' "$T/$1.json"
}
has() {  # NAME LABEL FINDING: FINDING is one of NAME's findings, exactly
  if findings "$1" | grep -qxF -- "$3"; then ok "$2"; else bad "$2" "no finding $3; findings: $(findings "$1")"; fi
}
matches() {  # NAME LABEL PATTERN: some finding of NAME matches the extended regex PATTERN
  if findings "$1" | grep -qE -- "$3"; then ok "$2"; else bad "$2" "none matches $3; findings: $(findings "$1")"; fi
}
lacks() {  # NAME LABEL PATTERN: NAME has findings, and none matches the extended regex PATTERN
  if [ -z "$(findings "$1")" ]; then bad "$2" "no findings at all"
  elif findings "$1" | grep -qE -- "$3"; then bad "$2" "$(findings "$1" | grep -E -- "$3")"; else ok "$2"; fi
}
exits() {  # NAME LABEL RC
  [ "$vrc" = "$3" ] && ok "$2" || bad "$2" "exit $vrc, wanted $3; stderr $(cat "$T/$1.err")"
}
NONE_KNOWN='{"kind":"none-known","lines":[],"provider":null,"speculative":false,"text":"drydock-objc could not measure the image","tool":null}'
# the objc blocker for an unclassified runtime import at ADDRESS, its site as found
blocker_at() {
  printf '"address":"%s","alternatives":[],"check":"objc","evidence":{"detail":"_objc_setHook_getClass"},"lowered":%s,"remedy":%s,"severity":"blocker","subject":"unclassified-objc-runtime-import @0x' \
    "$1" "${2:-false}" "$NONE_KNOWN"
}

mkdir "$T/run" "$T/build" "$T/stage"
cd "$T/build" || exit 1
"$CC" -O1 "$FX/unlisted-runtime.S" -o unlisted -lobjc -Wl,-U,_objc_setHook_getClass || exit 1
"$CC" -O1 "$FX/geometry-from-string.S" -o geometry -framework Foundation || exit 1
"$CC" -O1 "$FX/unlisted-runtime.S" -o chained -lobjc -Wl,-U,_objc_setHook_getClass -Wl,-fixup_chains || exit 1
"$OTOOL" -l chained | grep -q LC_DYLD_CHAINED_FIXUPS || { echo "FAIL: chained has no chained fixups"; exit 1; }
cp unlisted unlisted-h
printf '\010\000\000\200' | dd of=unlisted-h bs=1 seek=8 conv=notrunc 2>/dev/null || exit 1
"$MAKEFAT" fat geometry 0x1000007 3 12 unlisted-h 0x1000007 8 12 || exit 1
cp unlisted geometry chained fat "$T/run/" || exit 1
mkdir "$T/run/both" && cp unlisted geometry "$T/run/both/" || exit 1
# Images that load the input's own libraries: a plain app and one sending to a class 10.9 lacks, each loading its
# own @rpath/libo.dylib, and a dylib no image of the input loads whose library sits beside an unknown executable.
printf 'int o(void) { return 1; }\n' >o.c
"$CC" -O1 -dynamiclib -install_name @rpath/libo.dylib -o libo.dylib o.c || exit 1
printf 'int o(void);\nint main(void) { return o(); }\n' >own.c
"$CC" -O1 -o own own.c libo.dylib -Wl,-rpath,@loader_path/. || exit 1
printf '%s\n' '#include <objc/runtime.h>' '#include <objc/message.h>' 'int o(void);' \
  'int main(void) { return ((void *(*)(void *, SEL))objc_msgSend)((void *)objc_getClass("NSVisualEffectView"), sel_registerName("new")) != 0 || o(); }' >send.c
"$CC" -O1 -o send send.c libo.dylib -lobjc -Wl,-rpath,@loader_path/. || exit 1
"$CC" -O1 -dynamiclib -install_name @executable_path/libx.dylib -o libx.dylib o.c || exit 1
"$CC" -O1 -dynamiclib -install_name @rpath/plug.dylib -o plug.dylib own.c libx.dylib || exit 1
mkdir "$T/run/own" "$T/run/send" "$T/run/ctx"
cp own libo.dylib "$T/run/own/" && cp send libo.dylib "$T/run/send/" && cp plug.dylib "$T/run/ctx/" || exit 1
# An app weak-linking the libo.dylib it ships; one weak-linking a libgone.dylib it does not ship, and one loading it
# strongly; an app loading two libraries that each define the class Dup.
"$CC" -O1 -o weak own.c -Wl,-weak_library,libo.dylib -Wl,-rpath,@loader_path/. || exit 1
"$CC" -O1 -dynamiclib -install_name @rpath/libgone.dylib -o libgone.dylib o.c || exit 1
"$CC" -O1 -o weakgone own.c -Wl,-weak_library,libgone.dylib -Wl,-rpath,@loader_path/. || exit 1
"$CC" -O1 -o gone own.c libgone.dylib -Wl,-rpath,@loader_path/. || exit 1
printf '%s\n' '__attribute__((objc_root_class)) @interface Dup { void *isa; } @end' '@implementation Dup @end' >dup.m
"$CC" -O1 -x objective-c -dynamiclib -install_name @rpath/libd1.dylib -o libd1.dylib dup.m -lobjc || exit 1
"$CC" -O1 -x objective-c -dynamiclib -install_name @rpath/libd2.dylib -o libd2.dylib dup.m -lobjc || exit 1
printf 'int main(void) { return 0; }\n' >main.c
"$CC" -O1 -o dup main.c -Wl,-needed_library,libd1.dylib -Wl,-needed_library,libd2.dylib -Wl,-rpath,@loader_path/. || exit 1
"$OTOOL" -L weak | grep -q '@rpath/libo.dylib' && "$OTOOL" -l weak | grep -q LC_LOAD_WEAK_DYLIB \
  && "$OTOOL" -l weakgone | grep -q LC_LOAD_WEAK_DYLIB && "$OTOOL" -L dup | grep -q libd2.dylib || { echo "FAIL: a fixture lacks its load"; exit 1; }
mkdir "$T/run/weak" "$T/run/weakgone" "$T/run/gone" "$T/run/dup"
cp weak libo.dylib "$T/run/weak/" && cp weakgone "$T/run/weakgone/" && cp gone "$T/run/gone/" && cp dup libd1.dylib libd2.dylib "$T/run/dup/" \
  || exit 1

# ---- unlisted_runtime_full ----
verdict unlisted --depth full --references "$REFS" unlisted
exits unlisted "unlisted_runtime_full: exit 1" 1
matches unlisted "unlisted_runtime_full: an objc blocker, unclassified-objc-runtime-import @ its site" \
  "^\{$(blocker_at unlisted | sed 's/[][{}().*+?^$|\\]/\\&/g')[0-9a-f]+\"\}\$"
want=$(if command -v sha256sum >/dev/null 2>&1; then sha256sum "$REFS/manifest.json"; else shasum -a 256 "$REFS/manifest.json"; fi | cut -d' ' -f1)
grep -qF "\"objc_manifest_sha256\":\"$want\"" "$T/unlisted.json" && [ ${#want} = 64 ] \
  && ok "unlisted_runtime_full: references.objc_manifest_sha256 is the manifest's" \
  || bad "unlisted_runtime_full: manifest digest" "want $want; $(grep -o '"references":{[^}]*}' "$T/unlisted.json")"
lacks unlisted "unlisted_runtime_full: no light-depth note" '"subject":"not checked'

# ---- geometry_full ----
verdict geometry --depth full --references "$REFS" geometry
lacks geometry "geometry_full: no objc finding" '"check":"objc"'
exits geometry "geometry_full: exit 0" 0

# ---- light_skips ----
verdict light --depth light geometry
[ "$(findings light | grep -c '"check":"objc"')" = 1 ] \
  && has light "light_skips: one speculative objc note" '{"address":"geometry","alternatives":[],"check":"objc","evidence":{"depth":"light"},"lowered":false,"remedy":null,"severity":"speculative","subject":"not checked at light depth"}' \
  || bad "light_skips: objc findings" "$(findings light | grep '"check":"objc"')"
grep -qF '"objc_manifest_sha256":null' "$T/light.json" && ok "light_skips: no manifest digest at light depth" \
  || bad "light_skips: manifest digest" "$(grep -o '"references":{[^}]*}' "$T/light.json")"

# ---- refs_missing ----
verdict refsfull --depth full --references /nonexistent geometry
exits refsfull "refs_missing: --depth full cannot run without a reference set: exit 4" 4
[ ! -f "$T/refsfull.json" ] && ok "refs_missing: no report" || bad "refs_missing: a report" "$(cat "$T/refsfull.json")"
verdict refslight --depth light --references /nonexistent geometry
exits refslight "refs_missing: --depth light never reads it: exit 0" 0
mkdir "$T/norefs"
verdict refsnomanifest --depth full --references "$T/norefs" geometry
exits refsnomanifest "refs_missing: a directory with no manifest.json: exit 4" 4

# ---- one_image_unmeasurable: the analysis that fails is that image's, every other is still judged ----
verdict both --depth full --references "$REFS" both
exits both "one_image_unmeasurable: exit 1, not 4" 1
matches both "one_image_unmeasurable: the failing image's blocker" "^\{$(blocker_at both/unlisted | sed 's/[][{}().*+?^$|\\]/\\&/g')"
lacks both "one_image_unmeasurable: no objc finding at the other" '"address":"both/geometry","alternatives":\[\],"check":"objc"'

# ---- fat_slices: each slice its own analysis, at its own address ----
verdict fat --depth full --references "$REFS" fat
matches fat "fat_slices: the x86_64h slice's blocker at fat!x86_64h" "^\{$(blocker_at 'fat!x86_64h' | sed 's/[][{}().*+?^$|\\]/\\&/g')"
lacks fat "fat_slices: nothing at the x86_64 slice" '"address":"fat!x86_64","alternatives":\[\],"check":"objc"'
verdict fatlight --depth light fat
[ "$(findings fatlight | grep '"check":"objc"' | sed 's/^{"address":"\([^"]*\)".*/\1/' | tr '\n' ' ')" = 'fat!x86_64 fat!x86_64h ' ] \
  && ok "fat_slices: at light depth, a note per slice" || bad "fat_slices: light notes" "$(findings fatlight | grep '"check":"objc"')"

# ---- objc_lowered: an image analysed after the classic lowering says so ----
verdict chained --depth full --references "$REFS" chained
matches chained "objc_lowered: the blocker is measured after the lowering" "^\{$(blocker_at chained true | sed 's/[][{}().*+?^$|\\]/\\&/g')"

# ---- own_dependency: what the input ships is found, as the loads check finds it ----
verdict own --depth full --references "$REFS" own
exits own "own_dependency: an app loading its own @rpath/libo.dylib is ready to try at full depth" 0
lacks own "own_dependency: no objc finding, no missing-dependency" '"check":"objc"|missing-dependency'
verdict send --depth full --references "$REFS" send
exits send "open_send: a send to a class 10.9 lacks still blocks: exit 1" 1
matches send "open_send: the objc blocker names the send" '^\{"address":"send/send","alternatives":\[\],"check":"objc","evidence":\{"function":"[^"]*","proof":"[^"]*","verdict":"un(supported|resolved)"\},"lowered":false,"remedy":\{"kind":"none-known",[^}]*\},"severity":"blocker","subject":"new on [^"]* @0x[0-9a-f]+"\}$'
lacks send "open_send: no dependency finding beside it" 'dependency'
verdict ctx --depth full --references "$REFS" ctx
exits ctx "unknown_context: a library beside an unknown executable is not a blocker: exit 0" 0
matches ctx "unknown_context: objc says it speculatively, naming the library" '^\{"address":"ctx/plug.dylib","alternatives":\[\],"check":"objc","evidence":\{"detail":"[^"]*"\},"lowered":false,"remedy":\{"kind":"tool",[^}]*\},"severity":"speculative","subject":"unknown-context-dependency @executable_path/libx.dylib"\}$'

# ---- weak_loads: a weak load of what the input ships is a load; of what it does not, nothing ----
verdict weak --depth full --references "$REFS" weak
exits weak "weak_shipped: an app weak-linking the libo.dylib it ships is ready to try at full depth" 0
grep -qF '"result":"ready-to-try"' "$T/weak.json" && ok "weak_shipped: ready to try" || bad "weak_shipped: verdict" "$(findings weak)"
verdict weakgone --depth full --references "$REFS" weakgone
lacks weakgone "weak_absent: no objc finding for a weak load the input does not ship" '"check":"objc"'

# ---- missing_once: a missing library's blocker is the loads check's; the objc one cites it ----
verdict gone --depth full --references "$REFS" gone
exits gone "missing_once: exit 1" 1
matches gone "missing_once: the loads blocker" '^\{"address":"gone/gone","alternatives":\[\],"check":"loads",.*"severity":"blocker","subject":"@rpath/libgone.dylib"\}$'
has gone "missing_once: the objc finding is speculative and cites the loads finding" '{"address":"gone/gone","alternatives":[],"check":"objc","evidence":{"detail":"@rpath/libgone.dylib: missing, by the dependency map","loads_finding_at":"gone/gone"},"lowered":false,"remedy":{"kind":"tool","lines":[],"provider":null,"speculative":false,"text":"the loads finding for this library says how to supply it; drydock-verdict then reads it","tool":"drydock-verdict"},"severity":"speculative","subject":"missing-dependency @rpath/libgone.dylib"}'

# ---- duplicate_class: two images defining one class are named by their addresses ----
verdict dup --depth full --references "$REFS" dup
matches dup "duplicate_class: the evidence names both images by address" \
  '"check":"objc","evidence":\{"detail":"class Dup is defined by both dup/libd(1\.dylib and dup/libd2|2\.dylib and dup/libd1)\.dylib"\}'

# ---- no_report_leak: no stage path, no stage file name ----
STAGED='(^|[^0-9A-Za-z_])m[0-9]+h?([^0-9A-Za-z_]|$)'   # a staged image's name
leaks=
for f in "$T"/*.json "$T"/*.out; do
  grep -qF -e "$T" "$f" && leaks="$leaks $f:\$T"
  grep -qE "objc-[0-9]|$STAGED" "$f" && leaks="$leaks $f:stage-name"
done
printf '%s\n' "x $T/stage/drydock-verdict.1/q" 'objc-3.json' 'class Foo is defined by both m0 and m3' >"$T/seeded.txt"
n=0
grep -qF -e "$T" "$T/seeded.txt" && n=$((n + 1))
grep -qE 'objc-[0-9]' "$T/seeded.txt" && n=$((n + 1))
grep -E "$STAGED" "$T/seeded.txt" | grep -qxF 'class Foo is defined by both m0 and m3' && n=$((n + 1))
[ "$n" = 3 ] && ok "no_report_leak: the sweep finds each kind in a seeded file" || bad "no_report_leak: positive control" "$n of 3"
[ "$(ls "$T"/*.json | wc -l)" -ge 8 ] && [ -z "$leaks" ] && ok "no_report_leak: $(ls "$T"/*.json | wc -l | tr -d ' ') reports and summaries" \
  || bad "no_report_leak" "$leaks"
[ -z "$(ls -A "$T/stage")" ] && ok "every run removed its stage" || bad "stage left behind" "$(ls -AR "$T/stage")"

echo "verdict_objc_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_objc_test.sh'
