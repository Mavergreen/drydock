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

# The fake Xcode 27.2 (build 27B52, as TOOLS names it): -showBuildSettings prints four settings, a build fails
# (exit 65), xcrun names an SDK beside it, and one clang .xcspec names FAKE_CLANG_OPTION. The fake plutil gives that
# .xcspec's JSON, and every project's as no objects, so no name is a fixture's own; the fake getconf names two
# directories here.
DEV=$T/Xcode.app/Contents/Developer
mkdir -p "$DEV/usr/bin" "$DEV/Platforms/MacOSX.platform" "$DEV/SDKs/MacOSX.sdk" "$T/Xcode.app/Contents/PlugIns" || exit 1
cat >"$DEV/usr/bin/xcodebuild" <<'EOF'
#!/bin/sh
dev=$(cd "$(dirname "$0")/../.." && pwd -P)
[ "${1:-}" = -version ] && { echo "Xcode 27.2"; echo "Build version 27B52"; exit 0; }
t= c= act=
while [ $# -gt 0 ]; do
  case $1 in
    (-target) t=$2; shift 2 ;;
    (-configuration) c=$2; shift 2 ;;
    (-showBuildSettings) act=show; shift ;;
    (build) act=build; shift ;;
    (*) shift ;;
  esac
done
case $act in
  (show) printf 'Build settings for action build and target %s:\n    CONFIGURATION = %s\n    FAKE_SETTING = yes\n' "$t" "$c"
         printf '    PRODUCT_NAME = %s\n    SDKROOT = %s/SDKs/MacOSX.sdk\n\n' "$t" "$dev" ;;
  (build) echo "fake xcodebuild: no build here" >&2; exit 65 ;;
  (*) exit 64 ;;
esac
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
chmod +x "$DEV/usr/bin/xcodebuild" "$DEV/usr/bin/xcrun" "$DEV/usr/bin/plutil" "$DEV/usr/bin/getconf" || exit 1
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

echo "xcode_goldens_capture_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: xcode_goldens_capture_test.sh'
