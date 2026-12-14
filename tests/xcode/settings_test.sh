#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode settings on the committed settings fixtures and the three real
#   projects (laid out as their skeletons), and on projects generated here; with DRYDOCK_XCODE_GMALLOC=1 under macOS
#   guard malloc, SKIP (77) without it
# spec: drydock-xcode settings [--configuration C] [--sdk S] [--arch A] [--xcode N] [--build-dir D] [--sdk-path P]
#   [--developer-dir D] --target T PROJECT.xcodeproj prints NAME = value per setting, sorted bytewise, as the body of
#   Xcode 27.2's -showBuildSettings: for every fixture, target and configuration with a golden.settings.T.C.txt,
#   every key some level sets (the target's and the project's configuration, and each one's .xcconfig) is printed,
#   nothing else but the built-ins and Xcode's defaults and rules (src/xcode/defaults_27.h; defaults_test.sh), and
#   each printed line equals the golden's line for that key, the host paths given for @PROJECT@, @BUILD@, @SDK@ and
#   @DEVELOPER@, with no key skipped. Without --arch no [arch=...] condition
#   applies, as -showBuildSettings does. Refused, exit 1 and nothing printed, naming the setting and where it was
#   set: a reference cycle, an unknown operator, an .xcconfig include cycle or escape or byte not UTF-8, a condition no golden pins,
#   and a value that needs --build-dir, --sdk-path or --developer-dir when it was not given. Usage errors exit 2.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
LC_ALL=C; export LC_ALL
HERE=$(cd "$(dirname "$0")" && pwd)
FX=$HERE/fixtures
. "$HERE/lib/skeleton.sh"
. "$HERE/lib/chain.sh"
. "$HERE/lib/pending.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-settings.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
T=$(cd -P "$T" && pwd) || exit 1
. "$HERE/lib/gmalloc.sh"
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

B=$T/b S=$T/s D=$T/d B0=$T/b
BUILTINS='PROJECT_DIR SRCROOT SOURCE_ROOT PROJECT_NAME PROJECT_FILE_PATH TARGET_NAME TARGETNAME PRODUCT_NAME
CONFIGURATION PLATFORM_NAME CURRENT_ARCH ARCHS SDKROOT SDK_DIR SYMROOT OBJROOT BUILT_PRODUCTS_DIR
CONFIGURATION_BUILD_DIR TARGET_BUILD_DIR PROJECT_TEMP_DIR TARGET_TEMP_DIR DERIVED_FILE_DIR DERIVED_FILES_DIR
DEVELOPER_DIR'

# The names Xcode's defaults table and rules give, which settings prints with no level setting them.
sed -n '/^static const XdEntry kDefaults27\[\]/,/^};/s/^    {"\([A-Za-z0-9_]*\)", .*/\1/p' "$HERE/../../src/xcode/defaults_27.h" >"$T/defaults"
printf '%s\n' ARCHS_STANDARD GCC_VERSION HEADER_SEARCH_PATHS FRAMEWORK_SEARCH_PATHS LIBRARY_SEARCH_PATHS IS_UNOPTIMIZED_BUILD >>"$T/defaults"
[ "$(wc -l <"$T/defaults")" -ge 300 ] || { echo "FAIL src/xcode/defaults_27.h names too few defaults"; exit 1; }

# A line with the four host paths made tokens again, longest first.
tokens() {  # W
  awk -v w="$1" -v b="$B" -v s="$S" -v d="$D" '
    function rep(str, from, to,   out, i) {
      out = ""
      while ((i = index(str, from)) > 0) { out = out substr(str, 1, i - 1) to; str = substr(str, i + length(from)) }
      return out str
    }
    { print rep(rep(rep(rep($0, w, "@PROJECT@"), b, "@BUILD@"), s, "@SDK@"), d, "@DEVELOPER@") }'
}

# The keys the levels of target T's configuration C set, read from plist-dump and xcconfig-dump, not from settings:
# the buildSettings keys of the target's and the project's configuration C, conditions dropped, and the names each
# one's baseConfigurationReference assigns.
level_keys() {  # W T C
  "$X" plist-dump "$1/project.xcodeproj/project.pbxproj" >"$T/dump" || return 1
  awk -F'\t' -v tn="$2" -v cn="$3" '
    $1 == "rootObject" { root = $3; next }
    {
      n = split($1, p, "/")
      if (p[1] != "objects") next
      id = p[2]
      if (n == 3 && p[3] == "name") name[id] = $3
      if (n == 3 && p[3] == "buildConfigurationList") bcl[id] = $3
      if (n == 3 && p[3] == "baseConfigurationReference") base[id] = $3
      if (n == 3 && p[3] == "path") path[id] = $3
      if (n == 4 && p[3] == "buildConfigurations") cfgs[id] = cfgs[id] " " $3
      if (n == 4 && p[3] == "targets") targets[id] = targets[id] " " $3
      if (n >= 4 && p[3] == "buildSettings") { k = p[4]; sub(/\[.*/, "", k); keys[id] = keys[id] " " k }
    }
    function config(list,   m, c, i) {
      m = split(cfgs[list], c, " ")
      for (i = 1; i <= m; i++) if (name[c[i]] == cn) return c[i]
      return ""
    }
    function show(cfg,   m, k, i) {
      m = split(keys[cfg], k, " ")
      for (i = 1; i <= m; i++) print k[i]
      if (cfg in base) print "XCCONFIG " path[base[cfg]]
    }
    END {
      m = split(targets[root], t, " ")
      for (i = 1; i <= m; i++) if (name[t[i]] == tn) tid = t[i]
      show(config(bcl[tid])); show(config(bcl[root]))
    }' "$T/dump" >"$T/keys.raw" || return 1
  : >"$T/keys"
  while IFS= read -r k; do
    case $k in
      ("XCCONFIG "*)
        f=$(find "$1" -name "${k#XCCONFIG }" -type f)
        [ -n "$f" ] && [ "$(printf '%s\n' "$f" | wc -l)" -eq 1 ] || return 1
        "$X" xcconfig-dump "$f" --root "$1" | cut -f2 >>"$T/keys" || return 1 ;;
      (*) printf '%s\n' "$k" >>"$T/keys" ;;
    esac
  done <"$T/keys.raw"
  sort -u "$T/keys" -o "$T/keys"
}

# typed TYPE: the names Xcode's defaults give a target of product TYPE otherwise than the table, or beside it
# (src/xcode/defaults_27.h's kTyped27_ of TYPE), one per line.
typed() {
  _sfx=$(printf '%s\n' "${1#com.apple.product-type.}" | tr -c 'A-Za-z0-9\n' _)
  sed -n "/^static const XdEntry kTyped27_$_sfx\[\]/,/^};/s/^    {\"\([A-Za-z0-9_]*\)\", .*/\1/p" \
    "$HERE/../../src/xcode/defaults_27.h"
}
[ "$(typed com.apple.product-type.bundle.unit-test | grep -c .)" -ge 4 ] &&
  [ -z "$(typed com.apple.product-type.library.static)" ] ||
  { echo "FAIL typed does not read src/xcode/defaults_27.h's typed defaults"; exit 1; }

# compare OUT GOLDEN: every key of $T/keys that GOLDEN prints with a value is in OUT (Xcode prints no empty value,
# nor one whose only assignments' conditions do not apply), OUT holds those, the built-ins and Xcode's defaults
# (the table's, and those of the target's product type) only, and each OUT line equals GOLDEN's line for its key. Sets cmp_bad (a description, empty when it holds) and
# cmp_n (lines compared).
compare() {
  cmp_bad= cmp_n=0
  while IFS= read -r k; do
    grep -q "^$k = ." "$2" || continue
    grep -q "^$k = " "$1" || { cmp_bad="$cmp_bad; $k is set but not printed"; }
  done <"$T/keys"
  for k in $BUILTINS; do
    grep -q "^$k = " "$1" || cmp_bad="$cmp_bad; the built-in $k is not printed"
  done
  _known=" $(cat "$T/keys" "$T/defaults" | tr '\n' ' ') $(typed "$(sed -n 's/^PRODUCT_TYPE = //p' "$2")" | tr '\n' ' ') $(echo $BUILTINS) "
  while IFS= read -r line; do
    k=${line%% = *}
    case $_known in
      (*" $k "*) ;;
      (*) cmp_bad="$cmp_bad; prints $k, which no level sets and is no built-in or default"; continue ;;
    esac
    want=$(grep "^$k = " "$2")
    if [ "$want" = "$line" ]; then cmp_n=$((cmp_n + 1))
    else cmp_bad="$cmp_bad; '$line' is not the golden's '$want'"; fi
  done <"$1"
}

# lay NAME: the fixture copied (or laid out as its skeleton) to $T/w/NAME; W its real path.
lay() {
  if [ -f "$FX/$1/skeleton.txt" ]; then
    rm -rf "$T/w/$1" && mkdir -p "$T/w" && lay_skeleton "$FX/$1" "$T/w/$1" || return 1
    B=$B0 W=$(cd -P "$T/w/$1" && pwd)
  else lay_copy "$1"; fi
}
run() {  # W ARGS...: rc, $T/out (tokens), $T/err
  _w=$1; shift
  rc=0
  limit 20 "$X" settings "$@" >"$T/raw" 2>"$T/err" || rc=$?
  tokens "$_w" <"$T/raw" >"$T/out"
}

# Goldens: every fixture with one.
n=0 lines=0 ident=0
for d in "$FX"/*/; do
  name=$(basename "$d")
  pending "$name" && continue
  [ -f "$d/capture.txt" ] || continue
  kind=$(sed -n 's/^kind //p' "$d/capture.txt")
  [ "$kind" = refuse ] && continue
  lay "$name" || { flunk "$name: could not lay it out"; continue; }
  xc=
  case $name in (settings-*) ;; (*) xc='--xcode 27' ;; esac
  configs "$name" >"$T/configs"
  while IFS= read -r c; do
    while IFS= read -r t || [ -n "$t" ]; do
      g=$d/golden.settings.$t.$c.txt
      [ -f "$g" ] || { flunk "$name: no golden for $t $c"; continue; }
      n=$((n + 1))
      # shellcheck disable=SC2086
      run "$W" --configuration "$c" $xc --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" \
        "$W/project.xcodeproj"
      if [ "$rc" != 0 ]; then flunk "$name $t $c: exit $rc, $(cat "$T/err")"; continue; fi
      # A target with no refusal: --all-refusals changes nothing, stdout, stderr or exit.
      cp "$T/raw" "$T/raw0" && cp "$T/err" "$T/err0" || exit 1
      # shellcheck disable=SC2086
      run "$W" --all-refusals --configuration "$c" $xc --build-dir "$B" --sdk-path "$S" --developer-dir "$D" \
        --target "$t" "$W/project.xcodeproj"
      if [ "$rc" = 0 ] && cmp -s "$T/raw" "$T/raw0" && cmp -s "$T/err" "$T/err0"; then ident=$((ident + 1))
      else flunk "$name $t $c: --all-refusals exits $rc or prints otherwise, $(cut -c1-300 "$T/err")"; fi
      run "$W" --configuration "$c" $xc --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" \
        "$W/project.xcodeproj"
      if ! level_keys "$W" "$t" "$c"; then flunk "$name $t $c: could not read its levels' keys"; continue; fi
      compare "$T/out" "$g"
      if [ -n "$cmp_bad" ]; then flunk "$name $t $c:$(printf '%s' "$cmp_bad" | cut -c1-600)"
      else lines=$((lines + cmp_n)); fi
      sort -c "$T/out" 2>/dev/null || flunk "$name $t $c: not sorted bytewise"
    done <"$d/targets.txt"
  done <"$T/configs"
done
[ "$ident" = "$n" ] && pass "$ident targets and configurations: --all-refusals prints the same, exit 0" ||
  flunk "--all-refusals matched the plain run for $ident of $n"
[ "$n" -ge 30 ] && pass "$n targets and configurations: every key their levels set is printed, and $lines lines equal the golden's" \
  || flunk "only $n targets and configurations compared (want 30 or more)"

# capture.txt's configurations and overrides, as the comparisons above read them: a `configuration` line is one name,
# spaces and all; `configurations` names several; an override is laid at the project's level, where no level of the
# fixture assigns it, and refused where one does.
[ "$(configs settings-config-space)" = 'R -DEVIL=1' ] &&
  [ "$(configs settings-debug-override | tr '\n' ' ')" = 'Debug Release ' ] &&
  [ "$(overrides settings-debug-override)" = ARCHS=x86_64 ] && [ -z "$(overrides settings-debug)" ] &&
  pass "configs and overrides read capture.txt's configuration, configurations and override lines" ||
  flunk "configs or overrides: $(configs settings-config-space) / $(configs settings-debug-override | tr '\n' ' ') / $(overrides settings-debug-override)"
lay settings-debug-override
run "$W" --configuration Release --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
run "$W" --origins --configuration Release --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib \
  "$W/project.xcodeproj"
grep -qxF "$(printf 'ARCHS\tproject:Release\tx86_64')" "$T/out" &&
  pass "settings-debug-override is laid with its override, ARCHS=x86_64, at the project's level" ||
  flunk "settings-debug-override laid without its override: exit $rc, $(grep '^ARCHS	' "$T/out") $(cut -c1-200 "$T/err")"
mkdir -p "$T/fxo/ov" && cp -R "$FX/settings-debug-override/." "$T/fxo/ov/" || exit 1
sed 's/ONLY_ACTIVE_ARCH = YES;/ONLY_ACTIVE_ARCH = YES; ARCHS = arm64;/' "$FX/settings-debug-override/project.xcodeproj/project.pbxproj" \
  >"$T/fxo/ov/project.xcodeproj/project.pbxproj" || exit 1
(FX=$T/fxo; lay_copy ov) 2>"$T/oerr" && flunk "an override of a name a level assigns is laid" ||
  { grep -q 'ov assigns ARCHS' "$T/oerr" && pass "an override of a name a level assigns is not laid, as no level stands for it" ||
    flunk "an override of a name a level assigns: $(cat "$T/oerr")"; }

# Positive controls: a golden with one compared value changed, and keys with one more set than printed, fail.
lay settings-levels
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
level_keys "$W" Lib Release
sed 's/^LEVEL_SHADOWED = target$/LEVEL_SHADOWED = target-xcconfig/' "$FX/settings-levels/golden.settings.Lib.Release.txt" >"$T/off"
compare "$T/out" "$T/off"
case $cmp_bad in (*LEVEL_SHADOWED*) pass "a golden one value off is seen" ;; (*) flunk "a golden one value off still matches" ;; esac
grep -v '^LEVEL_TARGET = ' "$T/out" >"$T/out2"
compare "$T/out2" "$FX/settings-levels/golden.settings.Lib.Release.txt"
case $cmp_bad in (*"LEVEL_TARGET is set but not printed"*) pass "a set key not printed is seen" ;; (*) flunk "a set key not printed is not seen" ;; esac
printf 'EXTRA = 1\n' >>"$T/out2"
compare "$T/out2" "$FX/settings-levels/golden.settings.Lib.Release.txt"
case $cmp_bad in (*"prints EXTRA"*) pass "a key neither set nor built in is seen" ;; (*) flunk "a key neither set nor built in is not seen" ;; esac

# Values asserted by name: the levels, $(inherited) at the bottom (Xcode keeps the space), and the conditions.
has() {  # WHAT LINE...: each LINE is in $T/out
  _what=$1; shift
  for _l in "$@"; do
    grep -qxF -e "$_l" "$T/out" || { flunk "$_what: no line '$_l' (exit $rc, $(cat "$T/err"))"; return; }
  done
  pass "$_what"
}
has "levels: the target's configuration wins, then its .xcconfig, then the project's" 'LEVEL_SHADOWED = target' \
  'LEVEL_TARGET_XCCONFIG = target-xcconfig' 'LEVEL_PROJECT_XCCONFIG = project-xcconfig' 'LEVEL_NONE_SEEN = []'
lay settings-space-in-path
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
has "a list joins its elements verbatim, a quoted one quoted and a spaced one not" \
  'HEADER_SEARCH_PATHS = @BUILD@/Release/include "@PROJECT@/My Dir" @PROJECT@/Split Dir other'
level_keys "$W" Lib Release
sed 's|"@PROJECT@/My Dir"|@PROJECT@/My Dir|' "$FX/settings-space-in-path/golden.settings.Lib.Release.txt" >"$T/off"
compare "$T/out" "$T/off"
case $cmp_bad in (*HEADER_SEARCH_PATHS*) pass "a search path's join one quote off is seen" ;; (*) flunk "a search path one quote off still matches" ;; esac
lay settings-inherited-bottom
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
has "\$(inherited) with nothing below is empty, its space kept" 'OTHER_CFLAGS =  -DX'
lay settings-conditions
cond() {  # WHAT CONFIG ARCH SDK LINE...
  _cw=$1 _c=$2 _a=$3 _s=$4; shift 4
  _args="--configuration $_c"
  [ -z "$_a" ] || _args="$_args --arch $_a"
  [ -z "$_s" ] || _args="$_args --sdk $_s"
  # shellcheck disable=SC2086
  run "$W" $_args --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
  has "$_cw" "$@"
}
cond "no --arch: no arch condition applies, as -showBuildSettings" Release '' '' 'OTHER_CFLAGS = -DBASE' \
  'COND_ARCH = none' 'CURRENT_ARCH = undefined_arch' 'COND_SDK = macosx' 'COND_CONFIG = other' \
  'GCC_PREPROCESSOR_DEFINITIONS = SDK_MACOSX=1'
cond "config=Debug applies in Debug" Debug '' '' 'COND_CONFIG = debug' 'CONFIGURATION = Debug'
cond "--arch x86_64: the x86_64 assignment, not arm64's" Release x86_64 '' 'OTHER_CFLAGS = -DBASE -DX86' \
  'COND_ARCH = x86_64' 'CURRENT_ARCH = x86_64'
cond "--arch arm64: the arm64 assignment" Release arm64 '' 'OTHER_CFLAGS = -DBASE -DARM' 'COND_ARCH = arm64'
cond "--arch i386: neither, so the unconditional one" Release i386 '' 'OTHER_CFLAGS = -DBASE' 'COND_ARCH = none'
cond "--sdk macosx matches sdk=macosx*" Release '' macosx 'COND_SDK = macosx'

# Refusals: exit 1, nothing printed, stderr naming each WORD.
refused() {  # WHAT W WORDS... -- ARGS...
  _what=$1 _w=$2; shift 2
  _words=
  while [ "$1" != -- ]; do _words="$_words
$1"; shift; done
  shift
  run "$_w" "$@"
  if [ "$rc" != 1 ] || [ -s "$T/raw" ]; then flunk "$_what: exit $rc, $(wc -c <"$T/raw") bytes printed, $(cut -c1-300 "$T/err")"; return; fi
  _ok=1
  while IFS= read -r _x; do
    [ -n "$_x" ] || continue
    case $(cat "$T/err") in (*"$_x"*) ;; (*) _ok=0 ;; esac
  done <<EOF
$_words
EOF
  [ "$_ok" = 1 ] && pass "refuses $_what: $(cut -c1-200 "$T/err")" || flunk "$_what: stderr does not name all of$_words: $(cat "$T/err")"
  census_first "$_what" "$_w" "$@"
}
# census_first WHAT W ARGS...: --all-refusals exits 1, prints nothing on stdout, and its first line is the plain run's
# refusal ($T/err, from the run just made), then the settings refused through it, if any; $T/cerr holds its lines.
census_first() {
  _cw=$1 _cwd=$2; shift 2
  cp "$T/err" "$T/err0" || exit 1
  run "$_cwd" --all-refusals "$@"
  cp "$T/err" "$T/cerr" || exit 1
  _first=$(sed -n 1p "$T/cerr")
  case $_first in
    ("$(cat "$T/err0")"' (also refused through it: '*')') _first=$(cat "$T/err0") ;;
  esac
  if [ "$rc" = 1 ] && [ ! -s "$T/raw" ] && [ "$_first" = "$(cat "$T/err0")" ]; then
    pass "--all-refusals, $_cw: line 1 is the plain run's refusal"
  else flunk "--all-refusals, $_cw: exit $rc, $(wc -c <"$T/raw") bytes printed, line 1 $(sed -n 1p "$T/cerr" | cut -c1-200), not $(cut -c1-200 "$T/err0")"; fi
}
lay settings-reference-cycle
refused "a reference cycle" "$W" CYCLE_A CYCLE_B target:Release cycle -- --build-dir "$B" --target Lib "$W/project.xcodeproj"
lay settings-unknown-operator
refused "an unknown operator" "$W" UNKNOWN_OP target:Release frobnicate -- --target Lib "$W/project.xcodeproj"
lay settings-include-cycle
refused "an .xcconfig include cycle" "$W" 'b.xcconfig:1: include cycle' target-xcconfig -- --target Lib "$W/project.xcodeproj"
lay settings-include-escapes
refused "an .xcconfig include that leaves the project" "$W" 'inside.xcconfig:3' 'leaves the project' -- \
  --target Lib "$W/project.xcodeproj"

# Projects generated from settings-inherited-bottom: its target's OTHER_CFLAGS line replaced by LINES.
gen() {  # LINES (pbxproj text, \n-separated): $T/w/gen, W
  lay settings-inherited-bottom
  awk -v lines="$1" '/OTHER_CFLAGS = "\$\(inherited\) -DX";/ { n = split(lines, l, "\\\\n"); for (i = 1; i <= n; i++) print "\t\t\t\t" l[i]; next } { print }' \
    "$FX/settings-inherited-bottom/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
}
gen 'SELF = "$(SELF)";'
refused "a setting that refers to itself" "$W" SELF target:Release cycle -- --target Lib "$W/project.xcodeproj"
gen 'A = "x$(B)";\nB = "$(C)";\nC = "$(A)";'
refused "a cycle of three" "$W" target:Release cycle A B C -- --target Lib "$W/project.xcodeproj"

# The census: every refusal, one line per root, a setting referring to a refused one named on its root's line.
census() {  # WHAT LINES: --all-refusals on $W's Lib gives LINES lines, the first the plain run's; $T/cerr
  run "$W" --target Lib "$W/project.xcodeproj"
  census_first "$1" "$W" --target Lib "$W/project.xcodeproj"
  [ "$(wc -l <"$T/cerr" | tr -d ' ')" = "$2" ] || flunk "$1: $(wc -l <"$T/cerr" | tr -d ' ') lines, not $2: $(cat "$T/cerr")"
}
cline() {  # WHAT N TEXT: line N of $T/cerr holds TEXT
  case $(sed -n "$2p" "$T/cerr") in (*"$3"*) pass "$1" ;; (*) flunk "$1: line $2 is $(sed -n "$2p" "$T/cerr")" ;; esac
}
gen 'A = "$(TARGET_NAME:frob)";\nB = "$(C)";\nC = "$(B)";'
census "an unknown operator and a reference cycle" 2
# In the order the plain run meets them, so that its refusal is the first.
cline "the cycle, once, met first" 1 'target Lib: a reference cycle: C (target:Release) -> B (target:Release) -> C'
cline "then the unknown operator" 2 'target Lib: A (target:Release): $(TARGET_NAME:frob): drydock does not know the operator frob'
gen 'BADOP = "$(TARGET_NAME:frob)";\nX = "$(BADOP)";'
census "a setting referring to a refused one" 1
case $(cat "$T/cerr") in
  (*'BADOP (target:Release): $(TARGET_NAME:frob): drydock does not know the operator frob (also refused through it: X)')
    pass "it is named on its root's line: $(cat "$T/cerr")" ;;
  (*) flunk "a dependant: $(cat "$T/cerr")" ;;
esac
gen '"C1[foo=bar]" = x;\nY = "$(C1)";\nD1 = "$X";'
census "a condition refused as the levels are read, and a value refused as it is expanded" 2
grep -q 'C1\[foo=bar\].*(also refused through it: Y)$' "$T/cerr" && grep -q 'D1 (target:Release)' "$T/cerr" &&
  pass "both are listed, Y through C1" || flunk "a condition and a value: $(cat "$T/cerr")"
gen 'NEEDS_BUILD = "$(BUILT_PRODUCTS_DIR)/x";\nNB2 = "$(NEEDS_BUILD)";\nNB3 = "$(SYMROOT)";'
census "two settings needing --build-dir, and one through the first" 2
grep -q 'NEEDS_BUILD.*--build-dir.*(also refused through it: NB2)$' "$T/cerr" && grep -q 'NB3 (target:Release).*--build-dir' "$T/cerr" &&
  ! grep -q -e '^drydock-xcode: target Lib: BUILT_PRODUCTS_DIR' -e 'through it: .*BUILT_PRODUCTS_DIR' "$T/cerr" &&
  pass "each is its own root; the built-ins they need are left out, not refused" || flunk "settings needing --build-dir: $(cat "$T/cerr")"
lay settings-include-cycle
census "an .xcconfig refused stops the census" 1

# Doubling 40 deep: each value twice the one before, 2^40 bytes at the end. Capped, fast, by the output cap.
dbl='A0 = x;'
i=1
while [ "$i" -le 40 ]; do dbl="$dbl\\nA$i = \"\$(A$((i - 1)))\$(A$((i - 1)))\";"; i=$((i + 1)); done
gen "$dbl"
rc=0
limit 10 env DRYDOCK_XCODE_OUTPUT_CAP=1000000 "$X" settings --target Lib "$W/project.xcodeproj" >"$T/raw" 2>"$T/err" || rc=$?
case $rc:$(cat "$T/err") in
  (1:*"more than 1000000 bytes"*) [ -s "$T/raw" ] && flunk "doubling: printed" || pass "doubling 40 deep is refused at a lowered cap: $(cat "$T/err")" ;;
  (*) flunk "doubling 40 deep, cap 1000000: exit $rc (142 is the time limit), $(cut -c1-300 "$T/err")" ;;
esac
rc=0
limit 10 "$X" settings --target Lib "$W/project.xcodeproj" >"$T/raw" 2>"$T/err" || rc=$?
case $rc:$(cat "$T/err") in
  (1:*"more than 268435456 bytes"*) [ -s "$T/raw" ] && flunk "doubling: printed" || pass "doubling 40 deep is refused at the real cap, fast" ;;
  (*) flunk "doubling 40 deep: exit $rc (142 is the time limit), $(cut -c1-300 "$T/err")" ;;
esac
# A chain of 256 settings, each referring to the next (R255 to R0), resolves; 257 are refused by the limit on
# settings referring to settings, naming the first.
chainrefs() {  # N
  _c='R0 = end;' _i=1
  while [ "$_i" -le "$1" ]; do _c="$_c\\nR$_i = \"\$(R$((_i - 1)))\";"; _i=$((_i + 1)); done
  gen "$_c"
}
chainrefs 255
run "$W" --target Lib "$W/project.xcodeproj"
has "references 256 deep resolve" 'R255 = end'
chainrefs 256
refused "references 257 deep" "$W" R256 'deeper than 256' -- --target Lib "$W/project.xcodeproj"
# A reference to an empty value at the start of a value, through an operator, so nothing is added: empty, not printed.
gen 'EMPTY_B = "";\nUSES_EMPTY = "$(EMPTY_B:lower)";\nUSES_EMPTY2 = "$(EMPTY_B:lower) x";'
run "$W" --target Lib "$W/project.xcodeproj"
[ "$rc" = 0 ] && ! grep -q -e '^USES_EMPTY = ' -e '^EMPTY_B = ' "$T/out" && grep -qxF 'USES_EMPTY2 =  x' "$T/out" &&
  pass "a reference to an empty value, first in a value, adds nothing" ||
  flunk "a reference to an empty value: exit $rc, $(grep -e EMPTY "$T/out") $(cat "$T/err")"
# Within one value, references nest in references, $(Z$(Z...$(R)...)); each nesting is a frame of expansion, as is
# each setting referred to, and the frames together are limited, so 250 settings each nesting 62 deep (250 x 64
# frames, a crash on an 8 MB stack before the limit) are refused naming a setting, not a SIGSEGV (139).
awk 'BEGIN {
  printf "R0 = end;"
  for (k = 1; k <= 250; k++) {
    v = "$(R" (k - 1) ")"
    for (j = 0; j < 62; j++) v = "$(Z" v ")"
    printf "\\nR%d = \"%s\";", k, v
  }
}' >"$T/nested"
gen "$(cat "$T/nested")"
rc=0
limit 10 "$X" settings --target Lib "$W/project.xcodeproj" >"$T/raw" 2>"$T/err" || rc=$?
case $rc:$(cat "$T/err") in
  (1:*"R"[0-9]*"(target:Release)"*"go deeper than 1024 in all"*)
    [ -s "$T/raw" ] && flunk "nesting in values: printed" || pass "references nested in values 250 x 64 deep are refused: $(cut -c1-120 "$T/err")..." ;;
  (*) flunk "references nested in values 250 x 64 deep: exit $rc (139 a crash, 142 the time limit), $(cut -c1-300 "$T/err")" ;;
esac
# Its control: the same nesting 12 settings deep resolves (each to nothing: Z... is set by nothing).
awk 'BEGIN {
  printf "R0 = end;"
  for (k = 1; k <= 12; k++) {
    v = "$(R" (k - 1) ")"
    for (j = 0; j < 62; j++) v = "$(Z" v ")"
    printf "\\nR%d = \"%s\";", k, v
  }
}' >"$T/nested"
gen "$(cat "$T/nested")"
run "$W" --target Lib "$W/project.xcodeproj"
[ "$rc" = 0 ] && pass "references nested in values 12 x 64 deep resolve, each to nothing" || flunk "12 x 64 deep: exit $rc, $(cut -c1-300 "$T/err")"

# Hostile values, generated: each exits 0 or 1 under the time limit, never crashes, and prints at most the cap
# (CAP; empty, the real one), nothing when it refuses. WANT is the exit and stderr, as a case pattern.
hostile() {  # WHAT CAP WANT ARGS...
  _what=$1 _cap=$2 _want=$3; shift 3
  rc=0
  limit 20 env DRYDOCK_XCODE_OUTPUT_CAP=$_cap "$X" settings "$@" >"$T/raw" 2>"$T/err" || rc=$?
  _n=$(wc -c <"$T/raw" | tr -d ' ')
  case $rc in
    (0) [ "$_n" -le "${_cap:-268435456}" ] || { flunk "$_what: $_n bytes printed, past the cap ${_cap:-268435456}"; return; } ;;
    (1) [ "$_n" = 0 ] || { flunk "$_what: refused, but printed $_n bytes"; return; } ;;
    (*) flunk "$_what: exit $rc (142 is the time limit, past 128 a signal), $(cut -c1-200 "$T/err")"; return ;;
  esac
  # shellcheck disable=SC2254
  case $rc:$(cat "$T/err") in
    ($_want) pass "$_what: exit $rc, $_n bytes${_cap:+ (cap $_cap)}$(cut -c1-140 "$T/err" | sed 's/^./, &/')" ;;
    (*) flunk "$_what: exit $rc, not $_want: $(cut -c1-300 "$T/err")" ;;
  esac
}
# xc FILE...: settings-xcconfig laid out, its target's .xcconfig with the lines of each FILE added (not in a pipeline,
# whose subshell would lose W).
xc() {
  lay settings-xcconfig
  cat "$FX/settings-xcconfig/config/target.xcconfig" "$@" >"$W/config/target.xcconfig"
}
XO="--build-dir $B --sdk-path $S --developer-dir $D --target Lib"
awk 'BEGIN { for (i = 1; i <= 10000; i++) printf "K%d = v%d\n", i, i }' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "an .xcconfig of 10,000 more keys" '' '0:' $XO "$W/project.xcodeproj"
[ "$(grep -c '^K[0-9]* = v[0-9]*$' "$T/raw")" = 10000 ] && pass "all 10,000 printed" || flunk "10,000 keys: $(grep -c '^K' "$T/raw") printed"
# shellcheck disable=SC2086
hostile "an .xcconfig of 10,000 more keys, a cap of 100000" 100000 '1:*more than 100000 bytes*' $XO "$W/project.xcodeproj"
awk 'BEGIN { s = "x"; while (length(s) < 1048576) s = s s; printf "BIG = %s\n", s }' >"$T/big"
xc "$T/big"
# shellcheck disable=SC2086
hostile "a value of a megabyte in an .xcconfig" '' '0:' $XO "$W/project.xcodeproj"
[ "$(grep '^BIG = ' "$T/raw" | wc -c | tr -d ' ')" = $((6 + 1048576 + 1)) ] && pass "the megabyte printed whole" ||
  flunk "a megabyte: $(grep '^BIG = ' "$T/raw" | wc -c) bytes of BIG printed"
# shellcheck disable=SC2086
hostile "a value of a megabyte, a cap of 1000000" 1000000 '1:*BIG*more than 1000000 bytes*' $XO "$W/project.xcodeproj"
sed 's/^BIG = \(.*\)$/BIG = "\1";/' "$T/big" >"$T/bigp"
genf() {  # FILE: gen, with FILE's lines (written out in place of gen's argument, which may pass ARG_MAX)
  lay settings-inherited-bottom
  awk 'NR == FNR { l[++n] = $0; next }
    /OTHER_CFLAGS = "\$\(inherited\) -DX";/ { for (i = 1; i <= n; i++) print "\t\t\t\t" l[i]; next } { print }' \
    "$1" "$FX/settings-inherited-bottom/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
}
genf "$T/bigp"
# shellcheck disable=SC2086
hostile "a value of a megabyte in the project" '' '0:' $XO "$W/project.xcodeproj"
awk 'BEGIN { printf "LIST = ("; for (i = 0; i < 100000; i++) printf "e%d, ", i; printf ");\n" }' >"$T/list"
genf "$T/list"
# shellcheck disable=SC2086
hostile "a list of 100,000 elements" '' '0:' $XO "$W/project.xcodeproj"
grep -q '^LIST = e0 e1 .* e99999$' "$T/raw" && pass "its elements joined" || flunk "100,000 elements: not joined"
# shellcheck disable=SC2086
hostile "a list of 100,000 elements, a cap of 100000" 100000 '1:*LIST*more than 100000 bytes*' $XO "$W/project.xcodeproj"
awk 'BEGIN { printf "LIST ="; for (i = 0; i < 100000; i++) printf " e%d", i; printf "\n" }' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "a list of 100,000 words in an .xcconfig" '' '0:' $XO "$W/project.xcodeproj"
# $(inherited) through 32 files of includes: the target's .xcconfig includes d1, d1 d2 ... d31, each assigning
# OTHER_CFLAGS = $(inherited) -DN. Refused: no golden pins what an assignment inherits from another in its level.
xc /dev/null
{ printf '#include "d1.xcconfig"\n'; cat "$FX/settings-xcconfig/config/target.xcconfig"; } >"$W/config/target.xcconfig"
i=1
while [ "$i" -le 31 ]; do
  { [ "$i" = 31 ] || printf '#include "d%d.xcconfig"\n' $((i + 1)); printf 'OTHER_CFLAGS = $(inherited) -D%d\n' "$i"; } >"$W/config/d$i.xcconfig"
  i=$((i + 1))
done
# shellcheck disable=SC2086
hostile "\$(inherited) through 32 files of includes" '' '1:*OTHER_CFLAGS*inherited*' $XO "$W/project.xcodeproj"
printf 'D2 = $(X\n' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "a \$( unterminated in an .xcconfig" '' '1:*D2*unterminated*' $XO "$W/project.xcodeproj"
awk 'BEGIN { printf "D3 = "; for (i = 0; i < 100000; i++) printf "$("; printf "\n" }' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "100,000 \$( unterminated, each in the last" '' '1:*D3*' $XO "$W/project.xcodeproj"
# A value that is not UTF-8, with no NUL: no golden pins how Xcode reads one, so refused, from an .xcconfig (naming
# its line) as from the project.
printf 'NONUTF = a\377\376b\n' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "a value not UTF-8 in an .xcconfig" '' '1:*config/target.xcconfig:4: not UTF-8*' $XO "$W/project.xcodeproj"
printf 'NONUTF = "a\377\376b";\n' >"$T/lines"
genf "$T/lines"
# shellcheck disable=SC2086
hostile "a value not UTF-8 in the project" '' '1:*project.pbxproj*invalid UTF-8*' $XO "$W/project.xcodeproj"
# A value holding a line break: NAME = value per line cannot carry it, so refused, naming the setting.
printf 'NL_VALUE = "a\\nb";\n' >"$T/lines"
genf "$T/lines"
refused "a value with a line break" "$W" NL_VALUE target:Release 'line break' -- --target Lib "$W/project.xcodeproj"
refused "a value with a line break, with --origins" "$W" NL_VALUE target:Release 'line break' -- --origins --target Lib \
  "$W/project.xcodeproj"

# Conditions no golden pins, refused naming the setting and where it is set.
gen '"C1[foo=bar]" = x;'
refused "an unknown condition key" "$W" 'C1[foo=bar]' target:Release foo -- --target Lib "$W/project.xcodeproj"
gen '"C2[sdk=*osx]" = x;'
refused "a * not at a condition's end" "$W" 'C2[sdk=*osx]' target:Release -- --target Lib "$W/project.xcodeproj"
gen '"C3[arch=x86_64,arm64]" = x;'
refused "a list in a condition" "$W" 'C3[arch=x86_64,arm64]' target:Release -- --target Lib "$W/project.xcodeproj"
gen '"C4[sdk=macosx*]" = a;\n"C4[config=Release]" = b;'
refused "two conditions at one level that both apply" "$W" C4 target:Release -- --target Lib "$W/project.xcodeproj"
# An sdk condition is a platform's name and a *, or * alone: no golden pins a version in one, or a bare name.
gen '"C5[sdk=macosx27*]" = x;'
refused "an sdk condition with a version and a *" "$W" 'C5[sdk=macosx27*]' target:Release -- --target Lib "$W/project.xcodeproj"
gen '"C6[sdk=macosx27.2]" = x;'
refused "an sdk condition with a version" "$W" 'C6[sdk=macosx27.2]' target:Release -- --target Lib "$W/project.xcodeproj"
gen '"C7[sdk=macosx]" = x;'
refused "an sdk condition without a *" "$W" 'C7[sdk=macosx]' target:Release -- --target Lib "$W/project.xcodeproj"
gen '"C8[sdk=*]" = any;\n"C9[sdk=iphoneos*]" = no;'
run "$W" --target Lib "$W/project.xcodeproj"
has "an sdk condition of * alone applies, another platform's does not" 'C8 = any'
grep -q '^C9 = ' "$T/out" && flunk "C9[sdk=iphoneos*] applies on macosx"
gen 'D1 = "$X";'
refused "a \$ not before ( or {" "$W" D1 target:Release -- --target Lib "$W/project.xcodeproj"
gen 'D2 = "$(X";'
refused "an unterminated reference" "$W" D2 target:Release -- --target Lib "$W/project.xcodeproj"
gen 'D3 = "$(TARGET_NAME:lower:upper)";'
refused "two operators" "$W" D3 target:Release -- --target Lib "$W/project.xcodeproj"
gen 'D4 = { A = b; };'
refused "a dictionary value" "$W" D4 target:Release -- --target Lib "$W/project.xcodeproj"

# Origins, as --origins prints them: a project .xcconfig's FILE:LINE.
lay settings-levels
[ "$(sed -n 2p "$W/project.xcconfig")" = 'LEVEL_PROJECT_XCCONFIG = project-xcconfig' ] ||
  flunk "settings-levels/project.xcconfig line 2 is not LEVEL_PROJECT_XCCONFIG"
run "$W" --origins --target Lib "$W/project.xcodeproj"
has "a project .xcconfig's origin is project-xcconfig:FILE:LINE" \
  "$(printf 'LEVEL_PROJECT_XCCONFIG\tproject-xcconfig:project.xcconfig:2\tproject-xcconfig')"
# A level's SYMROOT: --build-dir stands above it, an option, so builtin; without --build-dir it is not printed.
gen 'SYMROOT = /elsewhere;'
run "$W" --origins --build-dir "$B" --target Lib "$W/project.xcodeproj"
has "--build-dir overrides a level's SYMROOT, its origin builtin" "$(printf 'SYMROOT\tbuiltin\t@BUILD@')"
grep -q elsewhere "$T/out" && flunk "a level's SYMROOT shows through --build-dir"
run "$W" --target Lib "$W/project.xcodeproj"
[ "$rc" = 0 ] && ! grep -q -e '^SYMROOT' -e elsewhere "$T/out" &&
  pass "without --build-dir, a level's SYMROOT is left out" || flunk "a level's SYMROOT without --build-dir: exit $rc, $(grep SYMROOT "$T/out")"

# Options a value needs: without --build-dir the directories are not printed, and a setting that refers to one is
# refused naming it; likewise --sdk-path and --developer-dir.
lay settings-levels
run "$W" --target Lib "$W/project.xcodeproj"
if [ "$rc" = 0 ] && ! grep -q -e '^BUILT_PRODUCTS_DIR' -e '^SYMROOT' -e '^SDKROOT' -e '^DEVELOPER_DIR' "$T/out" \
  && grep -qxF 'TARGET_NAME = Lib' "$T/out"; then pass "without the directory options, what needs them is not printed"
else flunk "without the directory options: exit $rc, $(grep -e '^BUILT_PRODUCTS_DIR' -e '^SDKROOT' "$T/out")"; fi
gen 'NEEDS_BUILD = "$(BUILT_PRODUCTS_DIR)/x";'
refused "a setting needing --build-dir" "$W" NEEDS_BUILD target:Release --build-dir -- --target Lib "$W/project.xcodeproj"
gen 'NEEDS_SDK = "$(SDKROOT)/usr/include";'
refused "a setting needing --sdk-path" "$W" NEEDS_SDK target:Release --sdk-path -- --target Lib "$W/project.xcodeproj"
gen 'NEEDS_DEV = "$(DEVELOPER_DIR)/x";'
refused "a setting needing --developer-dir" "$W" NEEDS_DEV --developer-dir -- --target Lib "$W/project.xcodeproj"
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
has "with them, it resolves" 'NEEDS_DEV = @DEVELOPER@/x'

# The project's choices: the configuration, the Xcode era.
lay settings-levels
refused "a configuration the target lacks" "$W" Nope -- --configuration Nope --target Lib "$W/project.xcodeproj"
refused "an Xcode with no defaults table" "$W" 'Xcode 26' -- --xcode 26 --target Lib "$W/project.xcodeproj"
refused "a target the project lacks" "$W" Nope -- --target Nope "$W/project.xcodeproj"
refused "an SDK no golden pins" "$W" iphoneos -- --sdk iphoneos --target Lib "$W/project.xcodeproj"
refused "an SDK with a version, macosx10.9" "$W" '--sdk macosx10.9' 'the options' -- --sdk macosx10.9 --target Lib \
  "$W/project.xcodeproj"
refused "an SDK with a version, macosx27.2" "$W" '--sdk macosx27.2' 'the options' -- --sdk macosx27.2 --target Lib \
  "$W/project.xcodeproj"
lay colorpicker-3.2.9
refused "a LastUpgradeCheck era with no table, without --xcode" "$W" LastUpgradeCheck 0900 -- --target ColorPicker \
  "$W/project.xcodeproj"

# Usage.
lay settings-levels
usage() {  # WHAT ARG...
  _what=$1; shift
  rc=0; "$X" settings "$@" >"$T/raw" 2>"$T/err" || rc=$?
  case $(sed -n 1p "$T/err") in ('usage: drydock-xcode settings '*) _ok=1 ;; (*) _ok=0 ;; esac
  [ "$rc" = 2 ] && [ "$_ok" = 1 ] && [ ! -s "$T/raw" ] && pass "usage: $_what exits 2" || flunk "usage: $_what: exit $rc, $(cat "$T/err")"
}
usage "no target" "$W/project.xcodeproj"
usage "no project" --target Lib
usage "an unknown option" --frob x --target Lib "$W/project.xcodeproj"
usage "an option without its value" --target Lib "$W/project.xcodeproj" --arch
usage "two projects" --target Lib "$W/project.xcodeproj" "$W/project.xcodeproj"
usage "a relative --build-dir" --build-dir rel --target Lib "$W/project.xcodeproj"
usage "two targets" --target Lib --target Lib "$W/project.xcodeproj"
usage "--all-refusals twice" --all-refusals --all-refusals --target Lib "$W/project.xcodeproj"
"$X" settings 2>&1 | grep -q -e '\[--all-refusals\]' && pass "the usage line offers --all-refusals" ||
  flunk "the usage line does not offer --all-refusals"
# --origins is for testing: no usage line offers it, while each names its verb.
: >"$T/usages"
for _v in '' settings flags describe hmap; do
  # shellcheck disable=SC2086
  "$X" $_v >/dev/null 2>>"$T/usages"
done
[ "$(grep -c -e '^usage: drydock-xcode settings ' -e '^usage: drydock-xcode flags ' -e '^usage: drydock-xcode describe ' \
  -e '^usage: drydock-xcode hmap ' -e '^       drydock-xcode settings ' "$T/usages")" = 5 ] ||
  flunk "the usage lines are not where the test looks: $(cut -c1-60 "$T/usages" | tr '\n' '|')"
grep -q -e '--origins' "$T/usages" && flunk "a usage line offers --origins: $(grep -e '--origins' "$T/usages" | cut -c1-80)" ||
  pass "no usage line offers --origins"
rc=0; "$X" settings --target Lib "$W/project.xcodeproj" >&- 2>"$T/err" || rc=$?
[ "$rc" = 1 ] && pass "a closed stdout exits 1" || flunk "a closed stdout: exit $rc, $(cat "$T/err")"

# The man page states the arch rule.
MAN=$(cd "$HERE/../.." && pwd)/man/drydock-xcode.1
sed 's/\\-/-/g' "$MAN" | tr '\n' ' ' >"$T/man"
for want in 'drydock-xcode settings' '--all-refusals' 'flags, hmap and describe take --all-refusals' 'Without --arch, no [arch=...] condition applies' 'CURRENT_ARCH is undefined_arch' 'a rule no golden pins'; do
  case $(cat "$T/man") in
    (*"$want"*) pass "the man page says $want" ;;
    (*) flunk "the man page does not say $want" ;;
  esac
done

echo "settings_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: settings_test.sh'
