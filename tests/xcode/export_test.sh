#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode export on the committed Xcode fixtures, each laid out as its skeleton,
#   and on group chains generated here; with DRYDOCK_XCODE_GMALLOC=1 under macOS guard malloc, SKIP (77) without it
# spec: drydock-xcode export -r -t T... sexport PROJECT, run from the project's directory as shipyard runs
#   mulle-xcode-to-cmake, prints what mulle printed, byte for byte: where a fixture's exit.export is 0, stdout
#   equals golden.export.txt; where it is not, drydock-xcode exits 1 and prints nothing (a crash's partial output
#   is mulle's buffering, not behaviour). Refusal is the union of both real tools, so where mavericks-xcode-inputs
#   refused (exit.inputs) or drydock-xcode inputs refuses by design, export refuses too, even where mulle printed;
#   each such fixture is named below. What no golden pins is refused, naming the construct and the object. The
#   output passes shipyard's line-shape checks (MavericksXcodeInputs.cmake) wherever mulle's does.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
LC_ALL=C; export LC_ALL
HERE=$(cd "$(dirname "$0")" && pwd)
FX=$HERE/fixtures
. "$HERE/lib/skeleton.sh"
. "$HERE/lib/chain.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-export.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
. "$HERE/lib/gmalloc.sh"
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

# Deliberate differences from golden.export.txt: mulle printed these (exit.export 0), drydock-xcode refuses them,
# because inputs refused them (exit.inputs) or drydock-xcode inputs refuses them by design (by_design: inputs_test
# names them too). WHY is in its stderr.
differs() {  # NAME: the reason drydock-xcode gives, or nothing
  case $1 in
    (mulle-absolute-paths) echo '<absolute>' ;;
    (mulle-aggregate-target) echo 'PBXAggregateTarget' ;;
    (mulle-build-products-and-sdk-files) echo 'BUILT_PRODUCTS_DIR' ;;
    (mulle-dangling-build-phase) echo 'FFFFFFFFFFFFFFFFFFFFFFFF' ;;
    (mulle-empty-path-string) echo 'A1B2C3D4' ;;
    (mulle-file-in-two-groups) echo 'two groups' ;;
    (mulle-file-outside-any-group) echo 'belongs to none' ;;
    (mulle-file-with-name-but-no-path) echo 'A1B2C3D4' ;;
    (mulle-file-without-name-or-path-in-group) echo 'A1B2C3D4' ;;
    (mulle-file-without-source-tree) echo 'sourceTree (none)' ;;
    (mulle-group-added-to-build-phase) echo 'PBXGroup' ;;
    (mulle-group-paths-with-dots) echo 'leaves the project directory' ;;
    (mulle-legacy-target) echo 'PBXLegacyTarget' ;;
    (mulle-localized-header-and-source) echo 'PBXVariantGroup' ;;
    (mulle-lone-aggregate-target) echo 'PBXAggregateTarget' ;;
    (mulle-no-target-named) echo 'usage: drydock-xcode export' ;;
    (mulle-non-header-files-in-headers-phase) echo 'headers phase' ;;
    (mulle-project-without-main-group) echo 'belongs to none' ;;
    (mulle-same-target-twice) echo 'named twice' ;;
    (mulle-target-without-name) echo 'no target' ;;
    (mulle-unknown-build-phase-kind) echo 'PBXFutureThingBuildPhase' ;;
    (mulle-xml-plist-project) echo 'not an ASCII plist: XML' ;;
    (refuse-group-cycle) echo 'cycle' ;;
    (refuse-group-cycle-above-source-root) echo 'its own ancestor' ;;
    (refuse-two-group-cycle-above-source-root) echo 'its own ancestor' ;;
    (refuse-missing-file) echo 'gone.c' ;;
  esac
}

by_design() {  # NAME: inputs accepted it, drydock-xcode inputs refuses it
  case $1 in
    (mulle-xml-plist-project | refuse-group-cycle-above-source-root | refuse-two-group-cycle-above-source-root) ;;
    (*) return 1 ;;
  esac
}

# Shipyard's line-shape checks, MavericksXcodeInputs.cmake's reading of the export, as awk: exit 0 where it reads
# FILE, 1 naming the line where it fails. (The paths' existence, its _mxi_check_path, is not a line shape.)
shipyard_reads() {  # FILE
  awk '
    BEGIN { bad = "" }
    /[][;\\\r\t]/ { bad = "a character CMake would interpret"; exit }
    {
      line = $0; n = NR
      if (line == "" || line ~ /^##( [^$]*)?$/) next
      if (var == "" && line ~ /^set\( [A-Z][A-Z0-9_]*$/) {
        var = substr(line, 6)
        if (var in vars) { bad = "defines " var " twice, line " n; exit }
        vars[var] = 1; next
      }
      if (var != "" && line == ")") { var = ""; next }
      if (var != "" && line ~ /^   \$\{[A-Z][A-Z0-9_]*\}$/) {
        ref = substr(line, 6, length(line) - 6)
        if (!(ref in vars) || ref == var) { bad = var " refers to " ref ", undefined, line " n; exit }
        next
      }
      if (var != "" && (line ~ /^"[^"$]+"$/ || line ~ /^[^ "$#]+$/)) next
      bad = "a shape it does not read, line " n ": " line; exit
    }
    END {
      if (bad == "" && var != "") bad = "ends inside " var
      if (bad != "") { print bad; exit 1 }
    }' "$1"
}

# run NAME [ARG...]: lays out fixture NAME in $T/w/NAME and runs export there, as shipyard runs mulle, 20 s at most; rc,
# $T/w/NAME.out, .err. ARGs replace the default -r -t T... sexport project.xcodeproj.
run() {
  _n=$1 _d=$FX/$1 _w=$T/w/$1
  shift
  rm -rf "$_w"
  lay_skeleton "$_d" "$_w" || { flunk "$_n: could not lay out its skeleton"; rc=99; return; }
  if [ $# = 0 ]; then
    set -- -r
    while IFS= read -r _t || [ -n "$_t" ]; do set -- "$@" -t "$_t"; done <"$_d/targets.txt"
    set -- "$@" sexport project.xcodeproj
  fi
  rc=0
  (cd "$_w" && limit 20 "$X" export "$@") >"$_w.out" 2>"$_w.err" || rc=$?
}

# Goldens: every fixture.
n=0 same=0 refused=0 named=0 shapes=0
for d in "$FX"/*/; do
  name=$(basename "$d")
  case $name in settings-*) continue ;; esac
  n=$((n + 1))
  run "$name"
  w=$T/w/$name
  [ "$rc" != 99 ] || continue
  why=$(differs "$name")
  want=$(cat "$d/exit.export")
  if [ -n "$why" ]; then
    if [ "$want" != 0 ]; then flunk "$name: named as a difference, but mulle failed too (exit $want)"
    elif [ "$(cat "$d/exit.inputs")" = 0 ] && ! by_design "$name"; then
      flunk "$name: named as a difference, but inputs accepted it"
    elif [ "$rc" != 0 ] && [ ! -s "$w.out" ]; then
      case $(cat "$w.err") in
        (*"$why"*) named=$((named + 1)) ;;
        (*) flunk "$name: refused, but not naming $why: $(cat "$w.err")" ;;
      esac
    else flunk "$name: exit $rc with $(wc -c <"$w.out") bytes, not a refusal, as the deliberate difference ($why) wants"; fi
  elif [ "$want" = 0 ]; then
    if [ "$(cat "$d/exit.inputs")" != 0 ]; then flunk "$name: inputs refused it, and it is not named as a difference"
    elif [ "$rc" = 0 ] && cmp -s "$w.out" "$d/golden.export.txt"; then
      same=$((same + 1))
      # Shipyard's checks read drydock's output exactly where they read mulle's.
      v1=$(shipyard_reads "$d/golden.export.txt"); r1=$?
      v2=$(shipyard_reads "$w.out"); r2=$?
      [ "$r1" = "$r2" ] && [ "$v1" = "$v2" ] && shapes=$((shapes + 1)) \
        || flunk "$name: shipyard's checks say '$v2' ($r2) of drydock's output, '$v1' ($r1) of mulle's"
    else
      flunk "$name: exit $rc, and stdout differs from golden.export.txt: $(cat "$w.err")"
      diff "$d/golden.export.txt" "$w.out" | sed -n 1,8p
    fi
  else
    if [ "$rc" = 1 ] && [ ! -s "$w.out" ] && [ -s "$w.err" ]; then refused=$((refused + 1))
    else flunk "$name: mulle exited $want; drydock-xcode exited $rc (want 1) with $(wc -c <"$w.out") bytes"; fi
  fi
done
[ "$n" -ge 93 ] && [ $((same + refused + named)) = "$n" ] && [ "$named" = 26 ] && [ "$shapes" = "$same" ] \
  && pass "$same fixtures equal golden.export.txt, $refused are refused as mulle failed, $named are named differences, of $n" \
  || flunk "of $n fixtures, $same equal their golden, $refused are refused, $named are named (want 93 or more, 26)"

# Shipyard's checks read the real projects' exports, and the awk is falsifiable: a stray line, a variable defined
# twice and an undefined reference are each refused.
for name in iterm2-3.0.15 iterm2-3.2.9 colorpicker-3.2.9 shipyard-xcode-inputs; do
  v=empty
  [ -s "$T/w/$name.out" ] && v=$(shipyard_reads "$T/w/$name.out") && pass "shipyard's checks read $name's export" \
    || flunk "shipyard's checks refuse $name's export: $v"
done
g=$T/w/shipyard-xcode-inputs.out
for bad in 'stray' 'dup' 'ref'; do
  case $bad in
    (stray) sed 's/^Lib\/lib.m$/Lib lib.m/' "$g" >"$T/bad" ;;
    (dup) sed 's/^set( LIB__THING_SOURCES$/set( APP_SOURCES/' "$g" >"$T/bad" ;;
    (ref) sed 's/^   \${APP_FR_RESOURCES}$/   ${APP_XX_RESOURCES}/' "$g" >"$T/bad" ;;
  esac
  if cmp -s "$T/bad" "$g"; then flunk "the control ($bad) did not change the export"
  elif v=$(shipyard_reads "$T/bad"); then flunk "shipyard's checks read a broken export ($bad)"
  else pass "shipyard's checks refuse a broken export ($bad): $v"; fi
done

# What no golden pins is refused, naming the construct and the object.
refusal() {  # CASE FIXTURE WORD...: every WORD is in stderr; the fixture was laid out by run
  _c=$1 _f=$2; shift 2
  if [ "$rc" != 1 ] || [ -s "$T/w/$_f.out" ]; then flunk "refusal $_c ($_f): exit $rc, $(wc -c <"$T/w/$_f.out") bytes"; return; fi
  for _word in "$@"; do
    case $(cat "$T/w/$_f.err") in
      (*"$_word"*) ;;
      (*) flunk "refusal $_c ($_f): stderr does not name $_word: $(cat "$T/w/$_f.err")"; return ;;
    esac
  done
  pass "refusal $_c ($_f): $(cat "$T/w/$_f.err")"
}
# uncovered: a file type no rule names in a Headers phase (mulle prints it; inputs refuses it).
run mulle-non-header-files-in-headers-phase
refusal uncovered mulle-non-header-files-in-headers-phase A1B2C3D4 'of type'

# Groups above a SOURCE_ROOT group, which resolving stops at but the spelling climbs past: one its own child, and
# two each the other's. A walk without a bound loops forever on both.
run refuse-group-cycle-above-source-root
refusal cycle-above-source-root refuse-group-cycle-above-source-root E1E1E1E10000000000000062 'its own ancestor'
run refuse-two-group-cycle-above-source-root
refusal two-group-cycle-above-source-root refuse-two-group-cycle-above-source-root E1E1E1E10000000000000063 \
  'its own ancestor'

# Group chains generated here, each under a time limit (142 is the limit, 139 a crash): 120000 groups without
# paths, deeper than a recursive walk's stack, are printed; 120000 groups each with a path, and 3000 each with a
# 50-character one, are refused at the group whose path first outgrows PATH_MAX, before memory grows with depth
# times length.
TPL=$FX/refuse-group-cycle-above-source-root/project.xcodeproj/project.pbxproj
P50=pppppppppppppppppppppppppppppppppppppppppppppppppp
chain() {  # NAME DEPTH PATH: rc, $T/w/NAME.out, .err
  rm -rf "$T/w/$1"
  chain_project "$TPL" "$2" "$3" "$T/w/$1" && : >"$T/w/$1/a.c" || { flunk "$1: could not write its project"; rc=99; return; }
  rc=0
  (cd "$T/w/$1" && limit 60 "$X" export -r -t Lib sexport project.xcodeproj) \
    >"$T/w/$1.out" 2>"$T/w/$1.err" || rc=$?
}
if [ "${DRYDOCK_XCODE_GMALLOC:-}" = 1 ]; then
  echo "NOTE the 120000-group chains are left out under guard malloc, a page an allocation"
else
  chain deep 120000 ''
  if [ "$rc" = 0 ] && grep -qx 'a.c' "$T/w/deep.out"; then pass "a chain of 120000 groups without paths is printed"
  else flunk "a chain of 120000 groups without paths: exit $rc, $(cat "$T/w/deep.err")"; fi
  chain deep-paths 120000 g
  case $rc:$(cat "$T/w/deep-paths.err") in
    (1:*C0C0C0C0*"longer than"*) [ ! -s "$T/w/deep-paths.out" ] \
      && pass "a chain of 120000 groups with paths is refused: $(cat "$T/w/deep-paths.err")" \
      || flunk "a chain of 120000 groups with paths printed $(wc -c <"$T/w/deep-paths.out") bytes" ;;
    (*) flunk "a chain of 120000 groups with paths: exit $rc, $(cut -c1-200 "$T/w/deep-paths.err")" ;;
  esac
fi
chain long 3000 "$P50"
case $rc:$(cat "$T/w/long.err") in
  (1:*C0C0C0C0*"longer than"*) [ ! -s "$T/w/long.out" ] \
    && pass "a chain of 3000 groups with long paths is refused: $(cat "$T/w/long.err")" \
    || flunk "a chain of 3000 groups with long paths printed $(wc -c <"$T/w/long.out") bytes" ;;
  (*) flunk "a chain of 3000 groups with long paths: exit $rc, $(cut -c1-200 "$T/w/long.err")" ;;
esac

# A spelling longer than PATH_MAX where the resolved path is not: groups with 50-character paths above a SOURCE_ROOT
# group x, which resolving stops at. The refusal names the first group, from the main group down, whose spelling
# outgrows the host's PATH_MAX, as resolving's does: group 20 (0x14, 1070 bytes) where it is 1024, 80 (0x50) where 4096.
PM=$(getconf PATH_MAX /) && [ "$PM" -ge 256 ] 2>/dev/null || PM=1024
LONG=$(((PM - 50) / 51 + 1)); LONGID=$(printf 'C0C0C0C0%016X' "$LONG"); SRID=$(printf 'C0C0C0C0%016X' $((LONG + 9)))
rm -rf "$T/w/spelled-long"
if chain_project "$TPL" $((LONG + 10)) "$P50" "$T/w/spelled-long" \
  && sed "/$SRID = /"'s/path = "[^"]*"; sourceTree = "<group>"/path = x; sourceTree = SOURCE_ROOT/' \
    "$T/w/spelled-long/project.xcodeproj/project.pbxproj" >"$T/w/spelled-long.pbxproj" \
  && grep -q 'path = x; sourceTree = SOURCE_ROOT' "$T/w/spelled-long.pbxproj" \
  && mv "$T/w/spelled-long.pbxproj" "$T/w/spelled-long/project.xcodeproj/project.pbxproj" \
  && mkdir "$T/w/spelled-long/x" && : >"$T/w/spelled-long/x/a.c"; then
  rc=0
  (cd "$T/w/spelled-long" && limit 20 "$X" export -r -t Lib sexport project.xcodeproj) \
    >"$T/w/spelled-long.out" 2>"$T/w/spelled-long.err" || rc=$?
  case $rc:$(cat "$T/w/spelled-long.err") in
    (1:*"$LONGID"*PATH_MAX*) [ ! -s "$T/w/spelled-long.out" ] \
      && pass "a spelling longer than PATH_MAX is refused naming its group: $(cat "$T/w/spelled-long.err")" \
      || flunk "a spelling longer than PATH_MAX printed $(wc -c <"$T/w/spelled-long.out") bytes" ;;
    (*) flunk "a spelling longer than PATH_MAX: exit $rc, $(cut -c1-300 "$T/w/spelled-long.err")" ;;
  esac
else
  flunk "spelled-long: could not write its project"
fi

# Output is capped at 256 MB, as the project is; DRYDOCK_XCODE_OUTPUT_CAP (test-only) lowers it. At the larger of
# the bytes the entries hold (DRYDOCK_XCODE_STATS) and the output's size the run is as uncapped; one byte under it
# is refused naming the target, printing nothing. A Headers phase repeated, each header in its own directory, prints
# every directory again with each, so its output passes the cap only in the writing.
capped_export() {  # NAME CAP: rc, $T/w/NAME.c.out, .c.err
  rc=0
  (cd "$T/w/$1" && DRYDOCK_XCODE_OUTPUT_CAP=$2 limit 60 "$X" export -r -t Lib sexport project.xcodeproj) \
    >"$T/w/$1.c.out" 2>"$T/w/$1.c.err" || rc=$?
}
capped_case() {  # NAME M K DIR KIND WORDS
  rm -rf "$T/w/$1"
  repeat_project "$T/w/$1" "$2" "$3" "$4" "$5" || { flunk "$1: could not write its project"; return; }
  rc=0
  (cd "$T/w/$1" && DRYDOCK_XCODE_STATS=1 limit 60 "$X" export -r -t Lib sexport project.xcodeproj) \
    >"$T/w/$1.out" 2>"$T/w/$1.err" || rc=$?
  hold=$(sed -n 's/^drydock-xcode: stats: entries hold \([0-9][0-9]*\) bytes$/\1/p' "$T/w/$1.err" | sed -n '$p')
  case $rc:$hold in
    (0:[0-9]*) ;;
    (*) flunk "$1: uncapped, exit $rc, entries hold '$hold': $(cut -c1-200 "$T/w/$1.err")"; return ;;
  esac
  size=$(($(wc -c <"$T/w/$1.out"))) edge=$hold
  [ "$size" -gt "$edge" ] && edge=$size
  capped_export "$1" "$edge"
  if [ "$rc" = 0 ] && cmp -s "$T/w/$1.out" "$T/w/$1.c.out"; then
    pass "$1: capped at $edge bytes (entries $hold, output $size), the output is as uncapped"
  else flunk "$1: capped at $edge bytes: exit $rc, $(cut -c1-200 "$T/w/$1.c.err")"
  fi
  capped_export "$1" $((edge - 1))
  case $rc:$(cat "$T/w/$1.c.err") in
    (1:*"target Lib"*"$6"*) [ ! -s "$T/w/$1.c.out" ] \
      && pass "$1: capped at $((edge - 1)) bytes, refused: $(cat "$T/w/$1.c.err")" \
      || flunk "$1: capped at $((edge - 1)) bytes, refused but printed $(wc -c <"$T/w/$1.c.out") bytes" ;;
    (*) flunk "$1: capped at $((edge - 1)) bytes: exit $rc, $(cut -c1-200 "$T/w/$1.c.err")" ;;
  esac
}
capped_case repeats 3 4 "$P50$P50$P50$P50$P50" '' 'entries would make more than'
capped_case header-dirs 3 6 "$P50$P50$P50$P50" headers 'export would be longer than'

# A fixture whose golden pins it, edited into what no golden pins: the edit is refused, the original printed.
edited() {  # FIXTURE SED-EXPR [TARGETS-SED-EXPR [MOVE-FROM MOVE-TO]]: laid out, the project edited, export run
  _f=$1 _e=$2 _te=${3:-}
  run "$_f"
  [ "$rc" = 0 ] || { flunk "edited $_f: the control, $_f as it is, exits $rc: $(cat "$T/w/$_f.err")"; rc=98; return; }
  sed "$_e" "$FX/$_f/project.xcodeproj/project.pbxproj" >"$T/w/$_f/project.xcodeproj/project.pbxproj"
  if cmp -s "$T/w/$_f/project.xcodeproj/project.pbxproj" "$FX/$_f/project.xcodeproj/project.pbxproj"; then
    flunk "edited $_f: the edit changed nothing"; rc=98; return
  fi
  if [ $# -ge 5 ]; then mv "$T/w/$_f/$4" "$T/w/$_f/$5" || { flunk "edited $_f: cannot move $4"; rc=98; return; }; fi
  set -- -r
  while IFS= read -r _t || [ -n "$_t" ]; do
    [ -z "$_te" ] || _t=$(printf '%s\n' "$_t" | sed "$_te")
    set -- "$@" -t "$_t"
  done <"$FX/$_f/targets.txt"
  rc=0
  (cd "$T/w/$_f" && exec "$X" export "$@" sexport project.xcodeproj) >"$T/w/$_f.out" 2>"$T/w/$_f.err" || rc=$?
}
# A target name holding a character outside what is pinned (U+0100).
A=$(printf '\304\200')
edited mulle-target-names-non-ascii "s/name = \"Caf\(.*\)\";/name = \"Caf\1$A\";/" "s/^Caf\(.*\)\$/Caf\1$A/"
refusal target-name mulle-target-names-non-ascii 'target Caf' 'character in its name'
# A group path with ./ inside it, which mulle may spell as it is or not.
edited mulle-nested-groups 's/path = "real-b";/path = "real-b\/.";/'
refusal dot-in-group mulle-nested-groups A1B2C3D40022000000000007 'holding ./'
# A data model in a Resources phase.
edited version-group 's/isa = PBXSourcesBuildPhase;/isa = PBXResourcesBuildPhase;/'
refusal model-resource version-group 'data model' Model.xcdatamodeld
# A non-empty projectDirPath.
edited mulle-lone-target 's/projectDirPath = "";/projectDirPath = ".";/'
refusal project-dir mulle-lone-target projectDirPath
# A .lproj name holding a character outside letters, digits, space, _ and -.
edited mulle-lproj-two-languages 's/de\.lproj/d+e.lproj/g' '' Resources/de.lproj Resources/d+e.lproj
refusal lproj-name mulle-lproj-two-languages d+e .lproj

# Argument shapes: shipyard's -r -t T... sexport ABS is what the goldens ran; -r and sexport may be left out, and
# the project may be relative or absolute, the output the same.
run mulle-two-targets
cp "$T/w/mulle-two-targets.out" "$T/want"
P=$T/w/mulle-two-targets/project.xcodeproj
for shape in 'abs' 'bare' 'elsewhere'; do
  rc=0
  case $shape in
    (abs) (cd "$T/w/mulle-two-targets" && exec "$X" export -r -t Alpha -t Beta sexport "$P") >"$T/got" 2>"$T/err" || rc=$? ;;
    (bare) (cd "$T/w/mulle-two-targets" && exec "$X" export -t Alpha -t Beta project.xcodeproj) >"$T/got" 2>"$T/err" || rc=$? ;;
    (elsewhere) (cd "$T" && exec "$X" export -r -t Alpha -t Beta sexport w/mulle-two-targets/project.xcodeproj) >"$T/got" 2>"$T/err" || rc=$? ;;
  esac
  [ "$rc" = 0 ] && cmp -s "$T/got" "$T/want" && pass "argument shape $shape prints the golden" \
    || flunk "argument shape $shape: exit $rc, $(cat "$T/err")"
done

# Usage: exit 2, nothing on stdout.
usage() {  # WHAT ARG...
  _what=$1; shift
  rc=0; (cd "$T/w/mulle-two-targets" && exec "$X" export "$@") >"$T/out" 2>"$T/err" || rc=$?
  case $(sed -n 1p "$T/err") in
    ('usage: drydock-xcode export [-r] -t NAME [-t NAME...] [sexport] PROJECT.xcodeproj') ok=1 ;;
    (*) ok=0 ;;
  esac
  [ "$rc" = 2 ] && [ "$ok" = 1 ] && [ ! -s "$T/out" ] && pass "usage: $_what exits 2" \
    || flunk "usage: $_what: exit $rc, $(cat "$T/err")"
}
usage "no -t" -r sexport project.xcodeproj
usage "no project" -r -t Alpha sexport
usage "-t without its name" -r -t
usage "an unknown option" -r -x -t Alpha sexport project.xcodeproj
usage "two projects" -t Alpha project.xcodeproj project.xcodeproj
usage "no arguments"

# The man page.
MAN=$(cd "$HERE/../.." && pwd)/man/drydock-xcode.1
sed 's/\\-/-/g' "$MAN" >"$T/man"
for want in 'drydock-xcode export' 'sexport' 'mulle-xcode-to-cmake' 'INCLUDE_DIRS' '_RESOURCES'; do
  case $(cat "$T/man") in
    (*"$want"*) pass "the man page says $want" ;;
    (*) flunk "the man page does not say $want" ;;
  esac
done

echo "export_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: export_test.sh'
