#!/bin/sh
# platform: macOS-only -- the fixture links Cocoa and WebKit and reads the system WebKit bundle.
set -eu
umask 077
unset NODE_OPTIONS NODE_PATH NODE_COMPILE_CACHE NODE_V8_COVERAGE
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd -P)
mode=compare
dest="$here/expected/cli.json"
case $# in
    0) ;;
    2) [ "$1" = --capture ] || { echo 'usage: cli-baseline.sh [--capture /new/file]' >&2; exit 2; }
       mode=capture; dest=$2 ;;
    *) echo 'usage: cli-baseline.sh [--capture /new/file]' >&2; exit 2 ;;
esac
node=$(command -v node) || { echo 'blocked: fixture Node 24 required' >&2; exit 1; }
case $node in /*) ;; *) echo 'blocked: fixture node must have an absolute path' >&2; exit 1 ;; esac
[ "$("$node" -p 'process.versions.node.split(".")[0]')" = 24 ] || { echo 'blocked: fixture Node 24 required' >&2; exit 1; }
check="$here/check-cli.cjs"
[ "$mode" != capture ] || "$node" "$check" candidate "$dest"
parent=$("$node" "$check" scratch "${TMPDIR:-/tmp}")
run=$(mktemp -d "$parent/electron-cli.XXXXXX")
echo "Raw evidence: $run"
mkdir "$run/tmp" "$run/home"
export HOME="$run/home" TMPDIR="$run/tmp" CFFIXED_USER_HOME="$run/home"
export CLANG_MODULE_CACHE_PATH="$run/tmp/clang-modules"
stage='blocked preparing the reference'
trap 'rc=$?; if [ "$rc" -ne 0 ]; then echo "$stage; see $run" >&2; fi; exit $rc' EXIT

sh "$here/export-reference.sh" "$run/pristine" > "$run/export-pristine.log" 2>&1
"$node" "$check" prerequisite "$run"

sh "$here/export-reference.sh" "$run/reference" > "$run/export-reference.log" 2>&1
cd "$run/reference"
mkdir -p vendor runtime/prebuilt
cp "$node" vendor/node
if ! {
    /usr/bin/clang -fblocks -mmacosx-version-min=10.9 runtime/host/*.m \
        -o runtime/prebuilt/electron-webkit-host -framework Cocoa -framework WebKit \
        -framework Security -framework IOKit -framework Carbon -framework QuartzCore \
        -framework ApplicationServices -framework CoreServices
} > "$run/build.log" 2>&1; then
    echo "blocked: upstream host compilation failed; see $run/build.log" >&2
    exit 1
fi
stage='blocked checking the environment (environment.log)'
webkit=/System/Library/Frameworks/WebKit.framework/Versions/Current
{
    sw_vers
    "$node" --version
    vendor/node --version
    /usr/bin/clang --version
    /usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$webkit/Resources/Info.plist"
    shasum -a 256 "$node" vendor/node /usr/bin/clang "$(xcrun -f clang)" "$webkit/WebKit" \
        "$webkit/Resources/Info.plist" runtime/prebuilt/electron-webkit-host
    cmp "$node" vendor/node
} > "$run/environment.log" 2>&1
stage='incomplete CLI observation'
"$node" "$check" observe "$run"
stage="failed CLI $mode"
"$node" "$check" "$mode" "$run/observations.json" "$dest"
