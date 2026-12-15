#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode settings, flags and describe on the three real projects laid out as
#   their skeletons and on settings fixtures copied here; with DRYDOCK_XCODE_GMALLOC=1 under macOS guard malloc,
#   SKIP (77) without it
# spec: iterm2 copied each Xcode target's key settings by hand into CMake tables; each fixture's iterm2-table.tsv holds
#   them, a row per target, key and value (per element for INCLUDES and DEFINES): class xcode, copied from Xcode, or
#   iterm2, chosen by iterm2 alone, each with the iterm2 commit or comment deciding it. Every xcode row agrees with what drydock resolves with --xcode 27 (iTerm2's
#   Deployment, ColorPicker's Release), through the key map below; no xcode row is missing for an INCLUDES or DEFINES
#   element drydock resolves, and no iterm2 row names one. A key whose setting is unset takes the defaults table's
#   value for the target's product type; one the table refuses for that type must say so in its why. describe
#   refuses or describes each of these targets as pinned below, a refusal byte for byte, a description compared with
#   the table through the flags layer (a standard's rows where describe compiles that language).
#   tests/xcode/census.txt
#   is exactly what scripts/xcode-census.sh prints of them (every refusal, describe --all-refusals), and its first line
#   for each target is the plain refusal.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
LC_ALL=C; export LC_ALL
HERE=$(cd "$(dirname "$0")" && pwd)
FX=$HERE/fixtures
JC=$HERE/lib/json-check.sh
DEFAULTS=$HERE/../../src/xcode/defaults_27.h
. "$HERE/lib/skeleton.sh"
. "$HERE/lib/chain.sh"
. "$HERE/lib/first-line.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-iterm2-tables.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
T=$(cd -P "$T" && pwd) || exit 1
. "$HERE/lib/gmalloc.sh"
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }
TAB=$(printf '\t')

B=$T/b S=$T/s D=$T/d
DIRS="--build-dir $B --sdk-path $S --developer-dir $D"
FIXTURES='iterm2-3.0.15:Deployment iterm2-3.2.9:Deployment colorpicker-3.2.9:Release'

# The key map, an iterm2 key to the Xcode setting it was copied from.
setting_of() {
  case $1 in
    (ARC) echo CLANG_ENABLE_OBJC_ARC ;; (OBJC_WEAK) echo CLANG_ENABLE_OBJC_WEAK ;;
    (PREFIX_HEADER) echo GCC_PREFIX_HEADER ;; (C_STANDARD | C_EXTENSIONS) echo GCC_C_LANGUAGE_STANDARD ;;
    (OPTIMIZATION) echo GCC_OPTIMIZATION_LEVEL ;; (INCLUDES) echo HEADER_SEARCH_PATHS ;;
    (CXX_STANDARD) echo CLANG_CXX_LANGUAGE_STANDARD ;; (DEFINES) echo GCC_PREPROCESSOR_DEFINITIONS ;;
    (*) return 1 ;;
  esac
}
# key_value KEY VALUE: the iterm2 value an Xcode setting's VALUE gives KEY, empty meaning unset; 1 when none does.
# Empty ARC and OBJC_WEAK pass no -fobjc-arc or -fobjc-weak, empty OPTIMIZATION -Os, empty PREFIX_HEADER no -include:
# drydock's flags, checked below. clang spells gnu++0x and c++0x as gnu++11 and c++11 (iterm2's ITermTargets.cmake:
# "gnu++0x is gnu++11").
key_value() {
  case $1:$2 in
    (ARC:YES | OBJC_WEAK:YES) echo ON ;;
    (ARC:NO | ARC: | OBJC_WEAK:NO | OBJC_WEAK:) echo OFF ;;
    (PREFIX_HEADER:*) echo "$2" ;;
    (OPTIMIZATION:) echo s ;;
    (OPTIMIZATION:[0123sz] | OPTIMIZATION:fast) echo "$2" ;;
    (C_STANDARD:c89 | C_STANDARD:gnu89) echo 90 ;;
    (C_STANDARD:c99 | C_STANDARD:gnu99) echo 99 ;;
    (C_STANDARD:c11 | C_STANDARD:gnu11) echo 11 ;;
    (C_EXTENSIONS:gnu89 | C_EXTENSIONS:gnu99 | C_EXTENSIONS:gnu11) echo ON ;;
    (C_EXTENSIONS:c89 | C_EXTENSIONS:c99 | C_EXTENSIONS:c11) echo OFF ;;
    (CXX_STANDARD:gnu++0x) echo gnu++11 ;;
    (CXX_STANDARD:c++0x) echo c++11 ;;
    (CXX_STANDARD:gnu++* | CXX_STANDARD:c++*) echo "$2" ;;
    (*) return 1 ;;
  esac
}
# refused_for TYPE NAME: drydock's defaults table refuses NAME, with no level setting it, for product TYPE.
refused_for() {
  _t=$(echo "${1#com.apple.product-type.}" | tr . _)
  sed -n "/^static const XdEntry kRefused27_$_t\[\]/,/^};/p" "$DEFAULTS" | grep -q "^    {\"$2\", \""
}
# rel W PATH: PATH relative to the project directory W, "." for W itself; 1 for a path outside it.
rel() {
  case $2 in
    ("$1") echo . ;;
    ("$1"/*) echo "${2#"$1"/}" ;;
    (/* | *'"'* | *"'"* | *'$'*) return 1 ;;
    (*) echo "$2" ;;
  esac
}

# product_type W TARGET: the productType of W's target TARGET, as plist-dump reads the project (settings prints no
# PRODUCT_TYPE, which drydock does not model).
product_type() {
  "$X" plist-dump "$1/project.xcodeproj/project.pbxproj" | awk -F'\t' -v t="$2" '
    { n = split($1, p, "/") }
    n == 3 && p[1] == "objects" && p[3] == "name" { name[p[2]] = $3 }
    n == 3 && p[1] == "objects" && p[3] == "productType" { type[p[2]] = $3 }
    END { for (id in type) if (name[id] == t) print type[id] }'
}

# The tables: every row five fields, a known key and class, a why; their targets those the fixture's targets.txt holds;
# their rows, xcode and iterm2 rows exactly as many as COUNTS says.
COUNTS='iterm2-3.0.15 22 22 0
iterm2-3.2.9 48 35 13
colorpicker-3.2.9 4 4 0'
# table_counts TSV: its rows, then its xcode and iterm2 rows.
table_counts() {
  grep -v '^#' "$1" | awk -F'\t' '{ n[$4]++ } END { printf "%d %d %d\n", NR, n["xcode"], n["iterm2"] }'
}
for fc in $FIXTURES; do
  f=${fc%%:*} tsv=$FX/${fc%%:*}/iterm2-table.tsv
  [ -f "$tsv" ] || { flunk "$f has no iterm2-table.tsv"; continue; }
  bad=$(grep -v '^#' "$tsv" | awk -F'\t' '
    NF != 5 { print NR ": " NF " fields"; next }
    /\|/ { print NR ": a |, which the test reads rows by"; next }
    $4 != "xcode" && $4 != "iterm2" { print NR ": class " $4; next }
    $5 == "" { print NR ": no why"; next }
    $5 ~ /NEEDS_CONTEXT/ { print NR ": a why still NEEDS_CONTEXT" }')
  for k in $(grep -v '^#' "$tsv" | cut -f2 | sort -u); do setting_of "$k" >/dev/null || bad="$bad; unknown key $k"; done
  [ "$(grep -v '^#' "$tsv" | cut -f1 | sort -u)" = "$(sort -u "$FX/$f/targets.txt")" ] || bad="$bad; its targets are not targets.txt's"
  want=$(printf '%s\n' "$COUNTS" | awk -v f="$f" '$1 == f { print $2, $3, $4 }')
  got=$(table_counts "$tsv")
  [ "$got" = "$want" ] || bad="$bad; rows, xcode, iterm2: $got, not $want"
  [ -z "$bad" ] && pass "$f's table: $got rows, xcode, iterm2, well formed, every target" || flunk "$f's table: $bad"
done
# Control: a row dropped, or one moved to another class, changes the counts.
grep -v '^iTerm2Shared	OBJC_WEAK	' "$FX/iterm2-3.2.9/iterm2-table.tsv" >"$T/c1.tsv"
sed 's/^\(iTerm2Shared	ARC	OFF	\)xcode/\1iterm2/' "$FX/iterm2-3.2.9/iterm2-table.tsv" >"$T/c2.tsv"
[ "$(table_counts "$T/c1.tsv")" = '47 34 13' ] && [ "$(table_counts "$T/c2.tsv")" = '48 34 14' ] &&
  pass "a row dropped, and a row reclassed, change the counts" || flunk "the counts' controls: $(table_counts "$T/c1.tsv"), $(table_counts "$T/c2.tsv")"

# judge FIXTURE TARGET KEY TVALUE CLASS WHY TYPE NAME DVALUE: one scalar row against drydock's DVALUE of setting NAME
# (empty when unset) for a target of product TYPE; prints why it does not hold, nothing when it does. An xcode row
# holds when it agrees; an iterm2 row when it does not (one that agrees was copied from Xcode).
judge() {
  if [ "$5" = iterm2 ]; then
    [ -n "$(judge "$1" "$2" "$3" "$4" xcode "$6" "$7" "$8" "$9")" ] ||
      echo "an iterm2 row, yet $8 = '$9' agrees with its $3 $4, so its class is xcode"
    return 0
  fi
  if [ -z "$9" ] && refused_for "$7" "$8"; then
    case $6 in (*"refused for $7"*) return 0 ;; esac
    echo "$8 is unset and drydock refuses it for $7, which the row's why does not say"; return 0
  fi
  case $6 in (*"refused for "*) echo "the row says drydock refuses $8, yet it resolves '$9'"; return 0 ;; esac
  if ! _got=$(key_value "$3" "$9"); then echo "$8 = '$9' maps to no $3"; return 0; fi
  [ "$_got" = "$4" ] || echo "$8 = '$9' is $3 $_got, the table's $4"
}
# The judge's own controls: agreement, a value off, an unset name the table refuses for the type, said and unsaid,
# clang's gnu++0x, and an iterm2 row agreeing and disagreeing.
[ -z "$(judge f t OPTIMIZATION s xcode w com.apple.product-type.tool GCC_OPTIMIZATION_LEVEL '')" ] &&
  [ -n "$(judge f t OPTIMIZATION 3 xcode w com.apple.product-type.tool GCC_OPTIMIZATION_LEVEL s)" ] &&
  [ -n "$(judge f t DYNAMIC_NO_PIC ON xcode w com.apple.product-type.application HEADERMAP_USES_VFS '')" ] &&
  [ -z "$(judge f t DYNAMIC_NO_PIC ON xcode 'refused for com.apple.product-type.application' \
    com.apple.product-type.application HEADERMAP_USES_VFS '')" ] &&
  [ -n "$(judge f t DYNAMIC_NO_PIC ON xcode 'refused for com.apple.product-type.application' \
    com.apple.product-type.application HEADERMAP_USES_VFS NO)" ] &&
  [ -n "$(judge f t CXX_STANDARD gnu++11 xcode w com.apple.product-type.tool CLANG_CXX_LANGUAGE_STANDARD c++14)" ] &&
  [ -z "$(judge f t CXX_STANDARD gnu++11 xcode w com.apple.product-type.tool CLANG_CXX_LANGUAGE_STANDARD gnu++0x)" ] &&
  [ -n "$(judge f t ARC OFF iterm2 w com.apple.product-type.tool CLANG_ENABLE_OBJC_ARC NO)" ] &&
  [ -z "$(judge f t ARC ON iterm2 w com.apple.product-type.tool CLANG_ENABLE_OBJC_ARC NO)" ] &&
  pass "the judge: agreement, a value off, a refused unset name said and unsaid, gnu++0x, an iterm2 row agreeing" ||
  flunk "the judge's controls"

# The INCLUDES elements drydock resolves outside the project, FIXTURE TARGET ELEMENT in order, the build directory
# as @BUILD@ and the SDK as @SDK@: Xcode's default search path, and nothing else. Any other element outside the
# project, or one still holding a $, fails naming it.
DROPPED='iterm2-3.0.15 iTerm2 @BUILD@/Deployment/include
iterm2-3.0.15 iTerm2Shared @BUILD@/Deployment/include
iterm2-3.0.15 SSKeychain @BUILD@/Deployment/include
iterm2-3.0.15 image_decoder @BUILD@/Deployment/include
iterm2-3.2.9 iTerm2 @BUILD@/Deployment/include
iterm2-3.2.9 iTerm2Shared @BUILD@/Deployment/include
iterm2-3.2.9 iTerm2SharedARC @BUILD@/Deployment/include
iterm2-3.2.9 SSKeychain @BUILD@/Deployment/include
iterm2-3.2.9 image_decoder @BUILD@/Deployment/include
colorpicker-3.2.9 ColorPicker @BUILD@/Release/include'

# Layer (a), resolution. check ROWS COUNT: ROWS (the table's format, one target's) against drydock's settings for it
# in $SETF (settings --origins), W its project directory, type its product type, f and tg its fixture and target;
# sets bad, empty when every row holds, and writes $T/drop, the INCLUDES elements outside the project. With COUNT 1
# it counts the rows by class. INCLUDES and DEFINES: drydock's elements (INCLUDES' in the project) equal the xcode rows in order,
# no iterm2 row is one of them.
n_x=0 n_i=0
# words FILE: its lines, one space between.
words() { tr '\n' ' ' <"$1" | sed 's/ $//'; }
SETF=$T/set
check() {
  bad=
  : >"$T/drop"
  tr '\t' '|' <"$1" >"$1.bar"
  while IFS='|' read -r _t k v cl why; do
    [ "$2" = 0 ] || case $cl in (xcode) n_x=$((n_x + 1)) ;; (iterm2) n_i=$((n_i + 1)) ;; esac
    case $k in (INCLUDES | DEFINES) continue ;; esac
    name=$(setting_of "$k")
    dv=$(awk -F'\t' -v n="$name" '$1 == n { print $3 }' "$SETF")
    [ "$k" != PREFIX_HEADER ] || [ -z "$dv" ] || dv=$(rel "$W" "$dv") || { bad="$bad; $name '$dv' is outside the project"; continue; }
    why_off=$(judge "$f" "$tg" "$k" "$v" "$cl" "$why" "$type" "$name" "$dv")
    [ -z "$why_off" ] || bad="$bad; $k: $why_off"
  done <"$1.bar"
  for k in INCLUDES DEFINES; do
    name=$(setting_of "$k")
    : >"$T/elems"
    awk -F'\t' -v n="$name" '$1 == n { m = split($3, e, " "); for (i = 1; i <= m; i++) print e[i] }' "$SETF" >"$T/words"
    while IFS= read -r e; do
      case $e in (*'"'* | *"'"* | *'\'*) bad="$bad; $name element $e is quoted"; continue ;; esac
      case $e in (*'$'*) bad="$bad; $name element $e still holds a \$"; continue ;; esac
      if [ "$k" = INCLUDES ] && ! e2=$(rel "$W" "$e"); then
        case $e in
          ("$B" | "$B"/*) echo "$f $tg @BUILD@${e#"$B"}" >>"$T/drop" ;;
          ("$S" | "$S"/*) echo "$f $tg @SDK@${e#"$S"}" >>"$T/drop" ;;
          (*) bad="$bad; $name element $e is outside the project, the build directory and the SDK" ;;
        esac
        continue
      fi
      [ "$k" != INCLUDES ] || e=$e2
      printf '%s\n' "$e" >>"$T/elems"
    done <"$T/words"
    awk -F'|' -v k="$k" '$2 == k && $4 == "xcode" { print $3 }' "$1.bar" >"$T/xrows"
    cmp -s "$T/elems" "$T/xrows" ||
      bad="$bad; drydock's $name in the project is ($(words "$T/elems")), the xcode rows ($(words "$T/xrows")), in order"
    while IFS='|' read -r _t rk v cl why; do
      [ "$rk" = "$k" ] || continue
      [ "$cl" = iterm2 ] && grep -qxF -e "$v" "$T/elems" && bad="$bad; $k $v is an iterm2 row, yet drydock's $name holds it"
    done <"$1.bar"
  done
  printf '%s\n' "$DROPPED" | awk -v p="$f $tg " 'index($0, p) == 1' >"$T/dwant"
  cmp -s "$T/drop" "$T/dwant" || bad="$bad; elements outside the project ($(words "$T/drop")), not as pinned ($(words "$T/dwant"))"
}
# Positive controls, on iTerm2 3.2.9's targets: each mutation of a target's rows (target, a sed command, then what
# the disagreement must name) is seen.
MUTATIONS="iTerm2Shared|s/^\\(iTerm2Shared${TAB}OPTIMIZATION${TAB}\\)s/\\13/|OPTIMIZATION
iTerm2Shared|s/^\\(iTerm2Shared${TAB}ARC${TAB}\\)OFF/\\1ON/|ARC
iTerm2Shared|s/^\\(iTerm2Shared${TAB}CXX_STANDARD${TAB}\\)gnu++11/\\1c++11/|CXX_STANDARD
iTerm2Shared|s/^\\(iTerm2Shared${TAB}C_EXTENSIONS${TAB}\\)ON/\\1OFF/|C_EXTENSIONS
iTerm2Shared|s/^\\(iTerm2Shared${TAB}PREFIX_HEADER${TAB}\\)sources/\\1other/|PREFIX_HEADER
iTerm2Shared|s/^\\(iTerm2Shared${TAB}INCLUDES${TAB}sources\\/Metal\\/Support${TAB}\\)iterm2/\\1xcode/|the xcode rows (ThirdParty sources/Metal/Support)
iTerm2Shared|s/^\\(iTerm2Shared${TAB}INCLUDES${TAB}ThirdParty${TAB}\\)xcode/\\1iterm2/|ThirdParty is an iterm2 row
iTerm2Shared|/^iTerm2Shared${TAB}INCLUDES${TAB}ThirdParty${TAB}/d|the xcode rows ()
iTerm2Shared|s/^\\(iTerm2Shared${TAB}DEFINES${TAB}ITERM_NO_METAL${TAB}\\)iterm2/\\1xcode/|the xcode rows (ITERM_NO_METAL)
iTerm2Shared|s/^\\(iTerm2Shared${TAB}ARC${TAB}OFF${TAB}\\)xcode/\\1iterm2/|an iterm2 row, yet CLANG_ENABLE_OBJC_ARC = 'NO' agrees
iTerm2Shared|s/^\\(iTerm2Shared${TAB}INCLUDES${TAB}sources\\/proto${TAB}\\)iterm2/\\1xcode/|the xcode rows (sources/proto ThirdParty)
iTerm2|s/^\\(iTerm2${TAB}INCLUDES${TAB}\\)\\.${TAB}/\\1@SWAP@${TAB}/;s/^\\(iTerm2${TAB}INCLUDES${TAB}\\)ThirdParty${TAB}/\\1.${TAB}/;s/@SWAP@/ThirdParty/|the xcode rows (ThirdParty .), in order"
controls() {
  _n=0 _m=0
  printf '%s\n' "$MUTATIONS" >"$T/mutations"
  while IFS='|' read -r _tg _sed _want; do
    [ "$_tg" = "$tg" ] || continue
    _m=$((_m + 1))
    sed "$_sed" "$T/rows" >"$T/mrows"
    if cmp -s "$T/rows" "$T/mrows"; then flunk "control '$_sed' changes no row"; continue; fi
    check "$T/mrows" 0
    case $bad in (*"$_want"*) _n=$((_n + 1)) ;; (*) flunk "control '$_sed' is not seen as '$_want':$bad" ;; esac
  done <"$T/mutations"
  [ "$_n" = "$_m" ] && pass "$_n mutations of $f $tg's rows are each seen"
}
# Controls on drydock's side, iTerm2 3.2.9's iTerm2Shared with its HEADER_SEARCH_PATHS (target, then what must be
# named) given one more element: a level-set /usr/local/include, a $( left unresolved, and a build-directory and an
# SDK path, of Xcode's shape but not pinned.
set_controls() {
  _n=0
  for _c in "/usr/local/include|/usr/local/include is outside the project, the build directory and the SDK" \
    '$(FOO)/include|$(FOO)/include still holds a $' "$B/Deployment/other|iTerm2Shared @BUILD@/Deployment/other), not as pinned" \
    "$S/usr/include|iTerm2Shared @SDK@/usr/include), not as pinned"; do
    awk -F'\t' -v x="${_c%%|*}" 'BEGIN { OFS = "\t" } $1 == "HEADER_SEARCH_PATHS" { $3 = $3 " " x } { print }' "$T/set" >"$T/mset"
    cmp -s "$T/set" "$T/mset" && { flunk "set control ${_c%%|*} changes nothing"; continue; }
    SETF=$T/mset; check "$T/rows" 0; SETF=$T/set
    case $bad in (*"${_c#*|}"*) _n=$((_n + 1)) ;; (*) flunk "set control ${_c%%|*} is not seen as '${_c#*|}':$bad" ;; esac
  done
  [ "$_n" = 4 ] && pass "an extra /usr/local/include, a \$( left, and unpinned build and SDK paths are each seen"
}
# Control: drydock's elements are read as words, never as globs: a * element, in a directory holding a file, is *.
mkdir -p "$T/glob" && : >"$T/glob/zz"
printf 'HEADER_SEARCH_PATHS\ttarget:Deployment\t* ThirdParty\n' >"$T/gset"
printf 'g\tINCLUDES\t*\txcode\tw\ng\tINCLUDES\tThirdParty\txcode\tw\n' >"$T/grows"
printf 'g\tINCLUDES\tzz\txcode\tw\ng\tINCLUDES\tThirdParty\txcode\tw\n' >"$T/grows2"
g1=$(cd "$T/glob" && SETF=$T/gset f=g tg=g W=/nowhere type=t && check "$T/grows" 0 && printf '%s' "$bad")
g2=$(cd "$T/glob" && SETF=$T/gset f=g tg=g W=/nowhere type=t && check "$T/grows2" 0 && printf '%s' "$bad")
[ -z "$g1" ] && [ -n "$g2" ] && pass "a * element is a word, not the files it would match" || flunk "a * element: '$g1', '$g2'"
for fc in $FIXTURES; do
  f=${fc%%:*} c=${fc#*:} tsv=$FX/${fc%%:*}/iterm2-table.tsv
  rm -rf "$T/w"; mkdir -p "$T/w"
  lay_skeleton "$FX/$f" "$T/w/$f" || { flunk "$f: could not lay it out"; continue; }
  W=$(cd -P "$T/w/$f" && pwd)
  for tg in $(grep -v '^#' "$tsv" | cut -f1 | uniq); do
    rc=0
    # shellcheck disable=SC2086
    limit 60 "$X" settings --configuration "$c" --xcode 27 $DIRS --origins --target "$tg" "$W/project.xcodeproj" \
      >"$T/set" 2>"$T/err" || rc=$?
    [ "$rc" = 0 ] || { flunk "$f $tg: settings exit $rc, $(cat "$T/err")"; continue; }
    type=$(product_type "$W" "$tg")
    [ -n "$type" ] || { flunk "$f $tg: no productType"; continue; }
    grep -v '^#' "$tsv" | awk -F'\t' -v t="$tg" '$1 == t' >"$T/rows"
    check "$T/rows" 1
    cat "$T/drop" >>"$T/drop.all"
    [ -z "$bad" ] && pass "$f $tg ($type): every row holds against settings" || flunk "$f $tg:$bad"
    case "$f $tg" in ("iterm2-3.2.9 iTerm2Shared" | "iterm2-3.2.9 iTerm2") controls ;; esac
    [ "$f $tg" != "iterm2-3.2.9 iTerm2Shared" ] || set_controls
  done
done
[ "$n_x $n_i" = '61 13' ] && pass "every row judged: 61 xcode agree, 13 iterm2 disagree" ||
  flunk "rows judged: $n_x xcode, $n_i iterm2, not 61 and 13"
[ "$(cat "$T/drop.all" 2>/dev/null)" = "$DROPPED" ] && pass "the elements outside the project are exactly those pinned, each Xcode's default" ||
  flunk "the elements outside the project: $(cat "$T/drop.all" 2>/dev/null)"

# The empty cells of the key map are drydock's own: settings-standards' Gnu99 leaves CLANG_ENABLE_OBJC_ARC,
# CLANG_ENABLE_OBJC_WEAK, GCC_OPTIMIZATION_LEVEL and GCC_PREFIX_HEADER unset, and flags then gives no -fobjc-arc, no
# -fobjc-weak, -Os from GCC_OPTIMIZATION_LEVEL and no -include (the compile lines flags_test.sh holds to the goldens).
# project_set W LINES: the project-level configurations of W's project set LINES (pbxproj text, \n-separated).
project_set() {
  "$X" plist-dump "$1/project.xcodeproj/project.pbxproj" >"$T/dump" || return 1
  awk -F'\t' '
    $1 == "rootObject" { root = $3 }
    { v[$1] = $3 }
    END {
      list = v["objects/" root "/buildConfigurationList"]
      for (i = 0; ("objects/" list "/buildConfigurations/" i) in v; i++) print v["objects/" list "/buildConfigurations/" i]
    }' "$T/dump" >"$T/pcfg" || return 1
  [ -s "$T/pcfg" ] || return 1
  awk -v ids="$(tr '\n' ' ' <"$T/pcfg")" -v lines="$2" '
    BEGIN { n = split(ids, id, " "); for (i = 1; i <= n; i++) want[id[i]] = 1; nl = split(lines, l, "\n") }
    ($1 in want) && /= \{$/ { on = 1 }
    on && /buildSettings = \{/ {
      print
      for (i = 1; i <= nl; i++) print "\t\t\t\t" l[i]
      on = 0; done++; next
    }
    { print }
    END { if (done != n) exit 1 }' "$1/project.xcodeproj/project.pbxproj" >"$T/pbx" || return 1
  cp "$T/pbx" "$1/project.xcodeproj/project.pbxproj"
}
# lay NAME: the settings fixture copied to $T/w/NAME, W its real path, with the capture's ARCHS = x86_64, and the C
# and C++ standards the control rows below name at the project level.
lay() {
  rm -rf "$T/w/$1"; mkdir -p "$T/w" && cp -R "$FX/$1" "$T/w/$1" || return 1
  W=$(cd -P "$T/w/$1" && pwd)
  project_set "$W" 'ARCHS = x86_64;\nGCC_C_LANGUAGE_STANDARD = gnu11;\nCLANG_CXX_LANGUAGE_STANDARD = "c++14";'
}
lay settings-standards || flunk "could not lay out settings-standards"
rc=0
# shellcheck disable=SC2086
"$X" settings $DIRS --target Gnu99 "$W/project.xcodeproj" >"$T/set" 2>"$T/err" || rc=$?
# shellcheck disable=SC2086
"$X" flags $DIRS --origins --target Gnu99 --language objective-c "$W/project.xcodeproj" >"$T/fl" 2>>"$T/err" || rc=$?
if [ "$rc" != 0 ]; then flunk "settings-standards Gnu99: exit $rc, $(cat "$T/err")"
elif grep -qE '^(CLANG_ENABLE_OBJC_ARC|CLANG_ENABLE_OBJC_WEAK|GCC_OPTIMIZATION_LEVEL|GCC_PREFIX_HEADER) = ' "$T/set"; then
  flunk "settings-standards Gnu99 sets one of the names the control needs unset"
elif grep -qxF -e "-Os${TAB}GCC_OPTIMIZATION_LEVEL" "$T/fl" && ! grep -qE -e "^(-fobjc-arc|-fobjc-weak|-include)$TAB" "$T/fl"; then
  pass "unset, ARC and OBJC_WEAK pass nothing, OPTIMIZATION -Os and PREFIX_HEADER nothing, as the key map says"
else flunk "settings-standards Gnu99's flags are not what the key map's empty cells say: $(grep -E -e '^-(O|fobjc|include)' "$T/fl")"; fi

# Layer (b), flags. flag_keys FLAT W: the iterm2 keys describe's flags give the one target of FLAT (json-check's
# reading), W its project directory, KEY<TAB>VALUE per line: ARC and OBJC_WEAK by -fobjc-arc and -fobjc-weak in
# Objective-C, C_STANDARD and C_EXTENSIONS by -std= in C (else Objective-C), CXX_STANDARD by -std= in C++ (else
# Objective-C++), and from the first language, OPTIMIZATION by -O, PREFIX_HEADER by -include's argument and INCLUDES
# by -I, each from its setting and relative to W, and DEFINES by -D from GCC_PREPROCESSOR_DEFINITIONS.
flag_keys() {
  awk -F'\t' '
    function unq(s) { return substr(s, 2, length(s) - 2) }
    $1 ~ /^targets\/0\/flags\/[^\/]+\/[0-9]+\/(arg|setting)$/ {
      n = split($1, p, "/"); l = p[4]; i = p[5]
      if (!(l in seen)) { seen[l] = 1; langs[++nl] = l }
      if (p[6] == "arg") arg[l, i] = unq($2); else set[l, i] = unq($2)
      if (i + 1 > cnt[l]) cnt[l] = i + 1
    }
    function has(l, a,   i) { for (i = 0; i < cnt[l]; i++) if (arg[l, i] == a) return 1; return 0 }
    function std(l,   i) { for (i = 0; i < cnt[l]; i++) if (arg[l, i] ~ /^-std=/) return substr(arg[l, i], 6); return "" }
    function pick(a, b) { return (a in seen) ? a : ((b in seen) ? b : "") }
    END {
      o = pick("objective-c", "objective-c++")
      if (o != "") { print "ARC\t" (has(o, "-fobjc-arc") ? "ON" : "OFF"); print "OBJC_WEAK\t" (has(o, "-fobjc-weak") ? "ON" : "OFF") }
      c = pick("c", "objective-c"); if (c != "") print "STD_C\t" std(c)
      x = pick("c++", "objective-c++"); if (x != "") print "STD_CXX\t" std(x)
      if (nl == 0) exit
      f = langs[1]; pf = ""
      for (i = 0; i < cnt[f]; i++) {
        a = arg[f, i]; s = set[f, i]
        if (s == "GCC_OPTIMIZATION_LEVEL" && a ~ /^-O/) print "OPTIMIZATION\t" substr(a, 3)
        if (s == "GCC_PREFIX_HEADER" && a == "-include") pf = arg[f, i + 1]
        if (s == "HEADER_SEARCH_PATHS" && a ~ /^-I/) print "PATH_I\t" substr(a, 3)
        if (s == "GCC_PREPROCESSOR_DEFINITIONS" && a ~ /^-D/) print "DEFINES\t" substr(a, 3)
      }
      print "PATH_PREFIX\t" pf
    }' "$1" | while IFS="$TAB" read -r k v; do
    case $k in
      (STD_C) [ -z "$v" ] || { echo "C_STANDARD$TAB$(key_value C_STANDARD "$v")"; echo "C_EXTENSIONS$TAB$(key_value C_EXTENSIONS "$v")"; } ;;
      (STD_CXX) [ -z "$v" ] || echo "CXX_STANDARD$TAB$(key_value CXX_STANDARD "$v")" ;;
      (PATH_I) v=$(rel "$2" "$v") && echo "INCLUDES$TAB$v" ;;
      (PATH_PREFIX) [ -z "$v" ] || v=$(rel "$2" "$v") || v="(outside) $v"; echo "PREFIX_HEADER$TAB$v" ;;
      (*) echo "$k$TAB$v" ;;
    esac
  done
}
# flags_disagree ROWS KEYS: each xcode row of ROWS (the table's format) that KEYS (flag_keys') lacks, each INCLUDES or
# DEFINES of KEYS no xcode row holds, and each other key KEYS gives that no xcode row names, but ARC or OBJC_WEAK OFF
# and an empty PREFIX_HEADER (what a table leaving the key out means); nothing when they agree.
flags_disagree() {
  awk -F'\t' '
    FNR == NR { got[$1 "\t" $2] = 1; if ($1 == "INCLUDES" || $1 == "DEFINES") list[$1 "\t" $2] = 1; else scalar[$1] = $2; next }
    $4 == "xcode" { named[$2] = 1; want[$2 "\t" $3] = 1; if (!(($2 "\t" $3) in got)) print "the table'"'"'s " $2 " " $3 " is not in the flags" }
    END {
      for (k in list) if (!(k in want)) print "the flags give " k ", which has no xcode row"
      for (k in scalar) {
        if (k in named) continue
        if ((k == "ARC" || k == "OBJC_WEAK") && scalar[k] == "OFF") continue
        if (k == "PREFIX_HEADER" && scalar[k] == "") continue
        print "the flags give " k " " scalar[k] ", which has no xcode row"
      }
    }' "$2" "$1"
}
# The flags layer's key map, on a target describe gives today: settings-objc's Arc and NoArc, against rows written
# here; a row one value off is seen.
lay settings-objc || flunk "could not lay out settings-objc"
for case in "Arc:ARC ON|OBJC_WEAK ON|C_STANDARD 11|C_EXTENSIONS ON|CXX_STANDARD c++14|OPTIMIZATION s|PREFIX_HEADER prefix.h" \
  "NoArc:ARC OFF|OBJC_WEAK OFF|C_STANDARD 11|C_EXTENSIONS ON|OPTIMIZATION s|PREFIX_HEADER prefix.h"; do
  tg=${case%%:*}
  echo "${case#*:}" | tr '|' '\n' | awk -v t="$tg" '{ print t "\t" $1 "\t" $2 "\txcode\tcontrol" }' >"$T/crows"
  rc=0
  # shellcheck disable=SC2086
  "$X" describe $DIRS --target "$tg" "$W/project.xcodeproj" >"$T/d.json" 2>"$T/err" || rc=$?
  if [ "$rc" != 0 ] || ! sh "$JC" <"$T/d.json" >"$T/flat"; then flunk "settings-objc $tg: describe exit $rc, $(cat "$T/err")"; continue; fi
  flag_keys "$T/flat" "$W" >"$T/keys"
  off=$(flags_disagree "$T/crows" "$T/keys")
  [ -z "$off" ] && pass "flags layer: settings-objc $tg agrees with its rows ($(wc -l <"$T/keys" | tr -d ' ') keys)" ||
    flunk "flags layer: settings-objc $tg: $off"
  if [ "$tg" = Arc ]; then
    sed 's/^Arc	OPTIMIZATION	s/Arc	OPTIMIZATION	3/' "$T/crows" >"$T/crows2"
    printf 'Arc\tDEFINES\tNOPE\txcode\tcontrol\n' >>"$T/crows2"
    off=$(flags_disagree "$T/crows2" "$T/keys")
    case $off in
      (*"OPTIMIZATION 3"*"DEFINES NOPE"* | *"DEFINES NOPE"*"OPTIMIZATION 3"*) pass "flags layer: a row one value off and a missing define are seen" ;;
      (*) flunk "flags layer: rows off are not seen: $off" ;;
    esac
  fi
done

# The census: tests/xcode/census.txt is exactly what scripts/xcode-census.sh prints of the 10 targets, and each
# target's first census line is describe's plain refusal, as first_line has it.
rc=0
limit 60 env DRYDOCK_XCODE_LIMIT_SCALE="${DRYDOCK_XCODE_LIMIT_SCALE:-1}" sh "$HERE/../../scripts/xcode-census.sh" "$X" "$FX" >"$T/census" 2>"$T/cerr" || rc=$?
if [ "$rc" != 0 ]; then flunk "scripts/xcode-census.sh: exit $rc, $(cat "$T/cerr")"
elif cmp -s "$T/census" "$HERE/census.txt"; then pass "tests/xcode/census.txt is what scripts/xcode-census.sh prints"
else flunk "tests/xcode/census.txt differs from what scripts/xcode-census.sh prints: $(diff "$HERE/census.txt" "$T/census" | head -3)"; fi
# Control: ColorPicker with ALWAYS_USE_SEPARATE_HEADERMAPS = YES makes another census, differing in its lines alone.
mkdir -p "$T/fxc" && for f in colorpicker-3.2.9 iterm2-3.0.15 iterm2-3.2.9; do cp -R "$FX/$f" "$T/fxc/$f" || exit 1; done
sed 's/ALWAYS_SEARCH_USER_PATHS = NO;/ALWAYS_USE_SEPARATE_HEADERMAPS = YES;/' "$FX/colorpicker-3.2.9/project.xcodeproj/project.pbxproj" \
  >"$T/fxc/colorpicker-3.2.9/project.xcodeproj/project.pbxproj" || exit 1
rc=0
limit 60 env DRYDOCK_XCODE_LIMIT_SCALE="${DRYDOCK_XCODE_LIMIT_SCALE:-1}" sh "$HERE/../../scripts/xcode-census.sh" "$X" "$T/fxc" >"$T/census2" 2>"$T/cerr" || rc=$?
if [ "$rc" = 0 ] && ! cmp -s "$T/census2" "$HERE/census.txt" &&
  [ "$(grep -v '^colorpicker-3.2.9	' "$T/census2")" = "$(grep -v '^colorpicker-3.2.9	' "$HERE/census.txt")" ]; then
  pass "control: ColorPicker with separate header maps changes its census lines and no others"
else flunk "control: the census of ColorPicker with ALWAYS_USE_SEPARATE_HEADERMAPS = YES: exit $rc, $(cat "$T/cerr")"; fi
nc=0
for fc in $FIXTURES; do
  f=${fc%%:*} c=${fc#*:}
  rm -rf "$T/w"; mkdir -p "$T/w"
  lay_skeleton "$FX/$f" "$T/w/$f" || { flunk "$f: could not lay it out"; continue; }
  W=$(cd -P "$T/w/$f" && pwd)
  for tg in $(grep -v '^#' "$FX/$f/iterm2-table.tsv" | cut -f1 | uniq); do
    rc=0
    # shellcheck disable=SC2086
    limit 60 "$X" describe --configuration "$c" --xcode 27 $DIRS --target "$tg" "$W/project.xcodeproj" \
      >/dev/null 2>"$T/err" || rc=$?
    plain=$(sed -e "s|$W|@PROJECT@|g" -e "s|$B|@BUILD@|g" -e "s|$S|@SDK@|g" -e "s|$D|@DEVELOPER@|g" "$T/err")
    line1=$(awk -F'\t' -v f="$f" -v t="$tg" '$1 == f && $2 == t { print $3; exit }' "$HERE/census.txt")
    if [ "$line1" = '(described)' ] && [ "$rc" = 0 ]; then nc=$((nc + 1))
    elif [ "$rc" = 1 ] && first_line "$plain" "$line1"; then nc=$((nc + 1))
    else flunk "$f $tg: describe exit $rc, '$plain', yet the census's line 1 is '$line1'"; fi
  done
done
[ "$nc" = 10 ] && pass "each of the 10 targets' census line 1 is its plain refusal, or (described) for one described" ||
  flunk "$nc of 10 census line 1s are the plain refusal"

# The switch point. Each target describe refuses has its refusal pinned here byte for byte; each it describes, pinned
# (described), is compared through flag_keys and flags_disagree, as the controls above are, against its table's rows.
HMAP='flags needs the header maps hmap cannot write'
MODEL="target iTerm2 compiles data model Model.xcdatamodeld: its current version Model.xcdatamodel is not a directory; no golden pins the headers it may generate in the header maps"
WALL="WARNING_CFLAGS = -Wall (project:Deployment): no golden shows where its arguments go beside CLANG_CXX_LIBRARY's -stdlib=libc++"
GMOD="WARNING_CFLAGS = -Wall (project:Deployment): no golden shows where its arguments go beside CLANG_ENABLE_MODULE_DEBUGGING's -gmodules"
cat >"$T/refusals" <<EOF
iterm2-3.0.15${TAB}iTerm2${TAB}drydock-xcode: target iTerm2, objective-c: $HMAP: $MODEL
iterm2-3.0.15${TAB}iTerm2Shared${TAB}(described)
iterm2-3.0.15${TAB}SSKeychain${TAB}(described)
iterm2-3.0.15${TAB}image_decoder${TAB}drydock-xcode: target image_decoder, objective-c: $GMOD
iterm2-3.2.9${TAB}iTerm2${TAB}(described)
iterm2-3.2.9${TAB}iTerm2Shared${TAB}drydock-xcode: target iTerm2Shared, objective-c++: WARNING_CFLAGS = -Wall -Wpartial-availability (target:Deployment): no golden shows where its arguments go beside CLANG_CXX_LIBRARY's -stdlib=libc++
iterm2-3.2.9${TAB}iTerm2SharedARC${TAB}drydock-xcode: target iTerm2SharedARC, objective-c++: $WALL
iterm2-3.2.9${TAB}SSKeychain${TAB}(described)
iterm2-3.2.9${TAB}image_decoder${TAB}drydock-xcode: target image_decoder, objective-c: $GMOD
colorpicker-3.2.9${TAB}ColorPicker${TAB}(described)
EOF
# Controls on a described target's own rows, iTerm2 3.2.9's iTerm2 (a sed command, then what the disagreement must
# name): a scalar one value off, an iterm2 define reclassed xcode, an xcode include dropped, each is seen.
FLAGS_MUTATIONS="s/^\\(iTerm2${TAB}OPTIMIZATION${TAB}\\)3/\\1s/|the table's OPTIMIZATION s is not in the flags
s/^\\(iTerm2${TAB}OBJC_WEAK${TAB}\\)ON/\\1OFF/|the table's OBJC_WEAK OFF is not in the flags
s/^\\(iTerm2${TAB}DEFINES${TAB}ITERM_NO_METAL${TAB}\\)iterm2/\\1xcode/|the table's DEFINES ITERM_NO_METAL is not in the flags
/^iTerm2${TAB}INCLUDES${TAB}ThirdParty${TAB}/d|the flags give INCLUDES${TAB}ThirdParty, which has no xcode row"
flags_controls() {
  _n=0 _m=0
  printf '%s\n' "$FLAGS_MUTATIONS" >"$T/fmutations"
  while IFS='|' read -r _sed _want; do
    _m=$((_m + 1))
    sed "$_sed" "$T/trows" >"$T/mtrows"
    if cmp -s "$T/trows" "$T/mtrows"; then flunk "flags control '$_sed' changes no row"; continue; fi
    _off=$(flags_disagree "$T/mtrows" "$T/keys")
    case $_off in (*"$_want"*) _n=$((_n + 1)) ;; (*) flunk "flags control '$_sed' is not seen as '$_want': $_off" ;; esac
  done <"$T/fmutations"
  [ "$_n" = "$_m" ] && pass "flags layer: $_n mutations of $f $tg's rows are each seen"
}
# Control on a described target's flags, iTerm2 3.2.9's SSKeychain, whose table has no OBJC_WEAK row: describe giving
# it -fobjc-weak in Objective-C as well is seen, a key the flags give with no xcode row.
weak_control() {
  { cat "$T/flat"; printf 'targets/0/flags/objective-c/9999/arg\t"-fobjc-weak"\n'
    printf 'targets/0/flags/objective-c/9999/setting\t"CLANG_ENABLE_OBJC_WEAK"\n'; } >"$T/mflat"
  flag_keys "$T/mflat" "$W" >"$T/mkeys"
  _off=$(flags_disagree "$T/trows" "$T/mkeys")
  if ! grep -q "^$tg${TAB}OBJC_WEAK${TAB}" "$T/trows" && grep -qxF "OBJC_WEAK${TAB}OFF" "$T/keys" &&
    [ "$_off" = "the flags give OBJC_WEAK ON, which has no xcode row" ]; then
    pass "flags layer: -fobjc-weak added to $f $tg's flags, which its table leaves out, is seen"
  else flunk "flags layer: -fobjc-weak added to $f $tg's flags is not seen alone: '$_off'"; fi
}
ND=5
nr=0 nd=0
for fc in $FIXTURES; do
  f=${fc%%:*} c=${fc#*:}
  rm -rf "$T/w"; mkdir -p "$T/w"
  lay_skeleton "$FX/$f" "$T/w/$f" || { flunk "$f: could not lay it out"; continue; }
  W=$(cd -P "$T/w/$f" && pwd)
  for tg in $(grep -v '^#' "$FX/$f/iterm2-table.tsv" | cut -f1 | uniq); do
    want=$(awk -F'\t' -v f="$f" -v t="$tg" '$1 == f && $2 == t { print $3 }' "$T/refusals")
    [ -n "$want" ] || { flunk "$f $tg: no refusal pinned"; continue; }
    rc=0
    # shellcheck disable=SC2086
    limit 60 "$X" describe --configuration "$c" --xcode 27 $DIRS --target "$tg" "$W/project.xcodeproj" \
      >"$T/raw" 2>"$T/err" || rc=$?
    got=$(sed -e "s|$W|@PROJECT@|g" -e "s|$B|@BUILD@|g" -e "s|$S|@SDK@|g" -e "s|$D|@DEVELOPER@|g" "$T/err")
    if [ "$want" = '(described)' ]; then
      if [ "$rc" != 0 ] || ! sh "$JC" <"$T/raw" >"$T/flat"; then
        flunk "$f $tg: pinned (described), yet describe exit $rc, '$got'"; continue
      fi
      langs=$(cut -f1 "$T/flat" | sed -n 's|^targets/0/flags/\([^/]*\)/.*|\1|p' | sort -u | tr '\n' ' ')
      awk -F'\t' -v t="$tg" -v langs=" $langs" '
        !/^#/ && $1 == t {
          if ($2 == "CXX_STANDARD" && langs !~ / (c\+\+|objective-c\+\+) /) next
          if (($2 == "C_STANDARD" || $2 == "C_EXTENSIONS") && langs !~ / (c|objective-c) /) next
          print
        }' "$FX/$f/iterm2-table.tsv" >"$T/trows"
      flag_keys "$T/flat" "$W" >"$T/keys"
      off=$(flags_disagree "$T/trows" "$T/keys")
      if [ -z "$off" ] && [ "$(wc -l <"$T/keys")" -ge 5 ]; then nr=$((nr + 1)); nd=$((nd + 1))
        pass "flags layer: $f $tg, described, agrees with its table ($(grep -c xcode "$T/trows") xcode rows)"
      else flunk "flags layer: $f $tg: $off"; fi
      [ "$f $tg" != "iterm2-3.2.9 iTerm2" ] || flags_controls
      [ "$f $tg" != "iterm2-3.2.9 SSKeychain" ] || weak_control
      continue
    fi
    if [ "$rc" = 1 ] && [ ! -s "$T/raw" ] && [ "$got" = "$want" ]; then nr=$((nr + 1))
    else flunk "$f $tg: describe exit $rc, $(wc -c <"$T/raw" | tr -d ' ') bytes, '$got', not the pinned refusal"; fi
  done
done
[ "$nr" = 10 ] && [ "$nd" = "$ND" ] &&
  pass "describe refuses or describes all 10 targets as pinned: $nd compared with their tables by the flags layer, $((nr - nd)) stay refused" ||
  flunk "$nr of 10 targets as pinned ($nd compared with their tables, $ND wanted; $((nr - nd)) refused)"

echo "iterm2_tables_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: iterm2_tables_test.sh'
