#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode inputs on the committed Xcode fixtures, each laid out as its skeleton
# spec: drydock-xcode inputs --project ABS.xcodeproj --target NAME... --output FILE.json writes what shipyard's
#   mavericks-xcode-inputs (xcode-project-inputs.m) wrote, byte for byte: where a fixture's exit.inputs is 0, FILE
#   equals golden.inputs.json; where it is not, drydock-xcode exits 1 (2 where inputs saw a usage error) and writes
#   no file. Refusal is the union of both real tools, so where mulle-xcode-to-cmake failed (exit.export) and inputs
#   did not, drydock-xcode refuses too; those fixtures, and the XML one, are named below as deliberate differences
#   from golden.inputs.json. A refusal names the object, path or target at fault. Usage errors exit 2.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
LC_ALL=C; export LC_ALL
HERE=$(cd "$(dirname "$0")" && pwd)
FX=$HERE/fixtures
. "$HERE/lib/skeleton.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-inputs.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

# Deliberate differences from golden.inputs.json: inputs accepted these, drydock-xcode refuses them, saying WHY.
differs() {  # NAME: the reason drydock-xcode gives, or nothing for a fixture it treats as the golden says
  case $1 in
    (mulle-group-lists-missing-child) echo 'DEADBEEFDEADBEEFDEADBEEF' ;;   # mulle aborts on a missing group child
    (mulle-header-attributes-not-a-list) echo 'ATTRIBUTES' ;;              # mulle aborts on ATTRIBUTES = Public
    (mulle-object-kind-without-xcode-prefix) echo 'MyCustomThing' ;;       # mulle aborts on an unknown isa
    (mulle-xml-plist-project) echo 'not an ASCII plist: XML' ;;            # drydock reads ASCII plists only
  esac
}

# run NAME: lays out fixture NAME in $T/w/NAME and runs inputs on it with its targets; rc, $T/w/NAME.json, .err
run() {
  _d=$FX/$1 _w=$T/w/$1
  rm -rf "$_w" "$_w.json" "$_w.json.tmp"
  lay_skeleton "$_d" "$_w" || { flunk "$1: could not lay out its skeleton"; rc=99; return; }
  set --
  while IFS= read -r _t || [ -n "$_t" ]; do set -- "$@" --target "$_t"; done <"$_d/targets.txt"
  rc=0
  "$X" inputs --project "$_w/project.xcodeproj" "$@" --output "$_w.json" >"$_w.out" 2>"$_w.err" || rc=$?
}

# Goldens: every fixture.
n=0 same=0 refused=0 named=0
for d in "$FX"/*/; do
  name=$(basename "$d")
  n=$((n + 1))
  run "$name"
  w=$T/w/$name
  [ "$rc" != 99 ] || continue
  if [ -s "$w.out" ] || [ -e "$w.json.tmp" ]; then flunk "$name: printed to stdout or left $name.json.tmp"; continue; fi
  why=$(differs "$name")
  want=$(cat "$d/exit.inputs")
  if [ -n "$why" ]; then
    if [ "$want" != 0 ]; then flunk "$name: named as a difference, but inputs refused it too (exit $want)"
    elif [ "$rc" = 1 ] && [ ! -e "$w.json" ]; then
      case $(cat "$w.err") in
        (*"$why"*) named=$((named + 1)) ;;
        (*) flunk "$name: refused, but not naming $why: $(cat "$w.err")" ;;
      esac
    else flunk "$name: exit $rc, not 1 with no file, as the deliberate difference ($why) wants"; fi
  elif [ "$want" = 0 ]; then
    if [ "$rc" = 0 ] && cmp -s "$w.json" "$d/golden.inputs.json"; then same=$((same + 1))
    else
      flunk "$name: exit $rc, and the file differs from golden.inputs.json: $(cat "$w.err")"
      [ -f "$w.json" ] && diff "$d/golden.inputs.json" "$w.json" | sed -n 1,6p
    fi
  else
    [ "$want" = 2 ] && wrc=2 || wrc=1
    if [ "$rc" = "$wrc" ] && [ ! -e "$w.json" ] && [ -s "$w.err" ]; then refused=$((refused + 1))
    else flunk "$name: inputs exited $want; drydock-xcode exited $rc (want $wrc), file $(ls "$w.json" 2>/dev/null)"; fi
  fi
done
[ "$n" -ge 88 ] && [ $((same + refused + named)) = "$n" ] && [ "$named" = 4 ] \
  && pass "$same fixtures equal golden.inputs.json, $refused are refused as inputs refused them, $named are named differences, of $n" \
  || flunk "of $n fixtures, $same equal their golden, $refused are refused, $named are named differences (want 88 or more, 4)"

# The rule compare: sorts targets by is in the goldens: case-order (App, B, app) and sort-order (decomposed
# characters, ß, Ø past ~). A positive control: the golden with two targets swapped does not match.
d=$FX/case-order
sed -n 1p "$d/golden.inputs.json" >"$T/swapped"
sed -n '4,5p' "$d/golden.inputs.json" >>"$T/swapped"
sed -n '2,3p' "$d/golden.inputs.json" >>"$T/swapped"
sed -n '6,$p' "$d/golden.inputs.json" >>"$T/swapped"
run case-order
if cmp -s "$T/swapped" "$d/golden.inputs.json"; then flunk "the control did not change the golden"
elif cmp -s "$T/w/case-order.json" "$T/swapped"; then flunk "a golden with two targets swapped still matches"
elif cmp -s "$T/w/case-order.json" "$d/golden.inputs.json"; then pass "case-order: targets sort as compare: does, and a swap is seen"
else flunk "case-order does not match its golden"; fi

# Where drydock cannot show the order compare: gives, it refuses: sort-order with one target renamed, to a name
# canonically equal to another's (A and U+030A, as Å), or to one holding a character whose decomposition it does
# not know (U+0400, Cyrillic, which decomposes).
renamed() {  # WHAT NAME: sort-order with target Ab renamed NAME refuses, saying why
  _what=$1 _name=$2
  rm -rf "$T/w/renamed" "$T/w/renamed.json"
  lay_skeleton "$FX/sort-order" "$T/w/renamed" || { flunk "could not lay out sort-order"; return; }
  sed "s/name = \"Ab\";/name = \"$_name\";/" "$FX/sort-order/project.xcodeproj/project.pbxproj" \
    >"$T/w/renamed/project.xcodeproj/project.pbxproj"
  set --
  while IFS= read -r _t || [ -n "$_t" ]; do
    [ "$_t" = Ab ] && _t=$_name
    set -- "$@" --target "$_t"
  done <"$FX/sort-order/targets.txt"
  rc=0; "$X" inputs --project "$T/w/renamed/project.xcodeproj" "$@" --output "$T/w/renamed.json" 2>"$T/err" || rc=$?
  case $(cat "$T/err") in
    (*"cannot order target"*) ok=1 ;;
    (*) ok=0 ;;
  esac
  [ "$rc" = 1 ] && [ "$ok" = 1 ] && [ ! -e "$T/w/renamed.json" ] && pass "sort refusal, $_what: $(cat "$T/err")" \
    || flunk "sort refusal, $_what: exit $rc, $(cat "$T/err")"
}
renamed "canonically equal names" "$(printf 'A\314\212')"
renamed "a character drydock does not decompose" "$(printf '\320\200')"
# The control: the rename itself, to a name it can order, is accepted.
renamed_ok=$(printf 'Ab2')
rm -rf "$T/w/renamed"
lay_skeleton "$FX/sort-order" "$T/w/renamed" || flunk "could not lay out sort-order"
sed "s/name = \"Ab\";/name = \"$renamed_ok\";/" "$FX/sort-order/project.xcodeproj/project.pbxproj" \
  >"$T/w/renamed/project.xcodeproj/project.pbxproj"
set --
while IFS= read -r t || [ -n "$t" ]; do [ "$t" = Ab ] && t=$renamed_ok; set -- "$@" --target "$t"; done <"$FX/sort-order/targets.txt"
rc=0; "$X" inputs --project "$T/w/renamed/project.xcodeproj" "$@" --output "$T/w/renamed.json" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] && pass "the control: sort-order with Ab renamed Ab2 is written" || flunk "the control: exit $rc, $(cat "$T/err")"

# Refusals, each by a fixture: exit 1, no file, stderr naming the object or path at fault. Each says whether
# xcode-project-inputs.m refused it too (its exit.inputs).
refusal() {  # CASE FIXTURE WORD...: every WORD is in stderr
  _c=$1 _f=$2; shift 2
  run "$_f"
  _m=$(cat "$FX/$_f/exit.inputs")
  [ "$_m" = 0 ] && _m="inputs accepts it" || _m="inputs refuses it too (exit $_m)"
  if [ "$rc" != 1 ] || [ -e "$T/w/$_f.json" ]; then flunk "refusal $_c ($_f): exit $rc, file $(ls "$T/w/$_f.json" 2>/dev/null)"; return; fi
  for _word in "$@"; do
    case $(cat "$T/w/$_f.err") in
      (*"$_word"*) ;;
      (*) flunk "refusal $_c ($_f): stderr does not name $_word: $(cat "$T/w/$_f.err")"; return ;;
    esac
  done
  pass "refusal $_c ($_f; $_m): $(cat "$T/w/$_f.err")"
}
refusal outside mulle-group-paths-with-dots ../../far 'leaves the project directory'
refusal absolute mulle-absolute-paths A1B2C3D40028000000000003 '<absolute>'
refusal unknown-isa mulle-object-kind-without-xcode-prefix A1B2C3D40045000000000008 MyCustomThing
refusal unknown-phase mulle-unknown-build-phase-kind PBXFutureThingBuildPhase
refusal aggregate-target mulle-aggregate-target Everything PBXAggregateTarget
refusal missing-target mulle-target-not-in-project Bar
refusal missing-file refuse-missing-file E1E1E1E10000000000000002 gone.c
refusal dangling-ref mulle-build-file-pointing-nowhere DEADBEEFDEADBEEFDEADBEEF
refusal dangling-group-child mulle-group-lists-missing-child DEADBEEFDEADBEEFDEADBEEF
refusal group-cycle refuse-group-cycle E1E1E1E1000000000000006 cycle
refusal two-groups mulle-file-in-two-groups A1B2C3D4002E000000000002 'two groups'
refusal attributes-not-a-list mulle-header-attributes-not-a-list A1B2C3D40049000000000003 ATTRIBUTES

# A refusal leaves an existing FILE as it was.
rm -rf "$T/w/keep"
lay_skeleton "$FX/refuse-missing-file" "$T/w/keep" || flunk "could not lay out refuse-missing-file"
printf 'old\n' >"$T/w/keep.json"
rc=0; "$X" inputs --project "$T/w/keep/project.xcodeproj" --target Lib --output "$T/w/keep.json" 2>/dev/null || rc=$?
[ "$rc" = 1 ] && [ "$(cat "$T/w/keep.json")" = old ] && [ ! -e "$T/w/keep.json.tmp" ] \
  && pass "a refusal leaves an existing output file as it was" || flunk "a refusal: exit $rc, the old file now $(cat "$T/w/keep.json")"

# A file that cannot be written is a failure, exit 1.
rm -rf "$T/w/ok"
lay_skeleton "$FX/mulle-lone-target" "$T/w/ok" || flunk "could not lay out mulle-lone-target"
rc=0; "$X" inputs --project "$T/w/ok/project.xcodeproj" --target Lib --output "$T/w/no/such/dir/x.json" 2>"$T/err" || rc=$?
[ "$rc" = 1 ] && [ -s "$T/err" ] && pass "an unwritable output exits 1, saying so" || flunk "an unwritable output: exit $rc, $(cat "$T/err")"

# Usage: exit 2 and no file, as the .m's usage.
usage() {  # WHAT ARG...
  _what=$1; shift
  rm -f "$T/u.json"
  rc=0; "$X" inputs "$@" >"$T/out" 2>"$T/err" || rc=$?
  case $(sed -n 1p "$T/err") in
    ('usage: drydock-xcode inputs --project ABS.xcodeproj --target NAME [--target NAME...] --output FILE.json') ok=1 ;;
    (*) ok=0 ;;
  esac
  [ "$rc" = 2 ] && [ "$ok" = 1 ] && [ ! -s "$T/out" ] && [ ! -e "$T/u.json" ] && pass "usage: $_what exits 2" \
    || flunk "usage: $_what: exit $rc, $(cat "$T/err")"
}
P=$T/w/ok/project.xcodeproj
usage "no --output" --project "$P" --target Lib
usage "an unknown flag" --project "$P" --target Lib --output "$T/u.json" --frob x
usage "no --target" --project "$P" --output "$T/u.json"
usage "no --project" --target Lib --output "$T/u.json"
usage "a relative --project" --project w/ok/project.xcodeproj --target Lib --output "$T/u.json"
usage "a flag without its value" --project "$P" --target Lib --output
usage "no arguments"

# Timing (soft): iTerm2 3.2.9's 1 MB project, printed rather than failed.
run iterm2-3.2.9
set --
while IFS= read -r t || [ -n "$t" ]; do set -- "$@" --target "$t"; done <"$FX/iterm2-3.2.9/targets.txt"
t0=$(date +%s)
"$X" inputs --project "$T/w/iterm2-3.2.9/project.xcodeproj" "$@" --output "$T/w/time.json" 2>/dev/null
t1=$(date +%s)
echo "NOTE iterm2-3.2.9 took about $((t1 - t0)) s, laid out (want under 2)"

# The man page.
MAN=$(cd "$HERE/../.." && pwd)/man/drydock-xcode.1
sed 's/\\-/-/g' "$MAN" >"$T/man"
for want in 'drydock-xcode inputs' '--project' '--output' 'mavericks-xcode-inputs' 'not-compiled'; do
  case $(cat "$T/man") in
    (*"$want"*) pass "the man page says $want" ;;
    (*) flunk "the man page does not say $want" ;;
  esac
done

echo "inputs_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: inputs_test.sh'
