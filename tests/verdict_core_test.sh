#!/bin/sh
# platform: host-agnostic -- drydock-verdict's report and summary on committed walker fixtures and on dylibs built
#   here with clang22 against the committed floor tables; nothing it builds is run
#   usage: verdict_core_test.sh BINDIR INVENTORY_DRIVER   (DRYDOCK_VERDICT names the drydock-verdict to run)
#          BINDIR holds makefat; INVENTORY_DRIVER prints what vd_inventory_build staged.
# Every report assertion is on the report's exact bytes: one finding per line, compared whole.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
BIN=${1:?usage: verdict_core_test.sh BINDIR INVENTORY_DRIVER}
DRV=${2:?usage: verdict_core_test.sh BINDIR INVENTORY_DRIVER}
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
FIX=$ROOT/tests/fixtures/walk
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-core.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }
. "$ROOT/tests/lib/toolchain.sh"
TABLES="--floor $ROOT/reference/loads/floor.tsv --exports $ROOT/reference/loads/exports.tsv.gz"

# verdict NAME ARG...: run in $T/run, report to $T/NAME.json, stdout and stderr kept; sets vrc.
verdict() {
  name=$1; shift
  rm -f "$T/$name.json"
  (cd "$T/run" && TMPDIR=$T/stage "$V" $TABLES --report "$T/$name.json" "$@") >"$T/$name.out" 2>"$T/$name.err"
  vrc=$?
}
# findings NAME: the report's findings, one a line.
findings() {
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
count() {  # NAME LABEL N: NAME has N findings
  got=$(findings "$1" | wc -l | tr -d ' ')
  [ "$got" = "$3" ] && ok "$2" || bad "$2" "$got findings, wanted $3: $(findings "$1")"
}
exits() {  # NAME LABEL RC
  [ "$vrc" = "$3" ] && ok "$2" || bad "$2" "exit $vrc, wanted $3; stderr $(cat "$T/$1.err")"
}
RECAULK='{"address":"","alternatives":[],"check":"recaulk","evidence":{},"lowered":false,"remedy":null,"severity":"note","subject":"Recaulk remedies were not checked"}'
objc() { printf '{"address":"%s","alternatives":[],"check":"objc","evidence":{"depth":"light"},"lowered":false,"remedy":null,"severity":"speculative","subject":"not checked at light depth"}' "$1"; }
NONE_KNOWN='{"kind":"none-known","lines":[],"provider":null,"speculative":false,"text":"the member could not be examined","tool":null}'
REBUILD='{"kind":"rebuild","lines":[],"provider":null,"speculative":false,"text":"rebuild for x86_64","tool":null}'

# The fixtures: a stub libSystem under its real install name, outside every input, and dylibs linked to it.
mkdir "$T/run" "$T/build" "$T/stage"
cd "$T/build" || exit 1
printf 'int puts(const char *s) { return 0; }\nvoid binder(void) __asm__("dyld_stub_binder");\nvoid binder(void) {}\n' >sys.c
"$CC" -nodefaultlibs -dynamiclib -install_name /usr/lib/libSystem.B.dylib -o libSystem.B.dylib sys.c || exit 1
printf 'int puts(const char *);\nint f(void) { return puts("f"); }\n' >f.c
"$CC" -mmacosx-version-min=10.9 -nodefaultlibs -dynamiclib -install_name @rpath/lib.dylib -o x86.dylib f.c libSystem.B.dylib || exit 1
"$CC" -mmacosx-version-min=11.0 -nodefaultlibs -dynamiclib -install_name @rpath/lib.dylib -o x86-11.dylib f.c libSystem.B.dylib || exit 1
printf 'int f(void) { return 1; }\n' >g.c
# A clang22 without the AArch64 target cannot build one: then an x86_64 dylib's cputype is made arm64's, which is
# all check 1 reads.
if ! "$CC_ARM64" -nodefaultlibs -dynamiclib -install_name @rpath/a.dylib -o arm.dylib g.c 2>arm.err; then
  echo "note: $CC_ARM64 cannot build arm64 ($(head -1 arm.err)); arm.dylib is x86.dylib with arm64's cputype"
  cp x86.dylib arm.dylib && printf '\014\000\000\001\000\000\000\000' | dd of=arm.dylib bs=1 seek=4 conv=notrunc 2>/dev/null || exit 1
fi
printf 'int g(void) { return 0; }\n' >gone.c
"$CC" -mmacosx-version-min=10.9 -nodefaultlibs -dynamiclib -install_name @loader_path/gone.dylib -o gone.dylib gone.c || exit 1
printf 'int f(void);\nint g(void);\nint main(void) { return f() + g(); }\n' >app.c
"$CC" -mmacosx-version-min=10.9 -nodefaultlibs -o app app.c x86.dylib gone.dylib -rpath @loader_path/. libSystem.B.dylib || exit 1
cp x86-11.dylib h.dylib
printf '\010\000\000\200' | dd of=h.dylib bs=1 seek=8 conv=notrunc 2>/dev/null || exit 1
"$BIN/makefat" fat.dylib x86.dylib 0x1000007 3 12 arm.dylib 0x100000c 0 14 || exit 1
"$BIN/makefat" fath.dylib x86.dylib 0x1000007 3 12 h.dylib 0x1000007 8 12 || exit 1
# wp defines operator new strongly, linked against a libw without it; the libw shipped beside it defines it weakly.
printf 'int w(void) { return 0; }\n' >wlink.c
"$CC" -mmacosx-version-min=10.9 -nodefaultlibs -dynamiclib -install_name @rpath/libw.dylib -o libw-link.dylib wlink.c libSystem.B.dylib || exit 1
printf 'void *opnew(unsigned long) __asm__("__Znwm");\n__attribute__((weak)) void *opnew(unsigned long n) { return (void *)n; }\nint w(void) { return opnew(1) != 0; }\n' >w.c
"$CC" -mmacosx-version-min=10.9 -nodefaultlibs -dynamiclib -install_name @rpath/libw.dylib -o libw.dylib w.c libSystem.B.dylib || exit 1
printf 'void *opnew(unsigned long) __asm__("__Znwm");\nvoid *opnew(unsigned long n) { return (void *)(n + 1); }\nint w(void);\nint main(void) { return w() + (opnew(0) != 0); }\n' >wp.c
"$CC" -mmacosx-version-min=10.9 -nodefaultlibs -o wp wp.c libw-link.dylib -rpath @loader_path/. libSystem.B.dylib || exit 1
cd "$T" || exit 1

# ---- usage: exit 2, nothing written ----
cp "$T/build/x86.dylib" "$T/run/lib.dylib"
usage() {  # LABEL ARG...: exit 2, a usage line, no report
  label=$1; shift
  rm -f "$T/u.json"
  (cd "$T/run" && "$V" "$@") >"$T/u.out" 2>"$T/u.err"; rc=$?
  if [ "$rc" = 2 ] && [ ! -e "$T/u.json" ] && [ ! -s "$T/u.out" ] && grep -q '^usage: drydock-verdict ' "$T/u.err"; then ok "usage: $label"
  else bad "usage: $label" "exit $rc, stdout $(cat "$T/u.out"), stderr $(cat "$T/u.err")"; fi
}
usage "no INPUT" $TABLES --report "$T/u.json"
usage "--depth deep" $TABLES --depth deep --report "$T/u.json" lib.dylib
usage "--walk with --report" --walk --report "$T/u.json" lib.dylib
usage "--walk with --depth" --walk --depth light lib.dylib
usage "--report without a file" lib.dylib --report
printf 'keep me' >"$T/existing.json"
(cd "$T/run" && "$V" $TABLES --report "$T/existing.json" lib.dylib) >"$T/u.out" 2>"$T/u.err"; rc=$?
[ "$rc" = 2 ] && [ "$(cat "$T/existing.json")" = 'keep me' ] && [ ! -s "$T/u.out" ] \
  && ok "usage: an existing --report: exit 2, the file unchanged ($(cat "$T/u.err"))" \
  || bad "usage: an existing --report" "exit $rc, file [$(cat "$T/existing.json")], stdout $(cat "$T/u.out")"

# ---- unreadable: exit 4 ----
verdict missing nonesuch.dylib
[ "$vrc" = 4 ] && [ ! -e "$T/missing.json" ] && grep -qxF 'drydock-verdict: nonesuch.dylib: cannot be read' "$T/missing.err" \
  && ok "unreadable: a missing INPUT exits 4" || bad "unreadable: missing INPUT" "exit $vrc, $(cat "$T/missing.err")"
rm -f "$T/nofloor.json"
(cd "$T/run" && "$V" --floor /nonexistent --exports "$ROOT/reference/loads/exports.tsv.gz" --report "$T/nofloor.json" lib.dylib) \
  >"$T/nofloor.out" 2>"$T/nofloor.err"; rc=$?
[ "$rc" = 4 ] && [ ! -e "$T/nofloor.json" ] && [ -s "$T/nofloor.err" ] && ok "unreadable: --floor /nonexistent exits 4" \
  || bad "unreadable: --floor /nonexistent" "exit $rc, $(cat "$T/nofloor.err")"
rm -f "$T/noex.json"
(cd "$T/run" && "$V" --floor "$ROOT/reference/loads/floor.tsv" --exports /nonexistent --report "$T/noex.json" lib.dylib) \
  >"$T/noex.out" 2>"$T/noex.err"; rc=$?
[ "$rc" = 4 ] && [ ! -e "$T/noex.json" ] && ok "unreadable: --exports /nonexistent exits 4" \
  || bad "unreadable: --exports /nonexistent" "exit $rc, $(cat "$T/noex.err")"

# ---- root_input: / and what names it exit 2 ----
for r in / // /. /.. /usr/..; do
  verdict root "$r"
  [ "$vrc" = 2 ] && [ ! -e "$T/root.json" ] && ok "root_input: '$r' exits 2 ($(cat "$T/root.err"))" \
    || bad "root_input: '$r'" "exit $vrc, $(cat "$T/root.err")"
done

# ---- tarball_input: by content, exit 2 ----
printf '\037\213\010\000\000\000\000\000\000\003' >"$T/run/x.tar.gz"
dd if=/dev/zero of="$T/run/plain" bs=512 count=2 2>/dev/null
printf 'ustar' | dd of="$T/run/plain" bs=1 seek=257 conv=notrunc 2>/dev/null
for tb in x.tar.gz plain; do
  verdict tar "$tb"
  [ "$vrc" = 2 ] && [ ! -e "$T/tar.json" ] && [ ! -s "$T/tar.out" ] \
    && grep -qxF 'drydock-verdict does not read tarballs: unpack it and name the directory' "$T/tar.err" \
    && ok "tarball_input: $tb exits 2" || bad "tarball_input: $tb" "exit $vrc, $(cat "$T/tar.err")"
done
rm -f "$T/run/x.tar.gz" "$T/run/plain"

# ---- ready ----
verdict ready lib.dylib
exits ready "ready: exit 0" 0
[ "$(sed -n 1p "$T/ready.out")" = 'lib.dylib: ready to try' ] && ok "ready: summary line 1" || bad "ready: summary" "$(cat "$T/ready.out")"
grep -qF '"result":"ready-to-try"' "$T/ready.json" && ok "ready: result ready-to-try" || bad "ready: result" "$(cat "$T/ready.json")"
count ready "ready: three findings, the Recaulk, objc and weak-defs floor notes" 3
has ready "ready: the recaulk note" "$RECAULK"
has ready "ready: objc not checked at light depth" "$(objc lib.dylib)"
grep -qE '"inputs":\[\{"address":"lib\.dylib","kind":"macho","sha256":"[0-9a-f]{64}"\}\]' "$T/ready.json" \
  && ok "ready: inputs" || bad "ready: inputs" "$(cat "$T/ready.json")"
grep -qF '"options":{"depth":"light","executable":null,"recaulk":null}' "$T/ready.json" \
  && ok "ready: options" || bad "ready: options" "$(cat "$T/ready.json")"
grep -qE '"references":\{"exports_sha256":"[0-9a-f]{64}","floor_sha256":"[0-9a-f]{64}","objc_manifest_sha256":null\}' "$T/ready.json" \
  && ok "ready: references" || bad "ready: references" "$(cat "$T/ready.json")"
grep -qE '^\{"draft_recipe":\[\],"draft_recipe_note":"derived from static findings, never tested","findings":\[.*\],"inputs":\[.*\],"options":\{.*\},"references":\{.*\},"result":"ready-to-try","schema":1,"tool":"drydock-verdict [^"]+"\}$' "$T/ready.json" \
  && ok "ready: top-level keys in order" || bad "ready: top-level keys" "$(cat "$T/ready.json")"

# ---- arch_arm64_only ----
cp "$T/build/arm.dylib" "$T/run/a.dylib"
verdict arm a.dylib
exits arm "arch_arm64_only: exit 1" 1
has arm "arch_arm64_only: an arch blocker, rebuild" \
  "{\"address\":\"a.dylib\",\"alternatives\":[],\"check\":\"arch\",\"evidence\":{\"slices\":[\"arm64\"]},\"lowered\":false,\"remedy\":$REBUILD,\"severity\":\"blocker\",\"subject\":\"arm64\"}"
[ "$(sed -n 1p "$T/arm.out")" = 'a.dylib: 1 blockers, 0 speculative, 1 notes' ] && ok "arch_arm64_only: summary line 1" \
  || bad "arch_arm64_only: summary line 1" "$(cat "$T/arm.out")"
grep -qxF "$(printf 'blocker\ta.dylib\tarch\tarm64\trebuild: rebuild for x86_64')" "$T/arm.out" && ok "arch_arm64_only: summary row" \
  || bad "arch_arm64_only: summary row" "$(cat "$T/arm.out")"
grep -qF '"result":"blockers"' "$T/arm.json" && ok "arch_arm64_only: result blockers" || bad "arch_arm64_only: result" "$(cat "$T/arm.json")"

# ---- fat_ok ----
cp "$T/build/fat.dylib" "$T/run/fat.dylib"
verdict fat fat.dylib
exits fat "fat_ok: exit 0" 0
lacks fat "fat_ok: no arch finding" '"check":"arch"'
has fat "fat_ok: arm64 slice out of scope" \
  '{"address":"fat.dylib","alternatives":[],"check":"out-of-scope","evidence":{"slice:arm64":"1"},"lowered":false,"remedy":null,"severity":"note","subject":"members of kinds no check covers"}'
has fat "fat_ok: objc at the member's address" "$(objc fat.dylib)"

# ---- arch_unreadable_slice: an x86_64 slice the walk could not read is not examined, not an arch blocker ----
verdict fatlim --limits 8,2,4294967296,68719476736,1000 fat.dylib
exits fatlim "arch_unreadable_slice: exit 1" 1
lacks fatlim "arch_unreadable_slice: no arch finding" '"check":"arch"'
has fatlim "arch_unreadable_slice: not examined at the slice" \
  "{\"address\":\"fat.dylib!x86_64\",\"alternatives\":[],\"check\":\"examined\",\"evidence\":{\"kind\":\"slice\",\"problem\":\"too many members in the input\"},\"lowered\":false,\"remedy\":$NONE_KNOWN,\"severity\":\"blocker\",\"subject\":\"too many members in the input\"}"

# ---- x86_64h_slices ----
cp "$T/build/fath.dylib" "$T/run/fath.dylib"
verdict fath fath.dylib
exits fath "x86_64h_slices: exit 1, for the x86_64h slice's floor" 1
lacks fath "x86_64h_slices: no arch finding" '"check":"arch"'
lacks fath "x86_64h_slices: no finding at !x86_64 but the objc note and the floor note" \
  '"address":"fath\.dylib!x86_64","alternatives":\[\],"check":"([^ow]|weak-defs.*"severity":"(blocker|speculative))'
has fath "x86_64h_slices: the objc note at each slice's address, !x86_64" "$(objc 'fath.dylib!x86_64')"
has fath "x86_64h_slices: the objc note at each slice's address, !x86_64h" "$(objc 'fath.dylib!x86_64h')"
has fath "x86_64h_slices: the x86_64h slice judged at its own address (built at 11.0)" \
  '{"address":"fath.dylib!x86_64h","alternatives":[],"check":"floor","evidence":{"load_command":"LC_BUILD_VERSION","minos":"11.0"},"lowered":false,"remedy":{"kind":"retarget","lines":["target 10.9"],"provider":null,"speculative":false,"text":"retarget the image to 10.9","tool":null},"severity":"blocker","subject":"11.0"}'
lacks fath "x86_64h_slices: neither slice out of scope" '"check":"out-of-scope"'
"$DRV" "$T/run/fath.dylib" >"$T/inv.out" 2>"$T/inv.err"; rc=$?
want=$(printf 'fath.dylib\tfat\t0\tm0\t3\tm0h\t8\t6')
[ "$rc" = 0 ] && grep -qxF "$want" "$T/inv.out" && ok "x86_64h_slices: x86_64 staged as m0, x86_64h as m0h" \
  || bad "x86_64h_slices: staging" "exit $rc, $(cat "$T/inv.out" "$T/inv.err")"
# Staged files are named for the member's index, never its path: only images and resources are staged, each
# mapped back to its address.
mkdir -p "$T/run/both/sub"
cp "$T/build/fath.dylib" "$T/run/both/sub/fath.dylib"
cp "$T/build/x86.dylib" "$T/run/both/lib.dylib"
ln -s sub/fath.dylib "$T/run/both/alias.dylib"
"$DRV" "$T/run/both" >"$T/inv.out" 2>"$T/inv.err"; rc=$?
want=$(printf 'map\tm2\tboth/lib.dylib\nmap\tm4\tboth/sub/fath.dylib!x86_64\nmap\tm4h\tboth/sub/fath.dylib!x86_64h')
[ "$rc" = 0 ] && [ "$(grep '^map' "$T/inv.out")" = "$want" ] && ok "staging: images by index, mapped to their addresses" \
  || bad "staging: the map" "exit $rc, $(cat "$T/inv.out" "$T/inv.err")"
rm -rf "$T/run/both"
cp "$T/build/h.dylib" "$T/run/h.dylib"
verdict thinh h.dylib
lacks thinh "x86_64h_slices: a thin x86_64h dylib has no arch finding" '"check":"arch"'
has thinh "x86_64h_slices: a thin x86_64h dylib is judged at its own address" "$(objc h.dylib)"
"$DRV" "$T/run/fat.dylib" >"$T/inv.out" 2>&1
want=$(printf 'fat.dylib\tfat\t0\tm0\t3\t-\t-\t6')
grep -qxF "$want" "$T/inv.out" && ok "x86_64h_slices: no m0h without an x86_64h slice" || bad "fat_ok staging" "$(cat "$T/inv.out")"

# ---- link_elsewhere_note ----
mkdir -p "$T/run/in/docs"
ln -s ../../outside "$T/run/in/docs/l"
verdict link in
exits link "link_elsewhere_note: exit 0" 0
has link "link_elsewhere_note: a note at in/docs/l" \
  '{"address":"in/docs/l","alternatives":[],"check":"examined","evidence":{"kind":"link","problem":"link leaves the input"},"lowered":false,"remedy":null,"severity":"note","subject":"link leaves the input"}'
rm -rf "$T/run/in"

# ---- unexamined ----
cp "$FIX/truncated-inside.zip" "$T/run/"
verdict trunc truncated-inside.zip
exits trunc "unexamined: exit 1" 1
has trunc "unexamined: the truncated zip is a blocker" \
  "{\"address\":\"truncated-inside.zip!cut.zip\",\"alternatives\":[],\"check\":\"examined\",\"evidence\":{\"kind\":\"zip\",\"problem\":\"no end of central directory\"},\"lowered\":false,\"remedy\":$NONE_KNOWN,\"severity\":\"blocker\",\"subject\":\"no end of central directory\"}"

# ---- asar_unpacked_sibling ----
cp "$FIX/asar-unpacked-in.zip" "$FIX/asar-in.zip" "$T/run/"
verdict sib asar-unpacked-in.zip
exits sib "asar_unpacked_sibling: exit 1, as an app.asar is an Electron app" 1
matches_n=$(findings sib | grep -c '"severity":"blocker"')
[ "$matches_n" = 1 ] && findings sib | grep -q '^{"address":"asar-unpacked-in.zip","alternatives":\[\],"check":"electron",.*"severity":"blocker","subject":"Electron app"}$' \
  && ok "asar_unpacked_sibling: its one blocker is the Electron app, at the zip" || bad "asar_unpacked_sibling: blockers" "$(findings sib | grep blocker)"
has sib "asar_unpacked_sibling: a note, judged at the sibling" \
  '{"address":"asar-unpacked-in.zip!app.asar!native.node","alternatives":[],"check":"examined","evidence":{"kind":"opaque","problem":"unpacked file not reachable","sibling":"asar-unpacked-in.zip!app.asar.unpacked/native.node"},"lowered":false,"remedy":null,"severity":"note","subject":"unpacked file not reachable"}'
has sib "asar_unpacked_sibling: text members counted" \
  '{"address":"asar-unpacked-in.zip","alternatives":[],"check":"out-of-scope","evidence":{"node":"1","txt":"3"},"lowered":false,"remedy":null,"severity":"note","subject":"members of kinds no check covers"}'
verdict nosib asar-in.zip
exits nosib "asar_unpacked_sibling: without the sibling, exit 1" 1
has nosib "asar_unpacked_sibling: without the sibling, a .node is a blocker" \
  "{\"address\":\"asar-in.zip!app.asar!native.node\",\"alternatives\":[],\"check\":\"examined\",\"evidence\":{\"kind\":\"opaque\",\"problem\":\"unpacked file not reachable\"},\"lowered\":false,\"remedy\":$NONE_KNOWN,\"severity\":\"blocker\",\"subject\":\"unpacked file not reachable\"}"

# ---- out_of_scope_counts ----
cp "$FIX/out-of-scope.zip" "$T/run/"
verdict oos out-of-scope.zip
exits oos "out_of_scope_counts: exit 0" 0
count oos "out_of_scope_counts: the note and recaulk" 2
has oos "out_of_scope_counts: counted by extension" \
  '{"address":"out-of-scope.zip","alternatives":[],"check":"out-of-scope","evidence":{"class":"1","js":"1","png":"1"},"lowered":false,"remedy":null,"severity":"note","subject":"members of kinds no check covers"}'

# ---- duplicate_member_findings ----
cp "$FIX/dup-dylib.zip" "$T/run/"
verdict dup dup-dylib.zip
exits dup "duplicate_member_findings: exit 1" 1
has dup "duplicate_member_findings: the first member is judged" "$(objc dup-dylib.zip!a.dylib)"
has dup "duplicate_member_findings: the second" \
  "{\"address\":\"dup-dylib.zip!a.dylib\",\"alternatives\":[],\"check\":\"examined\",\"evidence\":{\"kind\":\"opaque\",\"problem\":\"duplicate name\"},\"lowered\":false,\"remedy\":$NONE_KNOWN,\"severity\":\"blocker\",\"subject\":\"duplicate name\"}"
has dup "duplicate_member_findings: the third, its subject #2" \
  "{\"address\":\"dup-dylib.zip!a.dylib\",\"alternatives\":[],\"check\":\"examined\",\"evidence\":{\"kind\":\"opaque\",\"problem\":\"duplicate name\"},\"lowered\":false,\"remedy\":$NONE_KNOWN,\"severity\":\"blocker\",\"subject\":\"duplicate name #2\"}"
keys=$(findings dup | sed 's/^{"address":\("[^"]*"\).*"check":\("[^"]*"\).*"subject":\(".*"\)}$/\1 \2 \3/' | sort | uniq -d)
[ -s "$T/dup.json" ] && [ -z "$keys" ] && ok "duplicate_member_findings: keys unique" || bad "duplicate_member_findings: keys" "$keys"

# ---- same_name_inputs: two INPUTs named alike are told apart, each counting its own findings ----
mkdir -p "$T/run/a" "$T/run/b"
cp "$FIX/truncated-inside.zip" "$T/run/a/s.zip"
cp "$FIX/out-of-scope.zip" "$T/run/b/s.zip"
verdict same a/s.zip b/s.zip
exits same "same_name_inputs: exit 1" 1
[ "$(sed -n 1,2p "$T/same.out")" = "$(printf '#1:s.zip: 1 blockers, 0 speculative, 2 notes\n#2:s.zip: ready to try')" ] \
  && ok "same_name_inputs: a summary line each, by position" || bad "same_name_inputs: summary" "$(cat "$T/same.out")"
has same "same_name_inputs: the first's blocker at its own address" \
  "{\"address\":\"#1:s.zip!cut.zip\",\"alternatives\":[],\"check\":\"examined\",\"evidence\":{\"kind\":\"zip\",\"problem\":\"no end of central directory\"},\"lowered\":false,\"remedy\":$NONE_KNOWN,\"severity\":\"blocker\",\"subject\":\"no end of central directory\"}"
has same "same_name_inputs: the second's note at its own address" \
  '{"address":"#2:s.zip","alternatives":[],"check":"out-of-scope","evidence":{"class":"1","js":"1","png":"1"},"lowered":false,"remedy":null,"severity":"note","subject":"members of kinds no check covers"}'
grep -qF '"inputs":[{"address":"#1:s.zip","kind":"zip","sha256":' "$T/same.json" && grep -qF '{"address":"#2:s.zip","kind":"zip"' "$T/same.json" \
  && ok "same_name_inputs: inputs addressed alike" || bad "same_name_inputs: inputs" "$(cat "$T/same.json")"
verdict diff a/s.zip "$FIX/out-of-scope.zip"
[ "$(sed -n 1,2p "$T/diff.out")" = "$(printf 's.zip: 1 blockers, 0 speculative, 2 notes\nout-of-scope.zip: ready to try')" ] \
  && ok "same_name_inputs: distinct names keep their names" || bad "same_name_inputs: distinct" "$(cat "$T/diff.out")"
rm -rf "$T/run/a" "$T/run/b"

# ---- name_shape: a path past a Mac's PATH_MAX under a long TMPDIR, and a directory and file differing in case ----
LONG=$T/l
while [ ${#LONG} -lt 880 ]; do LONG=$LONG/llllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllll; done
mkdir -p "$LONG" "$T/s"
cp "$FIX/deep-path.zip" "$FIX/case-clash.zip" "$T/run/"
for name in deep-path case-clash; do
  (cd "$T/run" && TMPDIR=$LONG "$V" $TABLES --report "$T/$name.long.json" "$name.zip") >"$T/$name.long.out" 2>"$T/$name.long.err"
  lrc=$?
  verdict "$name" "$name.zip"
  exits "$name" "name_shape: $name.zip is ready to try" 0
  [ "$lrc" = 0 ] && cmp -s "$T/$name.json" "$T/$name.long.json" && ok "name_shape: $name.zip, the same report under a ${#LONG}-byte TMPDIR" \
    || bad "name_shape: $name.zip under a long TMPDIR" "exit $lrc, $(cat "$T/$name.long.out" "$T/$name.long.err")"
done
has deep-path "name_shape: the deep dylib judged" "$(objc "deep-path.zip!$(awk 'BEGIN { for (i = 0; i < 15; i++) { for (j = 0; j < 60; j++) printf "d"; printf "/" } }')x.dylib")"
has case-clash "name_shape: the dylib beside D.DYLIB/ judged" "$(objc case-clash.zip!d.dylib)"
[ -z "$(ls -A "$LONG")" ] && ok "name_shape: no stage left in the long TMPDIR" || bad "name_shape: stage left" "$(ls -A "$LONG")"

# ---- report_independent_of_location ----
mkdir -p "$T/a/in/docs" "$T/deeper/x/y/in/docs" "$T/elsewhere"
for d in "$T/a/in" "$T/deeper/x/y/in"; do
  cp "$T/build/x86.dylib" "$d/lib.dylib"
  cp "$T/build/arm.dylib" "$d/a.dylib"
  cp "$T/build/fath.dylib" "$d/fath.dylib"
  cp "$FIX/asar-in.zip" "$FIX/out-of-scope.zip" "$FIX/deep-path.zip" "$FIX/case-clash.zip" "$d/"
  ln -s ../../outside "$d/docs/l"
  ln -s lib.dylib "$d/alias.dylib"
  cp "$T/build/app" "$d/app"
  cp "$T/build/wp" "$T/build/libw.dylib" "$d/"
  mkdir -p "$d/X.app/Contents/Resources/Base.lproj" "$d/E.app/Contents/Resources"
  printf '<plist><dict><key>LSMinimumSystemVersion</key><string>10.10</string></dict></plist>' >"$d/X.app/Contents/Info.plist"
  cp "$ROOT/tests/resources/fixtures/nib/values.nib" "$d/X.app/Contents/Resources/Base.lproj/M.nib"
  printf 'BOMStore' >"$d/X.app/Contents/Resources/Assets.car"
  cp "$FIX/electron-asar-4.3.4.asar" "$d/E.app/Contents/Resources/app.asar"
done
RES="--references $ROOT/reference/objc --resource-references $ROOT/reference/resources"
(cd "$T/elsewhere" && TMPDIR=$T/s "$V" $TABLES $RES --report "$T/loc1.json" "$T/a/in") >"$T/loc1.out" 2>"$T/loc1.err"; rc1=$?
(cd / && TMPDIR=$LONG "$V" $TABLES $RES --report "$T/loc2.json" "$T/deeper/x/y/in/") >"$T/loc2.out" 2>"$T/loc2.err"; rc2=$?
[ "$rc1" = 1 ] && [ "$rc2" = 1 ] && cmp -s "$T/loc1.json" "$T/loc2.json" && cmp -s "$T/loc1.out" "$T/loc2.out" \
  && ok "report_independent_of_location: identical report and summary" \
  || bad "report_independent_of_location" "exit $rc1/$rc2, $(cat "$T/loc1.err" "$T/loc2.err"); $(cmp "$T/loc1.json" "$T/loc2.json")"
if [ ! -s "$T/loc1.json" ] || [ ! -s "$T/loc1.out" ]; then bad "report_independent_of_location: no host path" "no report"
elif grep -qF "$T" "$T/loc1.json" "$T/loc2.json" "$T/loc1.out" "$T/loc2.out"; then bad "report_independent_of_location: no host path" "$(grep -F "$T" "$T/loc1.json" | head -c 300)"
else ok "report_independent_of_location: no host path, no TMPDIR"; fi
grep -qF '{"address":"in/app","alternatives":[],"check":"loads","evidence":{"kind":"load","status":"missing","via":"loader_path"}' "$T/loc1.json" \
  && ! grep -qE '"check":"loads"[^}]*"subject":"@rpath/lib.dylib"' "$T/loc1.json" \
  && ok "report_independent_of_location: the loads check ran, @rpath found, @loader_path missing" \
  || bad "report_independent_of_location: loads" "$(cat "$T/loc1.json")"
grep -qF '{"address":"in/wp","alternatives":[],"check":"weak-defs","evidence":{"libraries":["in/libw.dylib"],"symbols":["__Znwm"]}' "$T/loc1.json" \
  && grep -qF '"lines":["weak-def announce-colliding libw.dylib"]' "$T/loc1.json" \
  && ok "report_independent_of_location: the weak-defs check ran, its line relative to the input" \
  || bad "report_independent_of_location: weak-defs" "$(cat "$T/loc1.json")"
for want in '"address":"in/X.app/Contents/Info.plist","alternatives":[],"check":"info-plist"' \
    '"address":"in/X.app/Contents/Resources/Base.lproj/M.nib","alternatives":[],"check":"nibs"' \
    '"address":"in/X.app/Contents/Resources/Assets.car","alternatives":[],"check":"assets-car"' \
    '"address":"in/E.app","alternatives":[],"check":"electron"'; do
  grep -qF "$want" "$T/loc1.json" && ok "report_independent_of_location: $(echo "$want" | sed 's/.*"check":"//; s/"$//') ran" \
    || bad "report_independent_of_location: members" "no $want"
done
[ "$rc1" = 1 ] && [ -z "$(ls -A "$T/s")" ] && [ -z "$(ls -A "$LONG")" ] && ok "report_independent_of_location: both TMPDIRs (${#LONG} and ${#T}+2 bytes) empty afterwards" \
  || bad "report_independent_of_location: stage left behind" "$(ls -AR "$T/s" "$LONG")"

# ---- report_independent_of_location, at --depth full: drydock-objc runs on each image, its reports read back ----
FULL="--depth full $RES"
(cd "$T/elsewhere" && TMPDIR=$T/s "$V" $TABLES $FULL --report "$T/locf1.json" "$T/a/in") >"$T/locf1.out" 2>"$T/locf1.err"; rc1=$?
(cd / && TMPDIR=$LONG "$V" $TABLES $FULL --report "$T/locf2.json" "$T/deeper/x/y/in/") >"$T/locf2.out" 2>"$T/locf2.err"; rc2=$?
[ "$rc1" = 1 ] && [ "$rc2" = 1 ] && cmp -s "$T/locf1.json" "$T/locf2.json" && cmp -s "$T/locf1.out" "$T/locf2.out" \
  && ok "report_independent_of_location: full depth, identical report and summary" \
  || bad "report_independent_of_location: full depth" "exit $rc1/$rc2, $(cat "$T/locf1.err" "$T/locf2.err"); $(cmp "$T/locf1.json" "$T/locf2.json")"
if [ ! -s "$T/locf1.json" ]; then bad "report_independent_of_location: full depth, no host path" "no report"
elif grep -qF "$T" "$T/locf1.json" "$T/locf2.json" "$T/locf1.out" "$T/locf2.out"; then
  bad "report_independent_of_location: full depth, no host path" "$(grep -F "$T" "$T/locf1.json" | head -c 300)"
else ok "report_independent_of_location: full depth, no host path, no TMPDIR"; fi
grep -qF '"check":"objc","evidence"' "$T/locf1.json" && ! grep -qF 'not checked at light depth' "$T/locf1.json" \
  && ok "report_independent_of_location: full depth, the objc check ran" || bad "report_independent_of_location: objc" "$(cat "$T/locf1.json")"
[ -z "$(ls -A "$T/s")" ] && [ -z "$(ls -A "$LONG")" ] && ok "report_independent_of_location: full depth, both TMPDIRs empty afterwards" \
  || bad "report_independent_of_location: full depth, stage left behind" "$(ls -AR "$T/s" "$LONG")"

# ---- deterministic ----
mkdir "$T/det"
(cd "$T/elsewhere" && TMPDIR=$T/det "$V" $TABLES $RES --report "$T/det.json" "$T/a/in") >/dev/null 2>&1; drc=$?
[ "$drc" = 1 ] && ok "deterministic: exit 1" || bad "deterministic: exit" "$drc"
[ -z "$(ls -A "$T/det")" ] && ok "deterministic: no stage left behind" || bad "deterministic: stage left" "$(ls -A "$T/det")"
cmp -s "$T/loc1.json" "$T/det.json" && ok "deterministic: two runs, identical bytes" || bad "deterministic" "$(cmp "$T/loc1.json" "$T/det.json")"
[ "$(tail -c 1 "$T/det.json" | od -An -tx1 | tr -d ' ')" = 7d ] && ok "deterministic: ends at '}', no newline" \
  || bad "deterministic: last byte" "$(tail -c 1 "$T/det.json" | od -An -tx1)"

[ -z "$(ls -A "$T/stage")" ] && ok "every run removed its stage" || bad "stage left behind" "$(ls -A "$T/stage")"

echo "verdict_core_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_core_test.sh'
