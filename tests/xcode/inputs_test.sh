#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode inputs on the committed Xcode fixtures, each laid out as its skeleton,
#   and on group chains generated here; with DRYDOCK_XCODE_GMALLOC=1 under macOS guard malloc, SKIP (77) without it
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
. "$HERE/lib/chain.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-inputs.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
. "$HERE/lib/gmalloc.sh"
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
    (refuse-group-cycle-above-source-root) echo 'its own ancestor' ;;      # a cycle drydock never walks
    (refuse-two-group-cycle-above-source-root) echo 'its own ancestor' ;;
  esac
}

# run NAME: lays out fixture NAME in $T/w/NAME and runs inputs on it with its targets, 20 s at most; rc, $T/w/NAME.json, .err
run() {
  _d=$FX/$1 _w=$T/w/$1
  rm -rf "$_w" "$_w.json" "$_w.json.tmp"
  lay_skeleton "$_d" "$_w" || { flunk "$1: could not lay out its skeleton"; rc=99; return; }
  set --
  while IFS= read -r _t || [ -n "$_t" ]; do set -- "$@" --target "$_t"; done <"$_d/targets.txt"
  rc=0
  limit 20 "$X" inputs --project "$_w/project.xcodeproj" "$@" --output "$_w.json" >"$_w.out" 2>"$_w.err" || rc=$?
}

# Goldens: every fixture.
n=0 same=0 refused=0 named=0
for d in "$FX"/*/; do
  name=$(basename "$d")
  case $name in settings-*) continue ;; esac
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
[ "$n" -ge 88 ] && [ $((same + refused + named)) = "$n" ] && [ "$named" = 6 ] \
  && pass "$same fixtures equal golden.inputs.json, $refused are refused as inputs refused them, $named are named differences, of $n" \
  || flunk "of $n fixtures, $same equal their golden, $refused are refused, $named are named differences (want 88 or more, 6)"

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
# Groups above a SOURCE_ROOT group, which resolving stops at but spelling climbs past: one its own child, and two
# each the other's. A walk without a bound loops forever on both.
refusal cycle-above-source-root refuse-group-cycle-above-source-root E1E1E1E10000000000000062 'its own ancestor'
refusal two-group-cycle-above-source-root refuse-two-group-cycle-above-source-root E1E1E1E10000000000000063 \
  'its own ancestor'

# Group chains generated here, each under a time limit (142 is the limit, 139 a crash): 120000 groups without
# paths, deeper than a recursive walk's stack, resolve; 120000 groups each with a path, and 3000 each with a
# 50-character one, are refused at the group whose path first outgrows PATH_MAX, before memory grows with depth
# times length.
TPL=$FX/refuse-group-cycle-above-source-root/project.xcodeproj/project.pbxproj
P50=pppppppppppppppppppppppppppppppppppppppppppppppppp
chain() {  # NAME DEPTH PATH: rc, $T/w/NAME.json, .err
  rm -rf "$T/w/$1" "$T/w/$1.json"
  chain_project "$TPL" "$2" "$3" "$T/w/$1" && : >"$T/w/$1/a.c" || { flunk "$1: could not write its project"; rc=99; return; }
  rc=0
  limit 60 "$X" inputs --project "$T/w/$1/project.xcodeproj" --target Lib --output "$T/w/$1.json" >/dev/null \
    2>"$T/w/$1.err" || rc=$?
}
if [ "${DRYDOCK_XCODE_GMALLOC:-}" = 1 ]; then
  echo "NOTE the 120000-group chains are left out under guard malloc, a page an allocation"
else
  chain deep 120000 ''
  if [ "$rc" = 0 ] && grep -q '"path":"a.c"' "$T/w/deep.json"; then pass "a chain of 120000 groups without paths resolves"
  else flunk "a chain of 120000 groups without paths: exit $rc, $(cat "$T/w/deep.err")"; fi
  chain deep-paths 120000 g
  case $rc:$(cat "$T/w/deep-paths.err") in
    (1:*C0C0C0C0*"longer than"*) pass "a chain of 120000 groups with paths is refused: $(cat "$T/w/deep-paths.err")" ;;
    (*) flunk "a chain of 120000 groups with paths: exit $rc, $(cut -c1-200 "$T/w/deep-paths.err")" ;;
  esac
fi
chain long 3000 "$P50"
case $rc:$(cat "$T/w/long.err") in
  (1:*C0C0C0C0*"longer than"*) pass "a chain of 3000 groups with long paths is refused: $(cat "$T/w/long.err")" ;;
  (*) flunk "a chain of 3000 groups with long paths: exit $rc, $(cut -c1-200 "$T/w/long.err")" ;;
esac
[ ! -e "$T/w/deep-paths.json" ] && [ ! -e "$T/w/long.json" ] || flunk "a refused chain left a file"
case $(cat "$T/w/long.err") in
  (*stats:*) flunk "without DRYDOCK_XCODE_STATS, stats are printed: $(cat "$T/w/long.err")" ;;
  (*) pass "without DRYDOCK_XCODE_STATS, no stats are printed" ;;
esac

# What a walk costs, counted (DRYDOCK_XCODE_STATS=1 prints the bytes kept for paths and the group steps walked):
# 2000 groups under a 250-character path, each . or a/.., share their parent's path, keeping nothing of their own;
# x and .. in turn keep bytes in proportion to the groups, not to the groups times the path; 200 files under 1000
# groups walk steps in proportion to files plus groups, not to their product.
P250=$P50$P50$P50$P50$P50
counted() {  # NAME DEPTH PATHS FIRST FILES DIR: rc, kept, steps; the files made in $T/w/NAME/DIR
  rm -rf "$T/w/$1" "$T/w/$1.json"
  kept= steps=
  chain_project "$TPL" "$2" "$3" "$T/w/$1" "$4" "$5" && mkdir -p "$T/w/$1/$6" && : >"$T/w/$1/$6/a.c" \
    || { flunk "$1: could not write its project"; rc=99; return; }
  _j=1
  while [ "$_j" -lt "$5" ]; do : >"$T/w/$1/$6/f$_j.c" || { flunk "$1: could not write f$_j.c"; rc=99; return; }
    _j=$((_j + 1)); done
  stats_of "$1"
}
stats_of() {  # NAME: inputs run on $T/w/NAME with DRYDOCK_XCODE_STATS=1: rc, kept, steps
  rm -f "$T/w/$1.json"
  kept= steps= rc=0
  DRYDOCK_XCODE_STATS=1 limit 60 "$X" inputs --project "$T/w/$1/project.xcodeproj" --target Lib \
    --output "$T/w/$1.json" >/dev/null 2>"$T/w/$1.err" || rc=$?
  kept=$(sed -n 's/^drydock-xcode: stats: kept \([0-9][0-9]*\) bytes, walked [0-9][0-9]* group steps$/\1/p' "$T/w/$1.err")
  steps=$(sed -n 's/^drydock-xcode: stats: kept [0-9][0-9]* bytes, walked \([0-9][0-9]*\) group steps$/\1/p' "$T/w/$1.err")
  case $kept:$steps in
    ([0-9]*:[0-9]*) ;;
    (*) flunk "$1: no stats: $(cat "$T/w/$1.err")"; rc=98 ;;
  esac
}
for c in 'dots . 1024' 'up-a a/.. 1024' 'x-then-up ..:x 128000'; do
  set -- $c
  dir=$P250; [ "$2" = '..:x' ] && dir=$P250/x
  counted "$1" 2000 "$2" "$P250" 1 "$dir"
  if [ "$rc" = 0 ] && grep -q "\"path\":\"$dir/a.c\"" "$T/w/$1.json" && [ "$kept" -le "$3" ]; then
    pass "2000 groups each $2 under a 250-character path keep $kept bytes (at most $3)"
  else flunk "2000 groups each $2 under a 250-character path: exit $rc, $kept bytes kept (want at most $3), $(cut -c1-200 "$T/w/$1.err")"
  fi
done
counted wide 1000 '' '' 200 .
if [ "$rc" = 0 ] && grep -q '"path":"f199.c"' "$T/w/wide.json" && [ "$steps" -le $((4 * (1000 + 200))) ]; then
  pass "200 files under 1000 groups walk $steps group steps (at most 4 x (200 + 1000))"
else flunk "200 files under 1000 groups: exit $rc, $steps group steps (want at most $((4 * 1200))), $(cut -c1-200 "$T/w/wide.err")"
fi

# The spelling keeps nodes, not strings, for its groups: SOURCE_ROOT groups x, which resolving stops at but spelling
# climbs, keep bytes in proportion to their number (500 of them keep at most 2.5 times what 250 keep), and 1000
# branches of 12 groups y under a spine sized from the host's PATH_MAX (506 where it is 1024, 2042 where 4096), so
# x/.../a.c fits and every branch's file is too long on either host, keep fewer bytes than the project has.
spine() {  # NAME SPINE BRANCHES: comb_project laid out, its files made, stats_of run
  rm -rf "$T/w/$1"; kept=
  if comb_project "$TPL" "$2" "$3" 12 "$T/w/$1" && mkdir -p "$T/w/$1/x/y/y/y/y/y/y/y/y/y/y/y/y" \
    && : >"$T/w/$1/x/a.c"; then
    _j=1
    while [ "$_j" -le "$3" ]; do : >"$T/w/$1/x/y/y/y/y/y/y/y/y/y/y/y/y/f$_j.c" || break; _j=$((_j + 1)); done
    stats_of "$1"
  else flunk "$1: could not write its project"; rc=99
  fi
}
spine spine250 250 0; k250=$kept r250=$rc
spine spine500 500 0
if [ "$r250:$rc" = 0:0 ] && [ $((2 * kept)) -le $((5 * k250)) ]; then
  pass "500 SOURCE_ROOT groups keep $kept bytes, 250 keep $k250"
else flunk "SOURCE_ROOT groups: exits $r250 and $rc, 500 keep $kept bytes, 250 keep $k250 (want at most 2.5 times)"
fi
PM=$(getconf PATH_MAX /) && [ "$PM" -ge 256 ] 2>/dev/null || PM=1024
spine comb $(((PM - 12) / 2)) 1000
size=$(wc -c <"$T/w/comb/project.xcodeproj/project.pbxproj")
if [ "$rc" = 0 ] && grep -q '"path":"x/y/y/y/y/y/y/y/y/y/y/y/y/f1000.c"' "$T/w/comb.json" && [ "$kept" -le "$size" ]; then
  pass "1000 branches of too-long spellings under $(((PM - 12) / 2)) SOURCE_ROOT groups keep $kept bytes of a $size-byte project"
else flunk "1000 branches under $(((PM - 12) / 2)) SOURCE_ROOT groups: exit $rc, $kept bytes kept of a $size-byte project, $(cut -c1-200 "$T/w/comb.err")"
fi

# Output is capped at 256 MB, as the project is: a refusal past it names the target, with no file. Repeats are kept
# (mulle-phase-order-and-repeats), so a phase listed M times gives M copies of its K entries. DRYDOCK_XCODE_OUTPUT_CAP
# (test-only) lowers the cap: at the larger of the bytes the entries hold (DRYDOCK_XCODE_STATS) and the file's size the
# run is as uncapped, one byte under it is refused; a path of tabs, six bytes each in the JSON, passes the cap only
# in the writing. The 256 MB cap itself refuses 800 x 400 entries under a 900-byte directory before holding more.
capped_run() {  # NAME CAP: rc, $T/w/NAME.c.json, .c.err
  rm -f "$T/w/$1.c.json"
  rc=0
  DRYDOCK_XCODE_OUTPUT_CAP=$2 limit 60 "$X" inputs --project "$T/w/$1/project.xcodeproj" --target Lib \
    --output "$T/w/$1.c.json" >/dev/null 2>"$T/w/$1.c.err" || rc=$?
}
capped_case() {  # NAME M K DIR WORDS: the boundary, then a refusal one byte under it saying WORDS
  rm -rf "$T/w/$1"
  repeat_project "$T/w/$1" "$2" "$3" "$4" || { flunk "$1: could not write its project"; return; }
  stats_of "$1"
  hold=$(sed -n 's/^drydock-xcode: stats: entries hold \([0-9][0-9]*\) bytes$/\1/p' "$T/w/$1.err")
  case $rc:$hold in
    (0:[0-9]*) ;;
    (*) flunk "$1: uncapped, exit $rc, entries hold '$hold': $(cut -c1-200 "$T/w/$1.err")"; return ;;
  esac
  size=$(($(wc -c <"$T/w/$1.json"))) edge=$hold
  [ "$size" -gt "$edge" ] && edge=$size
  capped_run "$1" "$edge"
  if [ "$rc" = 0 ] && cmp -s "$T/w/$1.json" "$T/w/$1.c.json"; then
    pass "$1: capped at $edge bytes (entries $hold, file $size), the file is as uncapped"
  else flunk "$1: capped at $edge bytes: exit $rc, $(cut -c1-200 "$T/w/$1.c.err")"
  fi
  capped_run "$1" $((edge - 1))
  case $rc:$(cat "$T/w/$1.c.err") in
    (1:*"target Lib"*"$5"*) [ ! -e "$T/w/$1.c.json" ] && [ ! -e "$T/w/$1.c.json.tmp" ] \
      && pass "$1: capped at $((edge - 1)) bytes, refused: $(cat "$T/w/$1.c.err")" \
      || flunk "$1: capped at $((edge - 1)) bytes, refused but left a file" ;;
    (*) flunk "$1: capped at $((edge - 1)) bytes: exit $rc, $(cut -c1-200 "$T/w/$1.c.err")" ;;
  esac
  [ "$size" -gt "$hold" ] || return
  capped_run "$1" "$hold"
  case $rc:$(cat "$T/w/$1.c.err") in
    (1:*"target Lib"*"$5"*) [ ! -e "$T/w/$1.c.json" ] && pass "$1: capped at $hold bytes, refused in the writing" \
      || flunk "$1: capped at $hold bytes, refused but left a file" ;;
    (*) flunk "$1: capped at $hold bytes: exit $rc, $(cut -c1-200 "$T/w/$1.c.err")" ;;
  esac
}
capped_case repeats 3 4 "$P250" 'entries would make more than'
TABS=$(printf 'a\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\tb')
capped_case tabs 3 4 "$TABS" 'output would be longer than'
if [ "${DRYDOCK_XCODE_GMALLOC:-}" = 1 ]; then
  echo "NOTE the 256 MB cap is left out under guard malloc, a page an allocation"
else
  rm -rf "$T/w/cap"
  Q200=$P50$P50$P50$P50
  if repeat_project "$T/w/cap" 800 400 "$Q200/$Q200/$Q200/$Q200"; then
    rc=0
    limit 60 "$X" inputs --project "$T/w/cap/project.xcodeproj" --target Lib --output "$T/w/cap.json" \
      >/dev/null 2>"$T/w/cap.err" || rc=$?
    case $rc:$(cat "$T/w/cap.err") in
      (1:*"target Lib"*268435456*) [ ! -e "$T/w/cap.json" ] && pass "800 x 400 entries pass the 256 MB cap: $(cat "$T/w/cap.err")" \
        || flunk "800 x 400 entries: refused but left a file" ;;
      (*) flunk "800 x 400 entries: exit $rc, $(cut -c1-200 "$T/w/cap.err")" ;;
    esac
  else flunk "cap: could not write its project"
  fi
  rm -rf "$T/w/cap"
fi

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
