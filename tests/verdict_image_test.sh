#!/bin/sh
# platform: host-agnostic -- drydock-verdict's checks 2-5 (floor, chained-fixups, format, code-signature) on dylibs
#   built here with clang22 and on hand-laid images from tests/mkchained.c, mkminos.c and mkrelmeth.c, against the
#   committed floor tables; nothing it builds is run
#   usage: verdict_image_test.sh MKCHAINED MKMINOS MKRELMETH DRYDOCK_MACHO_REWRITE
#          (DRYDOCK_VERDICT names the drydock-verdict to run, DRYDOCK_MAKEFAT the makefat that builds fat files)
# Report assertions are on the report's exact bytes: one finding per line, compared whole.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
: "${DRYDOCK_MAKEFAT:?names the built makefat (CTest sets it)}"
MAKEFAT=$DRYDOCK_MAKEFAT
V=$DRYDOCK_VERDICT
MKCHAINED=${1:?usage: verdict_image_test.sh MKCHAINED MKMINOS MKRELMETH DRYDOCK_MACHO_REWRITE}
MKMINOS=${2:?usage: verdict_image_test.sh MKCHAINED MKMINOS MKRELMETH DRYDOCK_MACHO_REWRITE}
MKRELMETH=${3:?usage: verdict_image_test.sh MKCHAINED MKMINOS MKRELMETH DRYDOCK_MACHO_REWRITE}
DMR=${4:?usage: verdict_image_test.sh MKCHAINED MKMINOS MKRELMETH DRYDOCK_MACHO_REWRITE}
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-image.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }
. "$ROOT/tests/lib/toolchain.sh"
TABLES="--floor $ROOT/reference/loads/floor.tsv --exports $ROOT/reference/loads/exports.tsv.gz"

# verdict NAME FILE: judge $T/build/FILE, copied to $T/run/FILE; the report in $T/NAME.json; sets vrc.
verdict() {
  rm -f "$T/$1.json" "$T/run/$2"
  cp "$T/build/$2" "$T/run/$2" || exit 1
  (cd "$T/run" && TMPDIR=$T/stage "$V" $TABLES --report "$T/$1.json" "$2") >"$T/$1.out" 2>"$T/$1.err"
  vrc=$?
}
findings() {  # NAME: the report's findings, one a line
  awk '{ s = s $0 } END {
    i = index(s, "\"findings\":["); if (!i) exit; s = substr(s, i + 12)
    j = index(s, "],\"inputs\":["); s = substr(s, 1, j - 1)
    while ((k = index(s, "},{\"address\":")) > 0) { print substr(s, 1, k); s = substr(s, k + 2) }
    if (s != "") print s }' "$T/$1.json"
}
has() {  # NAME LABEL FINDING: FINDING is one of NAME's findings, exactly
  if findings "$1" | grep -qxF -- "$3"; then ok "$2"; else bad "$2" "no finding $3; findings: $(findings "$1")"; fi
}
lacks() {  # NAME LABEL PATTERN: NAME has findings, and none matches the extended regex PATTERN
  if [ -z "$(findings "$1" 2>/dev/null)" ]; then bad "$2" "no findings at all"
  elif findings "$1" | grep -qE -- "$3"; then bad "$2" "$(findings "$1" | grep -E -- "$3")"; else ok "$2"; fi
}
exits() {  # NAME LABEL RC
  [ "$vrc" = "$3" ] && ok "$2" || bad "$2" "exit $vrc, wanted $3; stderr $(cat "$T/$1.err")"
}
# lcoff FILE CMD: the file offset of FILE's first load command named CMD (a thin 64-bit image)
lcoff() { "$OTOOL" -l "$1" | awk -v want="$2" '$1 == "cmd" { c = $2 } $1 == "cmdsize" { if (c == want) { print 32 + off; exit } off += $2 }'; }
RETARGET='{"kind":"retarget","lines":["target 10.9"],"provider":null,"speculative":false,"text":"retarget the image to 10.9","tool":null}'
floor() {  # ADDRESS LOAD_COMMAND VERSION: the floor blocker
  printf '{"address":"%s","alternatives":[],"check":"floor","evidence":{"load_command":"%s","minos":"%s"},"lowered":false,"remedy":%s,"severity":"blocker","subject":"%s"}' \
    "$1" "$2" "$3" "$RETARGET" "$3"
}

mkdir "$T/run" "$T/build" "$T/stage"
cd "$T/build" || exit 1
printf 'int puts(const char *s) { return 0; }\nvoid binder(void) __asm__("dyld_stub_binder");\nvoid binder(void) {}\n' >sys.c
"$CC" -nodefaultlibs -dynamiclib -install_name /usr/lib/libSystem.B.dylib -o libSystem.B.dylib sys.c || exit 1
printf 'int puts(const char *);\nint f(void) { return puts("f"); }\n' >f.c
dylib() {  # OUT FLAG...: f.c as a dylib linked to the stub libSystem
  out=$1; shift
  "$CC" -nodefaultlibs -dynamiclib -install_name "@rpath/$out" "$@" -o "$out" f.c libSystem.B.dylib || exit 1
}
dylib ten9.dylib -mmacosx-version-min=10.9
cd "$T" || exit 1

# ---- floor_build_version ----
dylib_in_build() { (cd "$T/build" && dylib "$@"); }
dylib_in_build v11.dylib -mmacosx-version-min=11.0 || exit 1
verdict v11 v11.dylib
exits v11 "floor_build_version: exit 1" 1
has v11 "floor_build_version: a floor blocker, subject 11.0, remedy target 10.9" "$(floor v11.dylib LC_BUILD_VERSION 11.0)"

# ---- floor_ten_ten: compared as numbers, not text ----
cp build/ten9.dylib build/v1010.dylib && "$MKMINOS" vmin build/v1010.dylib 10.10 10.10 || exit 1
verdict v1010 v1010.dylib
exits v1010 "floor_ten_ten: 10.10 exits 1" 1
has v1010 "floor_ten_ten: 10.10 is above 10.9" "$(floor v1010.dylib LC_VERSION_MIN_MACOSX 10.10)"
cp build/ten9.dylib build/v1095.dylib && "$MKMINOS" vmin build/v1095.dylib 10.9.5 10.9.5 || exit 1
verdict v1095 v1095.dylib
exits v1095 "floor_ten_ten: 10.9.5 exits 0" 0
lacks v1095 "floor_ten_ten: 10.9.5 has no floor finding" '"check":"floor"'
verdict ten9 ten9.dylib
exits ten9 "floor: a 10.9 dylib exits 0" 0
lacks ten9 "floor: a 10.9 dylib has no image finding" '"check":"(floor|chained-fixups|format|code-signature|examined)"'

# ---- floor_other_platform: a minos for another platform is no macOS floor ----
cp build/ten9.dylib build/ios.dylib && "$MKMINOS" bv build/ios.dylib 2 9.0 9.0 || exit 1
verdict ios ios.dylib
exits ios "floor_other_platform: exit 1" 1
has ios "floor_other_platform: a floor blocker for platform 2, none known" \
  '{"address":"ios.dylib","alternatives":[],"check":"floor","evidence":{"load_command":"LC_BUILD_VERSION","minos":"9.0","platform":"2"},"lowered":false,"remedy":{"kind":"none-known","lines":[],"provider":null,"speculative":false,"text":"built for another platform than macOS","tool":null},"severity":"blocker","subject":"platform 2"}'

# ---- chained: judged after the classic lowering, and every finding there says so ----
"$MKCHAINED" make build/chained.dylib || exit 1
verdict chained chained.dylib
exits chained "chained: exit 1" 1
has chained "chained: a chained-fixups blocker, remedy target 10.9" \
  "{\"address\":\"chained.dylib\",\"alternatives\":[],\"check\":\"chained-fixups\",\"evidence\":{\"load_command\":\"LC_DYLD_CHAINED_FIXUPS\"},\"lowered\":true,\"remedy\":$RETARGET,\"severity\":\"blocker\",\"subject\":\"LC_DYLD_CHAINED_FIXUPS\"}"
n=$(findings chained | grep -c '"address":"chained\.dylib"')
unl=$(findings chained | grep '"address":"chained\.dylib"' | grep -vc '"lowered":true')
[ "$n" -ge 3 ] && [ "$unl" = 0 ] && ok "chained: all $n findings at chained.dylib are lowered" \
  || bad "chained: lowered on every finding" "$unl of $n not: $(findings chained)"
# The floor's evidence is the vendor's own command, mkchained's LC_BUILD_VERSION 12.0, not the
# LC_VERSION_MIN_MACOSX the lowering keeps it as.
has chained "chained: the floor read on the image as found" \
  "{\"address\":\"chained.dylib\",\"alternatives\":[],\"check\":\"floor\",\"evidence\":{\"load_command\":\"LC_BUILD_VERSION\",\"minos\":\"12.0\"},\"lowered\":true,\"remedy\":$RETARGET,\"severity\":\"blocker\",\"subject\":\"12.0\"}"

# ---- chained_refused: mkchained make-badord, whose conversion fails its own verification ----
"$MKCHAINED" make-badord build/badord.dylib || exit 1
verdict badord badord.dylib
exits badord "chained_refused: exit 1" 1
has badord "chained_refused: not examined, the subject the lowering's message" \
  '{"address":"badord.dylib","alternatives":[],"check":"examined","evidence":{"check":"chained-fixups","why":"Bad ordinal 1; verifying the conversion: a bind names an import the table lacks (segment 1, offset 0x8); refusing rather than writing a binary whose fixups are wrong"},"lowered":false,"remedy":{"kind":"none-known","lines":[],"provider":null,"speculative":false,"text":"the member could not be examined","tool":null},"severity":"blocker","subject":"chained-fixups: Bad ordinal 1; verifying the conversion: a bind names an import the table lacks (segment 1, offset 0x8); refusing rather than writing a binary whose fixups are wrong"}'
n=$(findings badord | grep -c '"address":"badord\.dylib"')
[ "$n" = 1 ] && ok "chained_refused: no other finding at it (no floor, no objc)" || bad "chained_refused: other findings" "$(findings badord)"
[ ! -s "$T/badord.out" ] || ! grep -qE '^(Found|Processed|Removed|Chained|Exports|Bad|ERROR)' "$T/badord.out" \
  && ok "chained_refused: the lowering's own output is not in the summary" || bad "chained_refused: summary" "$(cat "$T/badord.out")"
[ ! -s "$T/badord.err" ] && ok "chained_refused: nothing on stderr" || bad "chained_refused: stderr" "$(cat "$T/badord.err")"

# ---- exports_trie: which remedy follows from what target 10.9 does with the trie, measured with the shipped tool ----
echo 'target 10.9' | "$DMR" build/chained.dylib "$T/chained.lowered" >"$T/lower.out" 2>&1 \
  || { bad "exports_trie: target 10.9" "$(cat "$T/lower.out")"; }
"$DMR" info "$T/chained.lowered" >"$T/lowered.info" 2>&1
if grep -qE '^LC\[[0-9]+\] LC_DYLD_INFO(_ONLY)? ' "$T/lowered.info" && ! grep -q 'LC_DYLD_EXPORTS_TRIE' "$T/lowered.info"; then
  echo "note: target 10.9 leaves an LC_DYLD_INFO_ONLY and no LC_DYLD_EXPORTS_TRIE: remedy retarget"
  want=$RETARGET
else
  echo "note: target 10.9 leaves no dyld-info export trie: remedy none-known"
  want='{"kind":"none-known","lines":[],"provider":null,"speculative":false,"text":"no lowering leaves an export trie 10.9 reads","tool":null}'
fi
has chained "exports_trie: a format blocker, its remedy what target 10.9 does" \
  "{\"address\":\"chained.dylib\",\"alternatives\":[],\"check\":\"format\",\"evidence\":{\"load_command\":\"LC_DYLD_EXPORTS_TRIE\"},\"lowered\":true,\"remedy\":$want,\"severity\":\"blocker\",\"subject\":\"LC_DYLD_EXPORTS_TRIE without a dyld-info export trie\"}"

# ---- lc_malformed: a load command whose cmdsize is 0 ----
cp build/ten9.dylib build/zero.dylib
o=$(lcoff build/zero.dylib LC_UUID)
[ -n "$o" ] && printf '\000\000\000\000' | dd of=build/zero.dylib bs=1 seek=$((o + 4)) conv=notrunc 2>/dev/null || exit 1
verdict zero zero.dylib
exits zero "lc_malformed: exit 1" 1
findings zero | grep '"address":"zero\.dylib"' >"$T/zero.at"
[ "$(wc -l <"$T/zero.at" | tr -d ' ')" = 1 ] && grep -qF '"check":"examined"' "$T/zero.at" && grep -qF '"subject":"format: ' "$T/zero.at" \
  && ok "lc_malformed: one finding, examined, subject format: ... ($(sed 's/.*"subject":"\([^"]*\)".*/\1/' "$T/zero.at"))" \
  || bad "lc_malformed" "$(findings zero)"

# ---- relative_methods ----
"$MKRELMETH" make plain build/relmeth || exit 1
verdict relmeth relmeth
exits relmeth "relative_methods: exit 1" 1
findings relmeth | grep -qE '^\{"address":"relmeth","alternatives":\[\],"check":"format","evidence":\{"lists":"[1-9][0-9]*"\},"lowered":false,"remedy":\{"kind":"retarget","lines":\["target 10\.9"\],"provider":null,"speculative":false,"text":"retarget the image to 10\.9","tool":null\},"severity":"blocker","subject":"relative-method-lists"\}$' \
  && ok "relative_methods: a format blocker, relative-method-lists, target 10.9" || bad "relative_methods" "$(findings relmeth)"

# ---- unknown_required_lc: LC_UUID's cmd made 0x80000099 ----
cp build/ten9.dylib build/req.dylib
o=$(lcoff build/req.dylib LC_UUID)
[ -n "$o" ] && printf '\231\000\000\200' | dd of=build/req.dylib bs=1 seek="$o" conv=notrunc 2>/dev/null || exit 1
verdict req req.dylib
exits req "unknown_required_lc: exit 1" 1
has req "unknown_required_lc: a format blocker, none known" \
  '{"address":"req.dylib","alternatives":[],"check":"format","evidence":{"cmd":"0x80000099"},"lowered":false,"remedy":{"kind":"none-known","lines":[],"provider":null,"speculative":false,"text":"10.9'"'"'s dyld refuses a required load command it does not know","tool":null},"severity":"blocker","subject":"load command 0x80000099"}'
cp build/ten9.dylib build/unreq.dylib
printf '\231\000\000\000' | dd of=build/unreq.dylib bs=1 seek="$o" conv=notrunc 2>/dev/null || exit 1
verdict unreq unreq.dylib
exits unreq "unknown_required_lc: 0x99, not required, exits 0" 0

# ---- adhoc_signed ----
dylib_in_build adhoc.dylib -mmacosx-version-min=10.9 -Wl,-adhoc_codesign || exit 1
verdict adhoc adhoc.dylib
exits adhoc "adhoc_signed: exit 0" 0
has adhoc "adhoc_signed: a speculative code-signature finding, remedy load-command delete codesig" \
  '{"address":"adhoc.dylib","alternatives":[],"check":"code-signature","evidence":{"code_directories":"1","hash_type":"2","page_log2":"12","version":"0x20400"},"lowered":false,"remedy":{"kind":"recipe","lines":["load-command delete codesig"],"provider":null,"speculative":false,"text":"delete the code signature","tool":null},"severity":"speculative","subject":"CodeDirectory version 0x20400, hash type 2"}'
grep -qF '"draft_recipe":[{"address":"adhoc.dylib","lines":["load-command delete codesig"]}]' "$T/adhoc.json" \
  && ok "adhoc_signed: the line is in the draft recipe" || bad "adhoc_signed: draft recipe" "$(cat "$T/adhoc.json")"
lacks ten9 "adhoc_signed: an unsigned dylib has no code-signature finding" '"check":"code-signature"'

# ---- fat_slices: a fat file's x86_64 slice, refused or lowered, and its x86_64h slice, each at its own address ----
cp build/v11.dylib build/h11.dylib
printf '\010\000\000\200' | dd of=build/h11.dylib bs=1 seek=8 conv=notrunc 2>/dev/null || exit 1
"$MAKEFAT" build/fatbad.dylib build/badord.dylib 0x1000007 3 12 build/h11.dylib 0x1000007 8 12 || exit 1
verdict fatbad fatbad.dylib
findings fatbad | grep -F '"address":"fatbad.dylib!x86_64"' | grep -qF '"check":"examined","evidence":{"check":"chained-fixups"' \
  && ok "fat_slices: a refused x86_64 slice not examined at !x86_64" || bad "fat_slices: refused slice" "$(findings fatbad)"
has fatbad "fat_slices: the x86_64h slice beside it judged at !x86_64h" "$(floor 'fatbad.dylib!x86_64h' LC_BUILD_VERSION 11.0)"
has fatbad "fat_slices: the objc check skipped for the x86_64h slice is listed at its address" \
  '{"address":"fatbad.dylib!x86_64h","alternatives":[],"check":"objc","evidence":{"depth":"light"},"lowered":false,"remedy":null,"severity":"speculative","subject":"not checked at light depth"}'
"$MAKEFAT" build/fatchained.dylib build/chained.dylib 0x1000007 3 12 build/h11.dylib 0x1000007 8 12 || exit 1
verdict fatchained fatchained.dylib
findings fatchained | grep -F '"address":"fatchained.dylib!x86_64"' >"$T/fc.at"
[ -s "$T/fc.at" ] && ! grep -qv '"lowered":true' "$T/fc.at" && grep -qF '"check":"chained-fixups"' "$T/fc.at" \
  && ok "fat_slices: a lowered x86_64 slice's findings at !x86_64, all lowered" || bad "fat_slices: lowered slice" "$(findings fatchained)"
has fatchained "fat_slices: the x86_64h slice's are not" "$(floor 'fatchained.dylib!x86_64h' LC_BUILD_VERSION 11.0)"

[ -z "$(ls -A "$T/stage")" ] && ok "every run removed its stage" || bad "stage left behind" "$(ls -A "$T/stage")"

echo "verdict_image_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_image_test.sh'
