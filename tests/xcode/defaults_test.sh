#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode settings on the committed settings fixtures and the three real
#   projects (laid out as their skeletons), and on projects generated here, and scripts/xcode-defaults.sh on the
#   committed goldens (sh and awk); with DRYDOCK_XCODE_GMALLOC=1 under macOS guard malloc, SKIP (77) without it
# spec: settings resolves Xcode's defaults from the table for the project's era (its LastUpgradeCheck over 100, or
#   --xcode N), src/xcode/defaults_27.h, which is exactly what scripts/xcode-defaults.sh prints from the committed
#   goldens. For every fixture, target and configuration with a golden.settings.T.C.txt, every line settings prints
#   equals the golden's line, with nothing skipped, and every name of the table, of Xcode's rules and of the
#   built-ins that the golden prints with a value is printed. Xcode 27.2's rules, each pinned by name below:
#   ARCHS_STANDARD by MACOSX_DEPLOYMENT_TARGET, ARCHS filtered by VALID_ARCHS (one architecture, kept, under
#   ONLY_ACTIVE_ARCH = YES), an empty GCC_VERSION the default compiler, and the default search paths before the
#   levels' own. What no golden pins is refused, exit 1 and nothing printed, naming the setting: another deployment
#   target (by ARCHS_STANDARD, or LLVM_TARGET_TRIPLE_OS_VERSION when a level sets that), an architecture a level names
#   that VALID_ARCHS lacks, ONLY_ACTIVE_ARCH = YES with more than one, another compiler, default search paths turned
#   off. IS_UNOPTIMIZED_BUILD by GCC_OPTIMIZATION_LEVEL
#   (YES at 0, NO at s, 3 or none), for the product types a golden shows each in; for another level or product type,
#   or GCC_OPTIMIZATION_LEVEL assigned under any condition, it is left out, a reference to it refused. An era with no table is refused naming
#   it and the tables drydock has, unless --xcode names one; --xcode naming none is refused.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
LC_ALL=C; export LC_ALL
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
FX=$HERE/fixtures
. "$HERE/lib/skeleton.sh"
. "$HERE/lib/chain.sh"
. "$HERE/lib/pending.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-defaults.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
T=$(cd -P "$T" && pwd) || exit 1
. "$HERE/lib/gmalloc.sh"
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

# The committed table is the generator's output on the committed goldens, so neither drifts from the other.
TABLE=$ROOT/src/xcode/defaults_27.h
rc=0; sh "$ROOT/scripts/xcode-defaults.sh" "$FX" >"$T/gen.h" 2>"$T/gen.err" || rc=$?
if [ "$rc" != 0 ]; then flunk "the generator: exit $rc, $(cat "$T/gen.err")"
elif cmp -s "$T/gen.h" "$TABLE"; then pass "src/xcode/defaults_27.h is what scripts/xcode-defaults.sh prints"
else flunk "src/xcode/defaults_27.h differs from what scripts/xcode-defaults.sh prints"; fi
# Its control: a golden one value off makes another table.
cp -R "$FX" "$T/fx"
sed 's/^ALWAYS_SEARCH_USER_PATHS = YES$/ALWAYS_SEARCH_USER_PATHS = NO/' "$FX/settings-empty/golden.settings.Lib.Release.txt" \
  >"$T/fx/settings-empty/golden.settings.Lib.Release.txt"
rc=0; sh "$ROOT/scripts/xcode-defaults.sh" "$T/fx" >"$T/gen2.h" 2>"$T/gen.err" || rc=$?
if [ "$rc" != 0 ]; then flunk "the generator on a golden one value off: exit $rc, $(cat "$T/gen.err")"
elif cmp -s "$T/gen2.h" "$TABLE"; then flunk "a golden one value off makes the same table"
else pass "a golden one value off makes another table"; fi
# The generator refuses a golden out of bytewise order.
awk 'NR == 2 { held = $0; next } NR == 3 { print; print held; next } { print }' \
  "$FX/settings-empty/golden.settings.Lib.Release.txt" >"$T/fx/settings-empty/golden.settings.Lib.Release.txt"
rc=0; sh "$ROOT/scripts/xcode-defaults.sh" "$T/fx" >/dev/null 2>"$T/gen.err" || rc=$?
case $rc:$(cat "$T/gen.err") in
  (1:*"out of bytewise order"*) pass "the generator refuses a golden out of order: $(cat "$T/gen.err")" ;;
  (*) flunk "a golden out of order: exit $rc, $(cat "$T/gen.err")" ;;
esac
# typed FILE TYPE NAME VALUE: the table gives a TYPE (its C suffix) NAME = VALUE, not refusing it.
typed() {
  sed -n "/kTyped27_$2\[\]/,/^};/p" "$1" | grep -qF "    {\"$3\", \"$4\"}," && ! refuses "$1" "$2" "$3"
}
# Does FILE refuse NAME for product type TYPE (the suffix of kRefused27_TYPE), as WHY (set or unseen) if given?
refuses() {  # FILE TYPE NAME [WHY]
  _l=$(sed -n "/kRefused27_$2\[\]/,/^};/p" "$1" | grep "^    {\"$3\", \"")
  [ -n "$_l" ] || return 1
  case ${4-}:$_l in
    (:*|set:*'"set"'*|unseen:*'"unseen"'*) return 0 ;;
    (*) return 1 ;;
  esac
}
# A golden printing a name with a value its target and configuration never assign shows Xcode gives it one for the
# golden's type; its control, OTHER_LDFLAGS, empty for a static library, becomes refused when settings-deployment's
# golden prints it.
! refuses "$TABLE" library_static OTHER_LDFLAGS || flunk "OTHER_LDFLAGS is refused for a static library"
cp "$FX/settings-empty/golden.settings.Lib.Release.txt" "$T/fx/settings-empty/golden.settings.Lib.Release.txt"
! grep -q OTHER_LDFLAGS "$FX/settings-deployment/project.xcodeproj/project.pbxproj" || flunk "settings-deployment assigns OTHER_LDFLAGS"
cp "$FX/settings-deployment/golden.settings.Lib.Release.txt" "$T/dep"
{ cat "$T/dep"; echo 'OTHER_LDFLAGS = -lz'; } | sort >"$T/fx/settings-deployment/golden.settings.Lib.Release.txt"
rc=0; sh "$ROOT/scripts/xcode-defaults.sh" "$T/fx" >"$T/gen2.h" 2>"$T/gen.err" || rc=$?
if [ "$rc" = 0 ] && refuses "$T/gen2.h" library_static OTHER_LDFLAGS set; then
  pass "a golden printing OTHER_LDFLAGS unassigned makes it refused for a static library"
else flunk "a golden printing OTHER_LDFLAGS unassigned: exit $rc, $(cat "$T/gen.err")"; fi
cp "$T/dep" "$T/fx/settings-deployment/golden.settings.Lib.Release.txt"
# The assignments are read: without settings-inherited-bottom's OTHER_CFLAGS = "$(inherited) -DX", its golden's
# OTHER_CFLAGS =  -DX is a value no level gives, so OTHER_CFLAGS is refused for a static library.
grep -q 'OTHER_CFLAGS = "$(inherited) -DX";' "$FX/settings-inherited-bottom/project.xcodeproj/project.pbxproj" \
  || flunk "settings-inherited-bottom does not assign OTHER_CFLAGS"
grep -v 'OTHER_CFLAGS = ' "$FX/settings-inherited-bottom/project.xcodeproj/project.pbxproj" \
  >"$T/fx/settings-inherited-bottom/project.xcodeproj/project.pbxproj"
rc=0; sh "$ROOT/scripts/xcode-defaults.sh" "$T/fx" >"$T/gen2.h" 2>"$T/gen.err" || rc=$?
if [ "$rc" != 0 ]; then flunk "the generator without settings-inherited-bottom's OTHER_CFLAGS: exit $rc, $(cat "$T/gen.err")"
elif cmp -s "$T/gen2.h" "$TABLE"; then flunk "dropping settings-inherited-bottom's OTHER_CFLAGS makes the same table"
elif refuses "$T/gen2.h" library_static OTHER_CFLAGS set; then pass "dropping an assignment the evidence reads changes the table"
else flunk "dropping settings-inherited-bottom's OTHER_CFLAGS does not refuse it"; fi
cp "$FX/settings-inherited-bottom/project.xcodeproj/project.pbxproj" "$T/fx/settings-inherited-bottom/project.xcodeproj/"
# A typed name two goldens of a type disagree on stays refused: settings-data-model's App printing
# GCC_DYNAMIC_NO_PIC = YES, where every other application prints NO.
typed "$TABLE" application GCC_DYNAMIC_NO_PIC NO || flunk "an application's GCC_DYNAMIC_NO_PIC is not typed NO"
sed 's/^GCC_DYNAMIC_NO_PIC = NO$/GCC_DYNAMIC_NO_PIC = YES/' "$FX/settings-data-model/golden.settings.App.Release.txt" \
  >"$T/fx/settings-data-model/golden.settings.App.Release.txt"
rc=0; sh "$ROOT/scripts/xcode-defaults.sh" "$T/fx" >"$T/gen2.h" 2>"$T/gen.err" || rc=$?
if [ "$rc" = 0 ] && refuses "$T/gen2.h" application GCC_DYNAMIC_NO_PIC set &&
  ! sed -n '/kTyped27_application\[\]/,/^};/p' "$T/gen2.h" | grep -q GCC_DYNAMIC_NO_PIC; then
  pass "a typed name two goldens of a type disagree on stays refused"
else flunk "GCC_DYNAMIC_NO_PIC disagreed on: exit $rc, $(cat "$T/gen.err")"; fi
cp "$FX/settings-data-model/golden.settings.App.Release.txt" "$T/fx/settings-data-model/"
# A golden whose target its project does not hold fails the run.
mv "$T/fx/settings-empty/golden.settings.Lib.Release.txt" "$T/fx/settings-deployment/golden.settings.NoSuch.Release.txt"
cp "$FX/settings-empty/golden.settings.Lib.Release.txt" "$T/fx/settings-empty/"
rc=0; sh "$ROOT/scripts/xcode-defaults.sh" "$T/fx" >/dev/null 2>"$T/gen.err" || rc=$?
case $rc:$(cat "$T/gen.err") in
  (1:*"no target NoSuch"*) pass "the generator refuses a golden of no target: $(cat "$T/gen.err")" ;;
  (*) flunk "a golden of no target: exit $rc, $(cat "$T/gen.err")" ;;
esac
rm -rf "$T/fx"
# Every built-in formula of settings.c is read, or the run fails: the chain cannot silently shrink.
mkdir -p "$T/root/scripts" "$T/root/src/xcode"
cp "$ROOT/scripts/xcode-defaults.sh" "$T/root/scripts/"
grep -v 'builtin(r, L_BUILTIN, "DERIVED_FILE_DIR"' "$ROOT/src/xcode/settings.c" >"$T/root/src/xcode/settings.c"
rc=0; sh "$T/root/scripts/xcode-defaults.sh" "$FX" >/dev/null 2>"$T/gen.err" || rc=$?
case $rc:$(cat "$T/gen.err") in
  (1:*"no built-in formula read for DERIVED_FILE_DIR"*) pass "the generator refuses a built-in formula it cannot read: $(cat "$T/gen.err")" ;;
  (*) flunk "a built-in formula missing: exit $rc, $(cat "$T/gen.err")" ;;
esac
rm -rf "$T/root"

# The names settings may print with no level setting them: the table's, the rules', the built-ins'.
sed -n '/^static const XdEntry kDefaults27\[\]/,/^};/s/^    {"\([A-Za-z0-9_]*\)", .*/\1/p' "$TABLE" >"$T/names"
[ "$(wc -l <"$T/names")" -ge 300 ] && pass "the table holds $(wc -l <"$T/names" | tr -d ' ') names" \
  || flunk "the table holds $(wc -l <"$T/names" | tr -d ' ') names (want 300 or more)"
printf '%s\n' ARCHS_STANDARD ARCHS GCC_VERSION HEADER_SEARCH_PATHS FRAMEWORK_SEARCH_PATHS LIBRARY_SEARCH_PATHS IS_UNOPTIMIZED_BUILD \
  PROJECT_DIR SRCROOT SOURCE_ROOT PROJECT_NAME PROJECT_FILE_PATH TARGET_NAME TARGETNAME CONFIGURATION PLATFORM_NAME \
  CURRENT_ARCH SDKROOT SDK_DIR SYMROOT OBJROOT BUILT_PRODUCTS_DIR CONFIGURATION_BUILD_DIR TARGET_BUILD_DIR \
  PROJECT_TEMP_DIR TARGET_TEMP_DIR DERIVED_FILE_DIR DERIVED_FILES_DIR DEVELOPER_DIR >>"$T/names"
sort -u "$T/names" -o "$T/names"

# A line with the four host paths made tokens again, longest first.
B=$T/b S=$T/s D=$T/d B0=$T/b
tokens() {  # W
  awk -v w="$1" -v b="$B" -v s="$S" -v d="$D" '
    function rep(str, from, to,   out, i) {
      out = ""
      while ((i = index(str, from)) > 0) { out = out substr(str, 1, i - 1) to; str = substr(str, i + length(from)) }
      return out str
    }
    { print rep(rep(rep(rep($0, w, "@PROJECT@"), b, "@BUILD@"), s, "@SDK@"), d, "@DEVELOPER@") }'
}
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

# compare OUT GOLDEN: every OUT line is GOLDEN's line for its key, and every name of $T/names GOLDEN prints with a
# value is in OUT. Sets cmp_bad (empty when it holds) and cmp_n (lines equal).
compare() {
  cmp_n=$(awk 'NR == FNR { g[$0] = 1; next } $0 in g { n++ } END { print n + 0 }' "$2" "$1")
  cmp_bad=$(awk -v names="$T/names" '
    BEGIN { while ((getline l < names) > 0) want[l] = 1 }
    NR == FNR { g[$0] = 1; k = $0; sub(/ = .*/, "", k); if ((k in want) && $0 != k " = ") need[k] = 1; next }
    { k = $0; sub(/ = .*/, "", k); seen[k] = 1; if (!($0 in g)) printf "; %s is not the golden'"'"'s line", $0 }
    END { for (k in need) if (!(k in seen)) printf "; %s is not printed", k }' "$2" "$1" | cut -c1-600)
}

n=0 lines=0
for d in "$FX"/*/; do
  name=$(basename "$d")
  pending "$name" && continue
  [ -f "$d/capture.txt" ] || continue
  [ "$(sed -n 's/^kind //p' "$d/capture.txt")" = refuse ] && continue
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
      compare "$T/out" "$g"
      if [ -n "$cmp_bad" ]; then flunk "$name $t $c:$cmp_bad"; else lines=$((lines + cmp_n)); fi
    done <"$d/targets.txt"
  done <"$T/configs"
done
[ "$n" -ge 30 ] && [ "$lines" -ge 12000 ] \
  && pass "$n targets and configurations: all $lines lines printed equal the golden's, none skipped" \
  || flunk "only $n targets and configurations, $lines lines, compared (want 30 and 12000 or more)"

# Its controls: a golden one value off, and one printing a table name drydock left out, are each seen.
lay settings-empty
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
sed 's/^GCC_VERSION_IDENTIFIER = .*/GCC_VERSION_IDENTIFIER = other/' "$FX/settings-empty/golden.settings.Lib.Release.txt" >"$T/off"
compare "$T/out" "$T/off"
case $cmp_bad in (*GCC_VERSION_IDENTIFIER*) pass "a golden one value off is seen" ;; (*) flunk "a golden one value off still matches" ;; esac
grep -v '^JAVA_JAR_FLAGS = ' "$T/out" >"$T/out2"
compare "$T/out2" "$FX/settings-empty/golden.settings.Lib.Release.txt"
case $cmp_bad in (*"JAVA_JAR_FLAGS is not printed"*) pass "a table name left out is seen" ;; (*) flunk "a table name left out is not seen" ;; esac

has() {  # WHAT LINE...: each LINE is in $T/out, exit 0
  _what=$1; shift
  [ "$rc" = 0 ] || { flunk "$_what: exit $rc, $(cat "$T/err")"; return; }
  for _l in "$@"; do
    grep -qxF -e "$_l" "$T/out" || { flunk "$_what: no line '$_l'"; return; }
  done
  pass "$_what"
}
lacks() {  # WHAT NAME...: no line for each NAME in $T/out, exit 0
  _what=$1; shift
  [ "$rc" = 0 ] || { flunk "$_what: exit $rc, $(cat "$T/err")"; return; }
  for _l in "$@"; do
    ! grep -q "^$_l = " "$T/out" || { flunk "$_what: prints $(grep "^$_l = " "$T/out")"; return; }
  done
  pass "$_what"
}
arow() {  # FIXTURE TARGET CONFIG XCODE LINE...: settings' lines for it
  _f=$1 _t=$2 _c=$3 _x=$4; shift 4
  lay "$_f"
  # shellcheck disable=SC2086
  run "$W" --configuration "$_c" $_x --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$_t" "$W/project.xcodeproj"
  has "$_f $_t: $*" "$@"
}

# ARCHS: Xcode 27.2's ARCHS_STANDARD is arm64 x86_64 for each deployment target from 10.7 to 26.0 a golden shows and
# arm64 for 27.2, and ARCHS, $(ARCHS_STANDARD) by default, keeps what VALID_ARCHS names. One row per fixture that pins it.
arow settings-empty Lib Release '' 'MACOSX_DEPLOYMENT_TARGET = 27.2' 'ARCHS_STANDARD = arm64' 'ARCHS = arm64'
arow settings-deployment-12 Lib Release '' 'MACOSX_DEPLOYMENT_TARGET = 12.0' 'ARCHS_STANDARD = arm64 x86_64' \
  'LLVM_TARGET_TRIPLE_OS_VERSION = macos12.0'
arow settings-deployment-range Mac11_0 Release '' 'MACOSX_DEPLOYMENT_TARGET = 11.0' 'ARCHS_STANDARD = arm64 x86_64' \
  'LLVM_TARGET_TRIPLE_OS_VERSION_NO = macos11.0'
arow settings-deployment-range Mac26_0 Release '' 'MACOSX_DEPLOYMENT_TARGET = 26.0' 'ARCHS_STANDARD = arm64 x86_64'
arow settings-deployment Lib Release '' 'MACOSX_DEPLOYMENT_TARGET = 10.9' 'ARCHS_STANDARD = arm64 x86_64' \
  'VALID_ARCHS = arm64 arm64e arm64e.x1 i386 x86_64' 'ARCHS = arm64 x86_64'
arow colorpicker-3.2.9 ColorPicker Release '--xcode 27' 'MACOSX_DEPLOYMENT_TARGET = 10.8' \
  'ARCHS_STANDARD = arm64 x86_64' 'ARCHS = arm64 x86_64'
arow iterm2-3.0.15 SSKeychain Deployment '--xcode 27' 'MACOSX_DEPLOYMENT_TARGET = 10.7' \
  'ARCHS_STANDARD = arm64 x86_64' 'VALID_ARCHS = x86_64 i386' 'ARCHS = x86_64'
arow iterm2-3.0.15 iTerm2 Deployment '--xcode 27' 'MACOSX_DEPLOYMENT_TARGET = 10.8' 'VALID_ARCHS = x86_64' 'ARCHS = x86_64'
arow iterm2-3.2.9 iTerm2 Deployment '--xcode 27' 'MACOSX_DEPLOYMENT_TARGET = 10.12' \
  'ARCHS_STANDARD = arm64 x86_64' 'VALID_ARCHS = x86_64' 'ARCHS = x86_64'
arow iterm2-3.2.9 iTerm2SharedARC Deployment '--xcode 27' 'VALID_ARCHS = x86_64 i386' 'ARCHS = x86_64'
arow settings-archs X86 Release '' 'ARCHS_STANDARD = arm64' 'ARCHS = x86_64'
arow settings-archs Both Release '' 'ARCHS_STANDARD = arm64' 'ARCHS = arm64 x86_64'
arow settings-debug Lib Debug '' 'ONLY_ACTIVE_ARCH = YES' 'ARCHS = arm64'
# IS_UNOPTIMIZED_BUILD: YES for a GCC_OPTIMIZATION_LEVEL of 0 (settings-flipped, with ARC and without, and
# settings-optimization-types' application and static library), NO for s, 3 or none, in the product types a golden
# shows each for.
arow settings-flipped O0 Release '' 'GCC_OPTIMIZATION_LEVEL = 0' 'IS_UNOPTIMIZED_BUILD = YES'
arow settings-flipped O0Arc Release '' 'CLANG_ENABLE_OBJC_ARC = YES' 'GCC_OPTIMIZATION_LEVEL = 0' 'IS_UNOPTIMIZED_BUILD = YES'
arow settings-compile On Release '' 'GCC_OPTIMIZATION_LEVEL = 3' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-optimization-types App0 Release '' 'GCC_OPTIMIZATION_LEVEL = 0' 'IS_UNOPTIMIZED_BUILD = YES'
arow settings-optimization-types App3 Release '' 'GCC_OPTIMIZATION_LEVEL = 3' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-optimization-types Lib0 Release '' 'GCC_OPTIMIZATION_LEVEL = 0' 'IS_UNOPTIMIZED_BUILD = YES'
arow settings-compile Off Release '' 'GCC_OPTIMIZATION_LEVEL = s' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-compile-app AppOff Release '' 'GCC_OPTIMIZATION_LEVEL = s' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-compile-tool ToolOn Release '' 'GCC_OPTIMIZATION_LEVEL = 3' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-compile-tool ToolOff Release '' 'GCC_OPTIMIZATION_LEVEL = s' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-compile-framework-off FwOff Release '' 'GCC_OPTIMIZATION_LEVEL = s' 'IS_UNOPTIMIZED_BUILD = NO'
arow iterm2-3.0.15 iTerm2 Deployment '--xcode 27' 'GCC_OPTIMIZATION_LEVEL = 3' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-product-types App Release '' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-product-types Fw Release '' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-product-types Tool Release '' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-empty Lib Release '' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-more-products Bundle Release '' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-more-products Dylib Release '' 'IS_UNOPTIMIZED_BUILD = NO'
arow settings-unit-test Tests Release '' 'IS_UNOPTIMIZED_BUILD = NO'
# GCC_VERSION: every iTerm2 target sets GCC_VERSION = "" at the target level, which outranks the defaults, yet
# prints the default compiler (iterm2-3.2.9/golden.settings.iTerm2.Deployment.txt), where any other key set to ""
# prints empty: an empty GCC_VERSION is DEFAULT_COMPILER.
arow iterm2-3.2.9 iTerm2 Deployment '--xcode 27' 'GCC_VERSION = com.apple.compilers.llvm.clang.1_0' \
  'GCC_VERSION_IDENTIFIER = com_apple_compilers_llvm_clang_1_0'
grep -q 'GCC_VERSION = "";' "$FX/iterm2-3.2.9/project.xcodeproj/project.pbxproj" \
  && pass "iTerm2 3.2.9 sets GCC_VERSION = \"\"" || flunk "iTerm2 3.2.9 no longer sets GCC_VERSION = \"\""
# INSTALL_PATH: ColorPicker's $(LOCAL_LIBRARY_DIR)/Frameworks, LOCAL_LIBRARY_DIR = /Library a default.
arow colorpicker-3.2.9 ColorPicker Release '--xcode 27' 'LOCAL_LIBRARY_DIR = /Library' 'INSTALL_PATH = /Library/Frameworks'
# The default search paths stand before the levels' own (iTerm2 sets HEADER_SEARCH_PATHS without $(inherited)).
arow iterm2-3.2.9 iTerm2 Deployment '--xcode 27' 'HEADER_SEARCH_PATHS = @BUILD@/Deployment/include . ThirdParty'
arow iterm2-3.0.15 iTerm2 Deployment '--xcode 27' \
  'LIBRARY_SEARCH_PATHS = @BUILD@/Deployment  "@PROJECT@/ThirdParty/Growl.framework"'
arow settings-empty Lib Release '' 'HEADER_SEARCH_PATHS = @BUILD@/Release/include ' \
  'FRAMEWORK_SEARCH_PATHS = @BUILD@/Release ' 'LIBRARY_SEARCH_PATHS = @BUILD@/Release '
arow settings-space-in-path Lib Release '' \
  'HEADER_SEARCH_PATHS = @BUILD@/Release/include "@PROJECT@/My Dir" @PROJECT@/Split Dir other'

# Left out of the table: names whose default the product type or the project changes, each with the golden that
# shows it where no level sets it (the default being settings-empty's, a static library's).
for row in 'CODE_SIGNING_ALLOWED colorpicker-3.2.9 ColorPicker.Release YES' \
  'EXECUTABLE_NAME colorpicker-3.2.9 ColorPicker.Release ColorPicker' \
  'MACH_O_TYPE iterm2-3.2.9 iTerm2.Deployment mh_execute' \
  'INSTALL_PATH iterm2-3.2.9 iTerm2.Deployment /Applications' \
  'STRIP_STYLE iterm2-3.0.15 iTerm2.Deployment all' \
  'HEADERMAP_USES_VFS colorpicker-3.2.9 ColorPicker.Release YES' \
  'DEVELOPMENT_LANGUAGE colorpicker-3.2.9 ColorPicker.Release English'; do
  set -- $row
  _v=${4:-}
  if grep -qxF "$1" "$T/names"; then flunk "$1 is in the table, yet $2 $3 prints another value"
  elif grep -qxF "$1 = $_v" "$FX/$2/golden.settings.$3.txt" && ! grep -qxF "$1 = $_v" "$FX/settings-empty/golden.settings.Lib.Release.txt" \
    && ! grep -q "[[:space:]\"]$1[[:space:]\"]*=" "$FX/$2/project.xcodeproj/project.pbxproj"; then
    pass "$1 is left out: $2 $3 prints '$1 = $_v' with no level setting it"
  else flunk "$1: $2 $3 does not show its default differs"; fi
done
lay settings-empty
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
lacks "names Xcode takes from the host are not printed" USER HOME UID PATH CACHE_ROOT NATIVE_ARCH MACH_O_TYPE
# What the table leaves out is refused, per product type, and the directory chain it flattens is listed whole.
grep -q '^static const XdType kTypes27\[\]' "$TABLE" || flunk "the table has no product types"
[ "$(grep -c '^    {"com\.apple\.product-type\.[a-z.-]*", kRefused27_' "$TABLE")" = 7 ] || flunk "the table has not 7 product types"
for t in application bundle bundle_unit_test framework library_dynamic library_static tool; do
  for k in USER HOME PATH MACH_O_TYPE EXECUTABLE_NAME FULL_PRODUCT_NAME EXECUTABLE_PATH PRODUCT_TYPE; do
    refuses "$TABLE" $t $k set || flunk "$k is not refused for $t, set"
  done
done
for k in CONTENTS_FOLDER_PATH WRAPPER_NAME WRAPPER_EXTENSION INFOPLIST_PATH EXECUTABLE_FOLDER_PATH \
  FRAMEWORKS_FOLDER_PATH UNLOCALIZED_RESOURCES_FOLDER_PATH PRODUCT_SETTINGS_PATH; do
  refuses "$TABLE" application $k || flunk "$k is not refused for an application"
  refuses "$TABLE" framework $k set || flunk "$k is not refused for a framework, set"
done
# iTerm2 assigns WRAPPER_EXTENSION = app; settings-product-types' App leaves it unassigned and prints app, so it is set.
refuses "$TABLE" application WRAPPER_EXTENSION set || flunk "WRAPPER_EXTENSION is not refused for an application, set"
# Both assign PRODUCT_BUNDLE_IDENTIFIER, so no golden shows an application's default for it.
refuses "$TABLE" application PRODUCT_BUNDLE_IDENTIFIER unseen ||
  flunk "PRODUCT_BUNDLE_IDENTIFIER is not unseen for an application"
# Typed: GCC_SYMBOLS_PRIVATE_EXTERN and GCC_DYNAMIC_NO_PIC, unassigned in iTerm2's application and printed, are an
# application's as every golden of one prints them; so for the other typed names and types.
for k in GCC_SYMBOLS_PRIVATE_EXTERN GCC_DYNAMIC_NO_PIC; do
  grep -q "^$k = " "$FX/iterm2-3.2.9/golden.settings.iTerm2.Deployment.txt" || flunk "iTerm2's application does not print $k"
done
for row in 'application GCC_SYMBOLS_PRIVATE_EXTERN YES' 'application GCC_DYNAMIC_NO_PIC NO' \
  'application GCC_INLINES_ARE_PRIVATE_EXTERN YES' 'tool GCC_SYMBOLS_PRIVATE_EXTERN YES' \
  'framework GCC_INLINES_ARE_PRIVATE_EXTERN YES' 'bundle SKIP_INSTALL YES' 'bundle_unit_test SKIP_INSTALL YES' \
  'bundle_unit_test ENABLE_TESTING_SEARCH_PATHS YES' \
  'bundle_unit_test SYSTEM_FRAMEWORK_SEARCH_PATHS   $(DEVELOPER_DIR)/Platforms/MacOSX.platform/Developer/Library/Frameworks' \
  'bundle_unit_test LIBRARY_SEARCH_PATHS   $(DEVELOPER_DIR)/Platforms/MacOSX.platform/Developer/usr/lib' \
  'library_dynamic GCC_INLINES_ARE_PRIVATE_EXTERN YES'; do
  set -- $row
  _t=$1 _k=$2; shift 2
  typed "$TABLE" "$_t" "$_k" "$(echo "$row" | cut -d' ' -f3-)" && pass "a $_t's $_k is typed" ||
    flunk "a $_t's $_k is not typed as '$*'"
done
# Not typed where the table's is every golden's of the type (a framework's SKIP_INSTALL), nor where its goldens print
# none (a framework's GCC_SYMBOLS_PRIVATE_EXTERN, empty), nor for the table's own type.
! sed -n '/kTyped27_framework\[\]/,/^};/p' "$TABLE" | grep -q 'SKIP_INSTALL\|GCC_SYMBOLS_PRIVATE_EXTERN' &&
  ! refuses "$TABLE" framework GCC_SYMBOLS_PRIVATE_EXTERN && ! grep -q 'kTyped27_library_static' "$TABLE" &&
  pass "a typed name the table or an empty value gives is not typed again" || flunk "a framework's typed names, or a static library's"
# iTerm2's application assigns LD_RUNPATH_SEARCH_PATHS outright; settings-product-types' App leaves it unassigned and
# prints none, an application's empty; ColorPicker's $(inherited) of it shows a framework's empty.
! refuses "$TABLE" application LD_RUNPATH_SEARCH_PATHS || flunk "LD_RUNPATH_SEARCH_PATHS is refused for an application"
! refuses "$TABLE" framework LD_RUNPATH_SEARCH_PATHS || flunk "LD_RUNPATH_SEARCH_PATHS is refused for a framework"
refuses "$TABLE" library_static OTHER_CPLUSPLUSFLAGS set || flunk "OTHER_CPLUSPLUSFLAGS is not refused for a static library"
# A static library's CONTENTS_FOLDER_PATH is empty: no static library golden prints it.
! refuses "$TABLE" library_static CONTENTS_FOLDER_PATH || flunk "CONTENTS_FOLDER_PATH is refused for a static library"
for k in OTHER_CFLAGS OTHER_LDFLAGS LD_RUNPATH_SEARCH_PATHS CURRENT_PROJECT_VERSION; do
  grep -qxF "$k" "$FX/CATALOG.txt" || flunk "$k is not in CATALOG.txt"
  ! refuses "$TABLE" library_static $k || flunk "$k is refused for a static library"
done
grep -qxF '    {"BUILD_STYLE", ""},' "$TABLE" || flunk "BUILD_STYLE is no empty row"
for k in EFFECTIVE_PLATFORM_NAME TARGET_BUILD_SUBPATH; do
  sed -n '/kChain27/,/^};/p' "$TABLE" | grep -q "^    \"$k\",.*empty on macOS" || flunk "$k is not in the chain, with its reason"
done
for k in BUILD_DIR BUILD_ROOT CONFIGURATION_TEMP_DIR OBJECT_FILE_DIR OBJECT_FILE_DIR_normal PER_VARIANT_OBJECT_FILE_DIR \
  PER_ARCH_OBJECT_FILE_DIR TEMP_ROOT PROJECT_TEMP_ROOT TEMP_DIR BUILD_VARIANTS CURRENT_VARIANT DSTROOT BUILT_PRODUCTS_DIR \
  TARGET_BUILD_DIR SRCROOT; do
  sed -n '/kChain27/,/^};/p' "$TABLE" | grep -q "^    \"$k\"," || flunk "$k is not in the directory chain"
done
for k in CONFIGURATION_BUILD_DIR PROJECT_TEMP_DIR TARGET_TEMP_DIR DERIVED_FILE_DIR SYMROOT; do
  ! sed -n '/kChain27/,/^};/p' "$TABLE" | grep -q "^    \"$k\"," || flunk "$k, which everything derived from it refers to, is in the chain"
done
pass "the unmodelled names and the directory chain are listed"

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
}
# Projects generated from settings-empty: LINES added to its target's build settings.
gen() {  # LINES (pbxproj text, \n-separated): W
  lay settings-empty
  awk -v lines="$1" '/PRODUCT_NAME = "\$\(TARGET_NAME\)";/ && !done { print; n = split(lines, l, "\\\\n"); for (i = 1; i <= n; i++) print "\t\t\t\t" l[i]; done = 1; next } { print }' \
    "$FX/settings-empty/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
}
DIRS="--build-dir $B --sdk-path $S --developer-dir $D"
gen 'MACOSX_DEPLOYMENT_TARGET = 10.9;'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "the generated project takes its lines (10.9: arm64 x86_64)" 'ARCHS = arm64 x86_64'
for v in 10.6 12.4 27.1 10.07 12.0.1; do
  gen "MACOSX_DEPLOYMENT_TARGET = $v;"
  # shellcheck disable=SC2086
  refused "deployment target $v, which no golden shows" "$W" default:27 "MACOSX_DEPLOYMENT_TARGET is $v (target:Release)" \
    'only for 10.7 to 10.15, 11.0, 12.0, 12.3, 13.0, 14.0, 15.0, 26.0, 27.0 and 27.2' -- $DIRS --target Lib "$W/project.xcodeproj"
done
# Each setting that follows the deployment target is refused for one no golden shows, the others set by a level.
gen 'MACOSX_DEPLOYMENT_TARGET = 10.6;\nLLVM_TARGET_TRIPLE_OS_VERSION = macos10.6;\nLLVM_TARGET_TRIPLE_OS_VERSION_NO = macos10.6;'
# shellcheck disable=SC2086
refused "deployment target 10.6 with LLVM_TARGET_TRIPLE_OS_VERSION and its _NO a level's" "$W" 'ARCHS_STANDARD (default:27)' \
  'is 10.6 (target:Release)' -- $DIRS --target Lib "$W/project.xcodeproj"
gen 'MACOSX_DEPLOYMENT_TARGET = 10.6;\nARCHS_STANDARD = x86_64;\nLLVM_TARGET_TRIPLE_OS_VERSION_NO = macos10.6;'
# shellcheck disable=SC2086
refused "deployment target 10.6 with ARCHS_STANDARD and LLVM_TARGET_TRIPLE_OS_VERSION_NO a level's" "$W" \
  'LLVM_TARGET_TRIPLE_OS_VERSION (default:27)' \
  'is 10.6 (target:Release)' -- $DIRS --target Lib "$W/project.xcodeproj"
gen 'MACOSX_DEPLOYMENT_TARGET = 10.6;\nARCHS_STANDARD = x86_64;\nLLVM_TARGET_TRIPLE_OS_VERSION = macos10.6;'
# shellcheck disable=SC2086
refused "deployment target 10.6 with ARCHS_STANDARD and LLVM_TARGET_TRIPLE_OS_VERSION a level's" "$W" \
  'LLVM_TARGET_TRIPLE_OS_VERSION_NO (default:27)' 'is 10.6 (target:Release)' -- $DIRS --target Lib "$W/project.xcodeproj"
gen 'MACOSX_DEPLOYMENT_TARGET = 11.0;'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "deployment target 11.0, settings-deployment-range's: arm64 x86_64" 'ARCHS = arm64 x86_64' \
  'LLVM_TARGET_TRIPLE_OS_VERSION = macos11.0'
gen 'ARCHS = "arm64 i386";\nVALID_ARCHS = arm64;'
# shellcheck disable=SC2086
refused "a level's ARCHS naming what VALID_ARCHS lacks" "$W" ARCHS target:Release VALID_ARCHS -- $DIRS --target Lib "$W/project.xcodeproj"
gen 'ARCHS = "x86_64 arm64";'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "a level's ARCHS VALID_ARCHS holds is kept as written" 'ARCHS = x86_64 arm64'
gen 'VALID_ARCHS = ppc;'
# shellcheck disable=SC2086
refused "VALID_ARCHS leaving ARCHS nothing" "$W" ARCHS VALID_ARCHS target:Release -- $DIRS --target Lib "$W/project.xcodeproj"
gen 'GCC_VERSION = com.apple.compilers.llvmgcc42;'
# shellcheck disable=SC2086
refused "another compiler" "$W" GCC_VERSION llvmgcc42 -- $DIRS --target Lib "$W/project.xcodeproj"
gen 'GCC_VERSION = com.apple.compilers.llvm.clang.1_0;'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "GCC_VERSION set to the default compiler is kept" 'GCC_VERSION = com.apple.compilers.llvm.clang.1_0'
gen 'ENABLE_DEFAULT_HEADER_SEARCH_PATHS = NO;'
# shellcheck disable=SC2086
refused "default header search paths turned off" "$W" HEADER_SEARCH_PATHS ENABLE_DEFAULT_HEADER_SEARCH_PATHS target:Release -- \
  $DIRS --target Lib "$W/project.xcodeproj"
gen 'ENABLE_DEFAULT_SEARCH_PATHS = NO;'
# shellcheck disable=SC2086
refused "default search paths turned off" "$W" ENABLE_DEFAULT_SEARCH_PATHS target:Release -- $DIRS --target Lib "$W/project.xcodeproj"
# IS_UNOPTIMIZED_BUILD where no golden shows it, another level or 0 in another product type: left out, as a default
# no golden shows is, and a reference to it refused, naming the level and the product type.
for row in '2 library.static' '"" library.static' '0 tool'; do
  set -- $row
  gen "GCC_OPTIMIZATION_LEVEL = $1;"
  sed "s/com\.apple\.product-type\.library\.static/com.apple.product-type.$2/" "$W/project.xcodeproj/project.pbxproj" >"$T/pbx" &&
    cp "$T/pbx" "$W/project.xcodeproj/project.pbxproj" || exit 1
  # shellcheck disable=SC2086
  run "$W" $DIRS --target Lib "$W/project.xcodeproj"
  lacks "IS_UNOPTIMIZED_BUILD for GCC_OPTIMIZATION_LEVEL = $1 ($2) is left out" IS_UNOPTIMIZED_BUILD
  # Set empty, it is not printed, as -showBuildSettings prints no empty setting.
  [ "$rc" = 0 ] && grep -qF "GCC_OPTIMIZATION_LEVEL = $1;" "$W/project.xcodeproj/project.pbxproj" &&
    if [ "$1" = '""' ]; then ! grep -q '^GCC_OPTIMIZATION_LEVEL =' "$T/out"; else grep -qxF "GCC_OPTIMIZATION_LEVEL = $1" "$T/out"; fi &&
    grep -qF "productType = \"com.apple.product-type.$2\";" "$W/project.xcodeproj/project.pbxproj" ||
    flunk "GCC_OPTIMIZATION_LEVEL = $1 ($2): not printed as set: exit $rc, $(cut -c1-200 "$T/err")"
  gen "GCC_OPTIMIZATION_LEVEL = $1;\nREF = \"\$(IS_UNOPTIMIZED_BUILD)\";"
  sed "s/com\.apple\.product-type\.library\.static/com.apple.product-type.$2/" "$W/project.xcodeproj/project.pbxproj" >"$T/pbx" &&
    cp "$T/pbx" "$W/project.xcodeproj/project.pbxproj" || exit 1
  _l=$1; [ "$_l" = '""' ] && _l=
  # shellcheck disable=SC2086
  refused "a reference to IS_UNOPTIMIZED_BUILD for GCC_OPTIMIZATION_LEVEL = $1 ($2)" "$W" 'REF (target:Release)' \
    "drydock does not model Xcode 27's IS_UNOPTIMIZED_BUILD for GCC_OPTIMIZATION_LEVEL = $_l (target:Release) in a com.apple.product-type.$2: no golden shows it" \
    -- $DIRS --target Lib "$W/project.xcodeproj"
done
# GCC_OPTIMIZATION_LEVEL assigned under a condition, applying or not: no golden shows whether Xcode derives
# IS_UNOPTIMIZED_BUILD per arch, so it is left out, and a reference to it refused naming the conditioned assignment.
# iTerm2 3.2.9's Nightly sets [arch=*] beside an unconditioned 3; the arch=x86_64 one applies only with --arch.
for row in '"GCC_OPTIMIZATION_LEVEL[arch=x86_64]" = 0;|GCC_OPTIMIZATION_LEVEL[arch=x86_64]|' \
  '"GCC_OPTIMIZATION_LEVEL[arch=x86_64]" = 0;|GCC_OPTIMIZATION_LEVEL[arch=x86_64]|--arch x86_64' \
  'GCC_OPTIMIZATION_LEVEL = 3;\n"GCC_OPTIMIZATION_LEVEL[arch=*]" = 3;|GCC_OPTIMIZATION_LEVEL[arch=*]|'; do
  _set=${row%%|*} _rest=${row#*|}; _key=${_rest%%|*} _arch=${_rest#*|}
  gen "$_set"
  # shellcheck disable=SC2086
  run "$W" $DIRS $_arch --target Lib "$W/project.xcodeproj"
  lacks "IS_UNOPTIMIZED_BUILD for $_key ${_arch:-(no --arch)} is left out" IS_UNOPTIMIZED_BUILD
  gen "$_set\nOTHER_CFLAGS = \"-DU=\$(IS_UNOPTIMIZED_BUILD)\";"
  # shellcheck disable=SC2086
  refused "a reference to IS_UNOPTIMIZED_BUILD for $_key ${_arch:-(no --arch)}" "$W" 'OTHER_CFLAGS (target:Release)' \
    "drydock does not model Xcode 27's IS_UNOPTIMIZED_BUILD for $_key (target:Release): no golden shows whether Xcode derives it per condition" \
    -- $DIRS $_arch --target Lib "$W/project.xcodeproj"
done
# Without --build-dir, a default needing it is not printed, but a level's search path, which the rule puts the
# build directory before, is refused.
lay settings-empty
run "$W" --target Lib "$W/project.xcodeproj"
lacks "without --build-dir the defaults under it are not printed" BUILD_DIR HEADER_SEARCH_PATHS TARGET_TEMP_DIR
has "without --build-dir the others are" 'ALWAYS_SEARCH_USER_PATHS = YES' 'ARCHS = arm64'
gen 'HEADER_SEARCH_PATHS = inc;'
refused "a level's search path without --build-dir" "$W" HEADER_SEARCH_PATHS --build-dir -- --target Lib "$W/project.xcodeproj"

# Product types: the table is checked for a static library, an application, a tool, a framework, a bundle, a dynamic
# library and a unit-test bundle (all three real projects hold one); any other target is refused, naming its type.
for f in iterm2-3.0.15 iterm2-3.2.9 colorpicker-3.2.9; do
  grep -q 'productType = "com.apple.product-type.bundle.unit-test";' "$FX/$f/project.xcodeproj/project.pbxproj" \
    || flunk "$f holds no unit-test bundle"
done
for kind in bundle.ui-testing app-extension; do
  lay settings-empty
  sed "s/com\\.apple\\.product-type\\.library\\.static/com.apple.product-type.$kind/" \
    "$FX/settings-empty/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
  refused "a $kind target" "$W" "com.apple.product-type.$kind" Lib -- --target Lib "$W/project.xcodeproj"
done
# A level referring to a name Xcode sets and drydock does not model is refused, naming both.
gen 'NAME_DEF = "-DNAME=$(FULL_PRODUCT_NAME)";'
# shellcheck disable=SC2086
refused "a reference to an unmodelled name" "$W" NAME_DEF target:Release FULL_PRODUCT_NAME 'does not model' -- \
  $DIRS --target Lib "$W/project.xcodeproj"
gen 'INSTALL_PATH = "$(inherited)/x";'
# shellcheck disable=SC2086
refused "\$(inherited) of an unmodelled name" "$W" INSTALL_PATH target:Release 'does not model' -- $DIRS --target Lib "$W/project.xcodeproj"
gen 'INSTALL_PATH = /opt/x;'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "an unmodelled name a level sets is printed" 'INSTALL_PATH = /opt/x'
# An application target referring to a name its product type gives, which settings-empty's static library does not
# print, is refused (iTerm2's application prints CONTENTS_FOLDER_PATH = iTerm2.app/Contents).
grep -qxF 'CONTENTS_FOLDER_PATH = iTerm2.app/Contents' "$FX/iterm2-3.2.9/golden.settings.iTerm2.Deployment.txt" \
  || flunk "iTerm2's golden does not print its CONTENTS_FOLDER_PATH"
gen 'PLIST_DIR = "$(CONTENTS_FOLDER_PATH)/Resources";'
sed 's/com\.apple\.product-type\.library\.static/com.apple.product-type.application/' "$W/project.xcodeproj/project.pbxproj" >"$T/app.pbxproj"
mv "$T/app.pbxproj" "$W/project.xcodeproj/project.pbxproj"
# shellcheck disable=SC2086
refused "an application's \$(CONTENTS_FOLDER_PATH)" "$W" PLIST_DIR CONTENTS_FOLDER_PATH 'does not model' \
  'for a com.apple.product-type.application' -- $DIRS --target Lib "$W/project.xcodeproj"
gen_as() {  # TYPE LINES: a generated target of product type TYPE
  gen "$2"
  sed "s/com\.apple\.product-type\.library\.static/com.apple.product-type.$1/" "$W/project.xcodeproj/project.pbxproj" >"$T/as.pbxproj"
  mv "$T/as.pbxproj" "$W/project.xcodeproj/project.pbxproj"
}
gen_as application 'VIS = "-DV=$(GCC_SYMBOLS_PRIVATE_EXTERN) -DP=$(GCC_DYNAMIC_NO_PIC)";'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "an application's \$(GCC_SYMBOLS_PRIVATE_EXTERN) and \$(GCC_DYNAMIC_NO_PIC), typed" 'VIS = -DV=YES -DP=NO' \
  'GCC_SYMBOLS_PRIVATE_EXTERN = YES' 'GCC_DYNAMIC_NO_PIC = NO'
gen_as tool 'VIS = "-DV=$(GCC_SYMBOLS_PRIVATE_EXTERN) -DP=$(GCC_DYNAMIC_NO_PIC)";'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "a tool's \$(GCC_DYNAMIC_NO_PIC) is empty, as its goldens print none" 'VIS = -DV=YES -DP='
gen_as bundle.unit-test 'VIS = "$(SKIP_INSTALL) $(ENABLE_TESTING_SEARCH_PATHS)";'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "a unit test's typed defaults" 'VIS = YES YES' "LIBRARY_SEARCH_PATHS = @BUILD@/Release   @DEVELOPER@/Platforms/MacOSX.platform/Developer/usr/lib" \
  "SYSTEM_FRAMEWORK_SEARCH_PATHS =   @DEVELOPER@/Platforms/MacOSX.platform/Developer/Library/Frameworks"
gen_as bundle.unit-test 'ENABLE_TESTING_SEARCH_PATHS = YES;'
# shellcheck disable=SC2086
refused "a unit test whose level sets ENABLE_TESTING_SEARCH_PATHS, even to Xcode's YES" "$W" ENABLE_TESTING_SEARCH_PATHS \
  'testing search paths without it' -- $DIRS --target Lib "$W/project.xcodeproj"
gen_as application 'PRODUCT_BUNDLE_IDENTIFIER = "$(inherited).x";'
# shellcheck disable=SC2086
refused "an application's \$(inherited) of PRODUCT_BUNDLE_IDENTIFIER" "$W" PRODUCT_BUNDLE_IDENTIFIER \
  'no golden of one shows its default' 'for a com.apple.product-type.application' -- $DIRS --target Lib "$W/project.xcodeproj"
gen_as application 'LD_RUNPATH_SEARCH_PATHS = "$(inherited) @executable_path/x";'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "an application's \$(inherited) of LD_RUNPATH_SEARCH_PATHS is empty, as settings-product-types' App" \
  'LD_RUNPATH_SEARCH_PATHS =  @executable_path/x'
gen_as framework 'LD_RUNPATH_SEARCH_PATHS = "$(inherited) @executable_path/x";'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "a framework's \$(inherited) of LD_RUNPATH_SEARCH_PATHS is empty, as ColorPicker's golden" 'LD_RUNPATH_SEARCH_PATHS =  @executable_path/x'
gen 'SEEN_CFP = "[$(CONTENTS_FOLDER_PATH)]";'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "a static library's \$(CONTENTS_FOLDER_PATH) is empty, as no static library golden prints it" 'SEEN_CFP = []'
gen 'CXX_FLAGS_SEEN = "[$(OTHER_CPLUSPLUSFLAGS)]";'
# shellcheck disable=SC2086
refused "\$(OTHER_CPLUSPLUSFLAGS), which Xcode derives from OTHER_CFLAGS" "$W" OTHER_CPLUSPLUSFLAGS 'does not model' -- \
  $DIRS --target Lib "$W/project.xcodeproj"
# A known name no golden prints unassigned is empty (settings-inherited-bottom: OTHER_CFLAGS = $(inherited) -DX is
# " -DX"), and so is one printed empty, BUILD_STYLE, and a user-defined name, as in Xcode (settings-levels:
# LEVEL_NONE_SEEN = [$(LEVEL_NONE)] is []).
grep -qxF 'LEVEL_NONE_SEEN = []' "$FX/settings-levels/golden.settings.Lib.Release.txt" || flunk "settings-levels does not pin an unknown name empty"
grep -qxF 'BUILD_STYLE = ' "$FX/settings-empty/golden.settings.Lib.Release.txt" || flunk "settings-empty does not print BUILD_STYLE empty"
! grep -qxF 'NOT_A_SETTING_X' "$FX/CATALOG.txt" || flunk "NOT_A_SETTING_X is in CATALOG.txt"
gen 'OTHER_LDFLAGS = "$(inherited) -lz";\nSEEN_STYLE = "[$(BUILD_STYLE)]";\nSEEN_USER = "[$(NOT_A_SETTING_X)]";'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "known-empty, printed-empty and user-defined names expand empty" 'OTHER_LDFLAGS =  -lz' 'SEEN_STYLE = []' \
  'SEEN_USER = []'
# A level setting a name of the flattened directory chain is refused, naming it and where it is set.
gen 'EFFECTIVE_PLATFORM_NAME = "-macosx";'
# shellcheck disable=SC2086
refused "EFFECTIVE_PLATFORM_NAME set" "$W" EFFECTIVE_PLATFORM_NAME target:Release 'would not follow' -- \
  $DIRS --target Lib "$W/project.xcodeproj"
gen 'BUILD_DIR = "$(SRCROOT)/build";'
# shellcheck disable=SC2086
refused "BUILD_DIR set" "$W" BUILD_DIR target:Release 'would not follow' -- $DIRS --target Lib "$W/project.xcodeproj"
gen 'CURRENT_VARIANT = profile;'
# shellcheck disable=SC2086
refused "CURRENT_VARIANT set" "$W" CURRENT_VARIANT target:Release -- $DIRS --target Lib "$W/project.xcodeproj"
# CONFIGURATION_BUILD_DIR is not in it: BUILT_PRODUCTS_DIR, and all derived from it, refer to it.
gen 'CONFIGURATION_BUILD_DIR = "$(SRCROOT)/out";'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "CONFIGURATION_BUILD_DIR set moves what refers to it" 'BUILT_PRODUCTS_DIR = @PROJECT@/out' \
  'HEADER_SEARCH_PATHS = @PROJECT@/out/include ' 'SHARED_DERIVED_FILE_DIR = @PROJECT@/out/DerivedSources'
# ARCHS's gates: ENFORCE_VALID_ARCHS YES and EXCLUDED_ARCHS empty, as in every golden; another value is refused, naming
# the gate and where it is set. ONLY_ACTIVE_ARCH NO, or YES as settings-debug's Debug, whose ARCHS prints arm64, its
# ARCHS_STANDARD, on the arm64 runner, and whose build with the capture's ARCHS=x86_64 compiled x86_64: with one
# architecture, ARCHS is that one; with more, or one VALID_ARCHS leaves of more (iTerm2's Development: arm64 x86_64
# less arm64), refused, as no golden shows which Xcode keeps, and another value of it refused.
grep -qxF 'ONLY_ACTIVE_ARCH = YES' "$FX/settings-debug/golden.settings.Lib.Debug.txt" &&
  grep -qxF 'ARCHS = arm64' "$FX/settings-debug/golden.settings.Lib.Debug.txt" &&
  grep -qxF -e '-target' "$FX/settings-debug/golden.flags.Lib.c.txt" && grep -qxF 'x86_64-apple-macos27.2' "$FX/settings-debug/golden.flags.Lib.c.txt" &&
  pass "settings-debug's Debug prints ARCHS = arm64 with ONLY_ACTIVE_ARCH = YES, and compiled x86_64" ||
  flunk "settings-debug's Debug goldens are not as the ONLY_ACTIVE_ARCH rule reads them"
lay settings-debug
# shellcheck disable=SC2086
run "$W" --configuration Debug $DIRS --target Lib "$W/project.xcodeproj"
has "ONLY_ACTIVE_ARCH = YES with ARCHS_STANDARD's one arch" 'ONLY_ACTIVE_ARCH = YES' 'ARCHS = arm64'
gen 'ONLY_ACTIVE_ARCH = YES;\nARCHS = x86_64;'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "ONLY_ACTIVE_ARCH = YES with a level's one arch, as settings-debug built with ARCHS=x86_64" 'ARCHS = x86_64'
gen 'ONLY_ACTIVE_ARCH = YES;\nMACOSX_DEPLOYMENT_TARGET = 10.9;'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "ONLY_ACTIVE_ARCH = YES with ARCHS_STANDARD's two archs, whole, as settings-debug-old's Std" 'ARCHS = arm64 x86_64'
gen 'ONLY_ACTIVE_ARCH = YES;\nARCHS = "x86_64 arm64";'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "ONLY_ACTIVE_ARCH = YES with a level's two archs, whole, as settings-debug-archs' Both" 'ARCHS = x86_64 arm64'
gen 'ONLY_ACTIVE_ARCH = YES;\nVALID_ARCHS = x86_64;\nMACOSX_DEPLOYMENT_TARGET = 10.9;'
# shellcheck disable=SC2086
run "$W" $DIRS --target Lib "$W/project.xcodeproj"
has "ONLY_ACTIVE_ARCH = YES with VALID_ARCHS = x86_64, as settings-debug-old's Valid" 'ARCHS = x86_64'
gen 'ONLY_ACTIVE_ARCH = YES;\nVALID_ARCHS = x86_64;\nARCHS = "x86_64 arm64";'
# shellcheck disable=SC2086
refused "ONLY_ACTIVE_ARCH = YES with a level's ARCHS losing one to VALID_ARCHS" "$W" ARCHS \
  'names an architecture VALID_ARCHS (target:Release) lacks' -- $DIRS --target Lib "$W/project.xcodeproj"
gen 'ONLY_ACTIVE_ARCH = maybe;'
# shellcheck disable=SC2086
refused "ONLY_ACTIVE_ARCH another value" "$W" ARCHS 'ONLY_ACTIVE_ARCH is maybe (target:Release)' 'unless it is NO' -- \
  $DIRS --target Lib "$W/project.xcodeproj"
lay iterm2-3.2.9
run "$W" --xcode 27 --configuration Development $DIRS --target iTerm2 "$W/project.xcodeproj"
has "iTerm2's Development configuration, ONLY_ACTIVE_ARCH = YES, keeps VALID_ARCHS' x86_64" 'ONLY_ACTIVE_ARCH = YES' \
  'ARCHS = x86_64'
gen 'ENFORCE_VALID_ARCHS = NO;'
# shellcheck disable=SC2086
refused "ENFORCE_VALID_ARCHS NO" "$W" ARCHS ENFORCE_VALID_ARCHS target:Release -- $DIRS --target Lib "$W/project.xcodeproj"
gen 'EXCLUDED_ARCHS = x86_64;'
# shellcheck disable=SC2086
refused "EXCLUDED_ARCHS set" "$W" ARCHS EXCLUDED_ARCHS target:Release -- $DIRS --target Lib "$W/project.xcodeproj"

# Eras: the fixtures' LastUpgradeCheck 2700 is Xcode 27's; ColorPicker's 0900 (Xcode 9) and iTerm2's 0700 and 1000
# have no table, so are refused naming the era and the tables drydock has, unless --xcode 27; --xcode 26 is refused.
lay settings-empty
grep -q 'LastUpgradeCheck = 2700;' "$W/project.xcodeproj/project.pbxproj" && run "$W" --target Lib "$W/project.xcodeproj"
has "LastUpgradeCheck 2700 is Xcode 27, without --xcode" 'ALWAYS_SEARCH_USER_PATHS = YES'
refused "--xcode 26" "$W" 'Xcode 26' 'tables for Xcode 27' -- --xcode 26 --target Lib "$W/project.xcodeproj"
refused "--xcode 2700, not a major version" "$W" 'Xcode 2700' -- --xcode 2700 --target Lib "$W/project.xcodeproj"
lay colorpicker-3.2.9
refused "LastUpgradeCheck 0900 without --xcode" "$W" 'LastUpgradeCheck 0900' 'Xcode 9' 'tables for Xcode 27' --xcode -- \
  --target ColorPicker "$W/project.xcodeproj"
run "$W" --xcode 27 --target ColorPicker "$W/project.xcodeproj"
has "LastUpgradeCheck 0900 with --xcode 27" 'DEFAULT_COMPILER = com.apple.compilers.llvm.clang.1_0'
lay iterm2-3.0.15
refused "iTerm2 3.0.15's LastUpgradeCheck 0700 without --xcode" "$W" 'LastUpgradeCheck 0700' 'Xcode 7' -- \
  --configuration Deployment --target iTerm2 "$W/project.xcodeproj"
lay iterm2-3.2.9
refused "iTerm2 3.2.9's LastUpgradeCheck 1000 without --xcode" "$W" 'LastUpgradeCheck 1000' 'Xcode 10' -- \
  --configuration Deployment --target iTerm2 "$W/project.xcodeproj"

# compiler-default: -showBuildSettings prints no GCC_C_LANGUAGE_STANDARD or CLANG_CXX_LANGUAGE_STANDARD when none is
# set, so the table has none, and Xcode 27.2 passes no -std= for them (settings-standards' Default target), where an
# explicit standard is passed as -std=. Which standard Apple clang then uses flags says (flags_test.sh).
lay settings-standards
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Default "$W/project.xcodeproj"
lacks "the standards' compiler-default has no table value" GCC_C_LANGUAGE_STANDARD CLANG_CXX_LANGUAGE_STANDARD
for l in c c++; do
  if grep -q -e '^-std=' "$FX/settings-standards/golden.flags.Default.$l.txt"; then flunk "Default's $l compile line holds a -std="
  elif grep -q -e '^-std=' "$FX/settings-standards/golden.flags.C11.$l.txt"; then pass "Default's $l compile line holds no -std=, C11's does"
  else flunk "C11's $l compile line holds no -std= either"; fi
done

# The man page states the rules.
sed 's/\\-/-/g; s/\\fB//g; s/\\fR//g' "$ROOT/man/drydock-xcode.1" | tr '\n' ' ' >"$T/man"
for want in 'scripts/xcode-defaults.sh' 'an empty GCC_VERSION is DEFAULT_COMPILER' 'keeps only the architectures VALID_ARCHS names' \
  'ARCHS_STANDARD is arm64 x86_64' 'compiler-default' "kept as written (settings-archs' x86_64 and arm64 x86_64)" 'ONLY_ACTIVE_ARCH = YES changes none of it' 'or 10.07 among them, is refused' 'LLVM_TARGET_TRIPLE_OS_VERSION_NO, macosV for those' \
  'directory chain' 'ONLY_ACTIVE_ARCH' 'unit-test' 'does not model' 'EFFECTIVE_PLATFORM_NAME' 'CONTENTS_FOLDER_PATH' \
  'A name Xcode does not know is the project' 'Only a static library' 'no golden of that type shows its default' \
  'composed over an empty default' 'Some names, a compile or the settings bear on, are typed instead' \
  'goldens of a type that disagree leave it refused' 'TEST_LIBRARY_SEARCH_PATHS is refused'; do
  case $(cat "$T/man") in
    (*"$want"*) pass "the man page says $want" ;;
    (*) flunk "the man page does not say $want" ;;
  esac
done

echo "defaults_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: defaults_test.sh'
