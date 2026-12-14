#!/bin/sh
# platform: host-agnostic -- runs scripts/xcode-goldens.sh --settings with its XCODEBUILD, XCRUN, PLUTIL and GETCONF
#   hooks naming a fake Xcode made here, so no Xcode, /usr/bin shim or plutil is needed; python3 and perl, which the
#   script runs, are the host's. Kept out of the 10.9 guest, which has no python3.
# spec: a capture run that fails for one fixture (its build exits 65) still captures the others, keeps the failed
#   fixture's goldens as they were, and leaves CATALOG.txt and TOOLS as they were (the same inode, no .new file);
#   it exits 1, and its failures file lists the fixture, then "CATALOG.txt: computed, but not rewritten, because of
#   the 1 failures above", then "TOOLS: not rewritten, because of the failures above", in that order and nothing
#   else; the `built` marker, set only once a build's compile lines are read, is not there. Its control, the same run
#   without the failing fixture, exits 0 and rewrites both.
#   A built fixture's goldens: its compile line, its header map, and with `macros NAME...` golden.macros.T.LANG.txt,
#   clang's #define of each NAME, run from the copy, or #undef NAME; with USE_HEADERMAP = NO no map, and a build
#   writing none without it fails; with `under DIR` the copy and the build directory are NAME/DIR, here with a space.
#   `override NAME=VALUE` lines go, in order, after SYMROOT and OBJROOT on that fixture's -showBuildSettings and build
#   alike, and on no other fixture's; `configuration C` lines name configurations holding a space, the first built,
#   each its golden.settings.T.C.txt.
#   Refused before any xcodebuild, naming the fixture: macros for a kind but build, an under line holding a /, an
#   override of SYMROOT, an override value of two words, both configurations and configuration lines, a configuration
#   holding a /.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SCRIPT=$HERE/../scripts/xcode-goldens.sh
FX=$HERE/xcode/fixtures
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-capture.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
T=$(cd -P "$T" && pwd) || exit 1
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

command -v python3 >/dev/null 2>&1 || { echo "FAIL no python3, which the capture script runs"; exit 1; }

# The fake Xcode 27.2 (build 27B52, as TOOLS names it): -showBuildSettings prints seven settings, USE_HEADERMAP NO
# where the project says so; a build fails (exit 65) for settings-levels, and otherwise prints one x86_64 C compile of
# main.c by the fake clang and writes an empty header map, none where the project says USE_HEADERMAP = NO or
# FAKE_NO_MAP. Each call's action, -project and SYMROOT go to calls.log here, and its action, -configuration and
# NAME=VALUE arguments, in order, to args.log. The fake clang, given -E -dM and no -c,
# predefines __STDC_VERSION__ and FAKE_CWD, the directory it runs in. xcrun names an SDK beside it, and one clang
# .xcspec names FAKE_CLANG_OPTION. The fake plutil gives that .xcspec's JSON, and every project's as no objects, so no
# name is a fixture's own; the fake getconf names two directories here.
DEV=$T/Xcode.app/Contents/Developer
CLANG=$DEV/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang
mkdir -p "$DEV/usr/bin" "$DEV/Platforms/MacOSX.platform" "$DEV/SDKs/MacOSX.sdk" "$T/Xcode.app/Contents/PlugIns" \
  "${CLANG%/*}" || exit 1
cat >"$DEV/usr/bin/xcodebuild" <<'EOF'
#!/bin/sh
dev=$(cd "$(dirname "$0")/../.." && pwd -P)
[ "${1:-}" = -version ] && { echo "Xcode 27.2"; echo "Build version 27B52"; exit 0; }
t= c= act= p= sym= ovs=
while [ $# -gt 0 ]; do
  case $1 in
    (-target) t=$2; shift 2 ;;
    (-configuration) c=$2; shift 2 ;;
    (-project) p=$2; shift 2 ;;
    (SYMROOT=*) sym=${1#SYMROOT=}; ovs="$ovs ${1%%=*}"; shift ;;
    (*=*) ovs="$ovs $1"; shift ;;
    (-showBuildSettings) act=show; shift ;;
    (build) act=build; shift ;;
    (*) shift ;;
  esac
done
printf '%s|%s|%s\n' "$act" "$p" "$sym" >>"$dev/../../../calls.log"
printf '%s|%s|%s|%s\n' "${p%/project.xcodeproj}" "$act" "$c" "$ovs" >>"$dev/../../../args.log"
d=${p%/project.xcodeproj} ttd=$sym/project.build/$c/$t.build
grep -q 'USE_HEADERMAP = NO;' "$p/project.pbxproj" && uh=NO || uh=YES
esc() { printf '%s' "$1" | sed 's/ /\\ /g'; }
case $act in
  (show) printf 'Build settings for action build and target %s:\n    CONFIGURATION = %s\n    FAKE_SETTING = yes\n' "$t" "$c"
         printf '    PRODUCT_NAME = %s\n    PROJECT_DIR = %s\n    SDKROOT = %s/SDKs/MacOSX.sdk\n' "$t" "$d" "$dev"
         printf '    TARGET_TEMP_DIR = %s\n    USE_HEADERMAP = %s\n\n' "$ttd" "$uh" ;;
  (build)
    case $p in (*/settings-levels/*) echo "fake xcodebuild: no build here" >&2; exit 65 ;; esac
    printf "CompileC %s %s normal x86_64 c com.apple.compilers.llvm.clang.1_0.compiler (in target '%s' from project 'project')\n" \
      "$(esc "$ttd/main.o")" "$(esc "$d/main.c")" "$t"
    printf '    cd %s\n    %s -x c -target x86_64-apple-macos27.2 -c %s -o %s\n\n' "$(esc "$d")" \
      "$(esc "$dev/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang")" "$(esc "$d/main.c")" "$(esc "$ttd/main.o")"
    mkdir -p "$ttd" || exit 1
    [ "$uh" = NO ] || grep -q FAKE_NO_MAP "$p/project.pbxproj" ||
      { printf 'pamh\001\000\000\000\044\000\000\000\000\000\000\000\001\000\000\000\000\000\000\000'
        printf '\000\000\000\000\000\000\000\000\000\000\000\000'; } >"$ttd/$t-project-headers.hmap" ;;
  (*) exit 64 ;;
esac
EOF
cat >"$CLANG" <<'EOF'
#!/bin/sh
dm=0
for a in "$@"; do case $a in (-dM) dm=1 ;; (-c) exit 3 ;; esac; done
[ "$dm" = 1 ] || exit 0
printf '#define __STDC_VERSION__ 201710L\n#define FAKE_CWD "%s"\n#define __clang__ 1\n' "$(pwd -P)"
EOF
cat >"$DEV/usr/bin/xcrun" <<'EOF'
#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd -P)
[ "$*" = "--sdk macosx --show-sdk-path" ] && { echo "$(dirname "$(dirname "$here")")/SDKs/MacOSX.sdk"; exit 0; }
echo "fake xcrun: $*" >&2
exit 1
EOF
cat >"$DEV/usr/bin/plutil" <<'EOF'
#!/bin/sh
[ $# = 5 ] && [ "$1 $2 $3" = "-convert json -o" ] || { echo "fake plutil: $*" >&2; exit 1; }
case $5 in
  (*/clang.xcspec) echo '[{"Identifier": "com.apple.compilers.llvm.clang.1_0", "Options": [{"Name": "FAKE_CLANG_OPTION"}]}]' ;;
  (*/project.pbxproj) echo '{"objects": {}}' ;;
  (*) echo "fake plutil: cannot read $5" >&2; exit 1 ;;
esac >"$4"
EOF
cat >"$DEV/usr/bin/getconf" <<'EOF'
#!/bin/sh
case $* in
  (DARWIN_USER_CACHE_DIR) echo "${0%/Xcode.app/*}/usercache/" ;;
  (DARWIN_USER_TEMP_DIR) echo "${0%/Xcode.app/*}/usertemp/" ;;
  (*) exit 1 ;;
esac
EOF
chmod +x "$DEV/usr/bin/xcodebuild" "$DEV/usr/bin/xcrun" "$DEV/usr/bin/plutil" "$DEV/usr/bin/getconf" "$CLANG" || exit 1
printf '( { Identifier = "com.apple.compilers.llvm.clang.1_0"; Options = ( { Name = FAKE_CLANG_OPTION; } ); } )\n' \
  >"$T/Xcode.app/Contents/PlugIns/clang.xcspec"

# A fixtures tree: TOOLS, CATALOG.txt and three settings fixtures, settings-empty and settings-deployment shown
# (settings-empty's capture.txt made kind show, which the fake can capture) and settings-levels built.
setup() {
  rm -rf "$T/fx" "$T/root" "$T/tmp" "$T/levels.before" && mkdir -p "$T/fx" "$T/root" "$T/tmp" || return 1
  cp "$FX/TOOLS" "$FX/CATALOG.txt" "$T/fx/" || return 1
  for f in settings-empty settings-deployment settings-levels; do cp -R "$FX/$f" "$T/fx/$f" || return 1; done
  printf 'kind show\nconfigurations Release\n' >"$T/fx/settings-empty/capture.txt"
  ls -i "$T/fx/TOOLS" "$T/fx/CATALOG.txt" >"$T/inodes"
  cp "$T/fx/TOOLS" "$T/TOOLS.before" && cp "$T/fx/CATALOG.txt" "$T/CATALOG.before" &&
    cp -R "$T/fx/settings-levels" "$T/levels.before"
}
capture() {  # FIXTURE...: rc, $T/out, $T/err
  rc=0
  (cd "$T/fx" && env DEVELOPER_DIR="$DEV" XCODEBUILD="$DEV/usr/bin/xcodebuild" XCRUN="$DEV/usr/bin/xcrun" \
    PLUTIL="$DEV/usr/bin/plutil" GETCONF="$DEV/usr/bin/getconf" XCODE_GOLDENS_ROOT="$T/root" TMPDIR="$T/tmp" \
    perl -e 'alarm shift; exec @ARGV or exit 127' 120 sh "$SCRIPT" --settings "$@") >"$T/out" 2>"$T/err" || rc=$?
}
same() { cmp -s "$1" "$2"; }

# The control: every fixture captured, so CATALOG.txt and TOOLS are rewritten.
setup || { echo "FAIL could not copy the fixtures"; exit 1; }
capture settings-empty settings-deployment
if [ "$rc" = 0 ] && grep -qx FAKE_CLANG_OPTION "$T/fx/CATALOG.txt" && grep -qx FAKE_SETTING "$T/fx/CATALOG.txt" &&
  [ "$(ls -i "$T/fx/TOOLS" "$T/fx/CATALOG.txt")" != "$(cat "$T/inodes")" ] &&
  grep -qx 'FAKE_SETTING = yes' "$T/fx/settings-deployment/golden.settings.Lib.Release.txt"; then
  pass "control: a run with no failure captures, and rewrites CATALOG.txt and TOOLS"
else
  flunk "control: exit $rc, $(tail -5 "$T/err" | tr '\n' ' ')"
fi

# One fixture's build fails.
setup || { echo "FAIL could not copy the fixtures"; exit 1; }
capture settings-empty settings-levels settings-deployment
F=$T/root/settings/logs/failures
[ "$rc" = 1 ] && pass "a run with a failing fixture exits 1" || flunk "a failing fixture: exit $rc, $(tail -5 "$T/err" | tr '\n' ' ')"
grep -qx 'FAKE_SETTING = yes' "$T/fx/settings-deployment/golden.settings.Lib.Release.txt" &&
  grep -qx 'FAKE_SETTING = yes' "$T/fx/settings-empty/golden.settings.Lib.Release.txt" &&
  pass "the fixtures before and after the failing one are captured" || flunk "the other fixtures were not captured"
diff -r "$T/levels.before" "$T/fx/settings-levels" >/dev/null && pass "the failing fixture's goldens are as they were" ||
  flunk "the failing fixture changed: $(diff -r "$T/levels.before" "$T/fx/settings-levels" | head -5 | tr '\n' ' ')"
same "$T/TOOLS.before" "$T/fx/TOOLS" && same "$T/CATALOG.before" "$T/fx/CATALOG.txt" &&
  [ "$(ls -i "$T/fx/TOOLS" "$T/fx/CATALOG.txt")" = "$(cat "$T/inodes")" ] && [ ! -e "$T/fx/CATALOG.txt.new" ] &&
  [ ! -e "$T/fx/TOOLS.new" ] && pass "CATALOG.txt and TOOLS are left as they were, the same files, no .new" ||
  flunk "CATALOG.txt or TOOLS was rewritten, or a .new left"
if [ -f "$F" ] && [ "$(wc -l <"$F" | tr -d ' ')" = 3 ] &&
  sed -n 1p "$F" | grep -q '^settings-levels: the build of Lib Release exited 65 (log: .*) (logs: .*/settings-levels)$' &&
  [ "$(sed -n 2p "$F")" = "CATALOG.txt: computed, but not rewritten, because of the 1 failures above" ] &&
  [ "$(sed -n 3p "$F")" = "TOOLS: not rewritten, because of the failures above" ]; then
  pass "the failures file names the fixture, then CATALOG.txt, then TOOLS, and nothing else"
else
  flunk "the failures file: $(cat "$F" 2>/dev/null | tr '\n' '|')"
fi
grep -qF "xcode-goldens: 1 failures, and CATALOG.txt and TOOLS left as they were (all in $F):" "$T/err" &&
  pass "stderr says so" || flunk "stderr: $(tail -5 "$T/err" | tr '\n' ' ')"
[ ! -e "$T/root/settings/built" ] && [ ! -e "$T/root/settings/fallback-used" ] &&
  pass "no built marker, as no build's compile lines were read" || flunk "a marker was set: $(ls "$T/root/settings")"

# Built fixtures: each a project, main.c and Lib, its capture.txt and project text as given.
built() {  # NAME CAPTURE PBXPROJ
  mkdir -p "$T/fx/$1/project.xcodeproj" || return 1
  printf '%s\n' "$3" >"$T/fx/$1/project.xcodeproj/project.pbxproj" && echo Lib >"$T/fx/$1/targets.txt" &&
    echo 'int fixture_main(void) { return 0; }' >"$T/fx/$1/main.c" && printf '%s\n' "$2" >"$T/fx/$1/capture.txt"
}
B='kind build
configurations Release
languages Lib c'
setup && rm -f "$T/calls.log" "$T/args.log" &&
  built settings-fakebuilt "$B
macros __STDC_VERSION__ __cplusplus FAKE_CWD" '// fake' &&
  built settings-fakenomap "$B" '// USE_HEADERMAP = NO;' &&
  built settings-fakespaced "$B
under with space
macros FAKE_CWD" '// fake' &&
  built settings-fakeoverride "$B
override ARCHS=x86_64
override FAKE_TWO=2" '// fake' &&
  built settings-fakeconfig 'kind build
configuration R -DEVIL=1
configuration Other
languages Lib c' '// fake' || { echo "FAIL could not make the built fixtures"; exit 1; }
capture settings-empty settings-fakebuilt settings-fakenomap settings-fakespaced settings-fakeoverride settings-fakeconfig
G=$T/fx/settings-fakebuilt
[ "$rc" = 0 ] && pass "built fixtures: the run exits 0" || flunk "built fixtures: exit $rc, $(tail -5 "$T/err" | tr '\n' ' ')"
printf '%s\n' @DEVELOPER@/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang -x c -target x86_64-apple-macos27.2 -c \
  @PROJECT@/main.c >"$T/want.flags"
printf '%s\n' '#define __STDC_VERSION__ 201710L' '#undef __cplusplus' '#define FAKE_CWD "@PROJECT@"' >"$T/want.macros"
same "$G/golden.flags.Lib.c.txt" "$T/want.flags" && pass "the compile line, its plumbing dropped" ||
  flunk "golden.flags.Lib.c.txt: $(cat "$G/golden.flags.Lib.c.txt" 2>/dev/null | tr '\n' ' ')"
same "$G/golden.macros.Lib.c.txt" "$T/want.macros" &&
  pass "golden.macros: clang's #define of each name, #undef of one it lacks, run from the copy" ||
  flunk "golden.macros.Lib.c.txt: $(cat "$G/golden.macros.Lib.c.txt" 2>/dev/null | tr '\n' '|')"
[ -f "$G/golden.hmap.Lib.project-headers.txt" ] && [ ! -s "$G/golden.hmap.Lib.project-headers.txt" ] &&
  [ ! -e "$T/fx/settings-fakenomap/golden.macros.Lib.c.txt" ] && pass "the empty header map, and no macros unasked" ||
  flunk "settings-fakebuilt's map, or macros unasked: $(ls "$G" "$T/fx/settings-fakenomap" | tr '\n' ' ')"
N=$T/fx/settings-fakenomap
[ -f "$N/golden.flags.Lib.c.txt" ] && ! ls "$N"/golden.hmap.* >/dev/null 2>&1 &&
  grep -qx 'USE_HEADERMAP = NO' "$N/golden.settings.Lib.Release.txt" && pass "USE_HEADERMAP = NO: no map, and no failure" ||
  flunk "settings-fakenomap: $(ls "$N" | tr '\n' ' ')"
grep -F '/settings-fakespaced' "$T/calls.log" >"$T/spaced.calls"
if [ "$(wc -l <"$T/spaced.calls" | tr -d ' ')" = 2 ] &&
  ! grep -vE '\|.*/settings-fakespaced/with space/project\.xcodeproj\|.*/settings-fakespaced/with space$' "$T/spaced.calls" >/dev/null &&
  grep -qx 'PROJECT_DIR = @PROJECT@' "$T/fx/settings-fakespaced/golden.settings.Lib.Release.txt" &&
  grep -qxF '#define FAKE_CWD "@PROJECT@"' "$T/fx/settings-fakespaced/golden.macros.Lib.c.txt"; then
  pass "under with space: the copy and SYMROOT in NAME/with space, both @PROJECT@ and @BUILD@"
else flunk "under with space: $(tr '\n' ' ' <"$T/spaced.calls")"; fi

grep '/settings-fakeoverride|' "$T/args.log" >"$T/override.args"
if [ "$(wc -l <"$T/override.args" | tr -d ' ')" = 2 ] && grep -q '|show|Release| SYMROOT OBJROOT=[^ ]* ARCHS=x86_64 FAKE_TWO=2$' "$T/override.args" &&
  grep -q '|build|Release| SYMROOT OBJROOT=[^ ]* ARCHS=x86_64 FAKE_TWO=2$' "$T/override.args" &&
  ! grep -v '/settings-fakeoverride|' "$T/args.log" | grep -qE 'ARCHS|FAKE_TWO'; then
  pass "override lines: after SYMROOT and OBJROOT, in order, on -showBuildSettings and the build, and that fixture's alone"
else flunk "override lines: $(tr '\n' ' ' <"$T/args.log")"; fi
C=$T/fx/settings-fakeconfig
if grep -qx 'CONFIGURATION = R -DEVIL=1' "$C/golden.settings.Lib.R -DEVIL=1.txt" 2>/dev/null &&
  grep -qx 'CONFIGURATION = Other' "$C/golden.settings.Lib.Other.txt" 2>/dev/null &&
  [ "$(grep -c '/settings-fakeconfig|' "$T/args.log")" = 3 ] && grep -q '/settings-fakeconfig|build|R -DEVIL=1|' "$T/args.log" &&
  [ -f "$C/golden.flags.Lib.c.txt" ]; then
  pass "configuration lines: one -configuration each, its golden named for it, the first built"
else flunk "configuration lines: $(ls "$C" | tr '\n' ' '); $(grep fakeconfig "$T/args.log" | tr '\n' ' ')"; fi

# Refused: a build that writes no map without USE_HEADERMAP = NO; macros for kind show; an under line with a /.
setup && rm -f "$T/calls.log" && built settings-fakemapless "$B" '// FAKE_NO_MAP' &&
  built settings-fakeshowmacros 'kind show
configurations Release
macros FAKE_CWD' '// fake' &&
  built settings-fakeslash 'kind show
configurations Release
under a/b' '// fake' &&
  built settings-fakesymroot 'kind show
configurations Release
override SYMROOT=elsewhere' '// fake' &&
  built settings-faketwowords 'kind show
configurations Release
override ARCHS=x86_64 arm64' '// fake' &&
  built settings-fakebothconfigs 'kind show
configurations Release
configuration R S' '// fake' &&
  built settings-fakeconfigslash 'kind show
configuration R/S' '// fake' || { echo "FAIL could not make the refused fixtures"; exit 1; }
capture settings-empty settings-fakemapless settings-fakeshowmacros settings-fakeslash settings-fakesymroot \
  settings-faketwowords settings-fakebothconfigs settings-fakeconfigslash
F=$T/root/settings/logs/failures
[ "$rc" = 1 ] && grep -q '^settings-fakemapless: the build of Lib wrote no .hmap in ' "$F" &&
  grep -q '^settings-fakeshowmacros: capture.txt names macros, but its kind is show, not build ' "$F" &&
  grep -q "^settings-fakeslash: capture.txt's under line is not one directory name " "$F" &&
  grep -q "^settings-fakesymroot: capture.txt overrides SYMROOT, which the capture sets " "$F" &&
  grep -q "^settings-faketwowords: capture.txt's override line is not NAME=VALUE, VALUE one word " "$F" &&
  grep -q "^settings-fakebothconfigs: capture.txt has both configurations and configuration lines " "$F" &&
  grep -q "^settings-fakeconfigslash: configuration 'R/S' does not make a golden's file name " "$F" &&
  pass "refused: no map without USE_HEADERMAP = NO, macros for kind show, under a/b, override SYMROOT or of two words, both configuration forms, a configuration with a /" ||
  flunk "refusals: exit $rc, $(tr '\n' '|' <"$F" 2>/dev/null)"
[ "$(grep -cE '/settings-fake(showmacros|slash|symroot|twowords|bothconfigs|configslash)/' "$T/calls.log")" = 0 ] &&
  pass "and no xcodebuild ran for the six capture.txt refusals" ||
  flunk "xcodebuild ran for a refused capture.txt: $(grep -E 'showmacros|slash|symroot|twowords|bothconfigs' "$T/calls.log" | head -2 | tr '\n' ' ')"

echo "xcode_goldens_capture_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: xcode_goldens_capture_test.sh'
