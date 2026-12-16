#!/bin/sh
# platform: macOS-only -- build the contributor tools with the native SDK.
set -eu
[ "${1:-}" = rewrite ] || { echo "usage: sh tests/standalone.sh rewrite" >&2; exit 2; }
cd "$(dirname "$0")/.."
T=$(mktemp -d "${TMPDIR:-/tmp}/drydock-standalone.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT

unset CMAKE_PREFIX_PATH MavericksShipyard_DIR MavericksShipyard_ROOT SHIPYARD_SCRIPTS CLANG22
unset CMAKE_TOOLCHAIN_FILE CMAKE_GENERATOR DRYDOCK_MACHO_REWRITE_COMPAT_DIR
mkdir "$T/deny"
for tool in curl wget git; do
    cat >"$T/deny/$tool" <<'DENY'
#!/bin/sh
echo "$0" >>"$ATTEMPTS"
exit 1
DENY
    chmod +x "$T/deny/$tool"
done
cmake_dir=$(dirname "$(command -v cmake)")
export PATH="$T/deny:/usr/bin:/bin:/usr/sbin:/sbin:$cmake_dir" ATTEMPTS="$T/downloads"
export CC=/usr/bin/clang
export http_proxy=http://127.0.0.1:1 https_proxy=http://127.0.0.1:1
configure() {
    cmake -S . -B "$T/$1" -DCMAKE_DISABLE_FIND_PACKAGE_MavericksShipyard=TRUE \
        -DDRYDOCK_STANDALONE="$2" -DDRYDOCK_BUILD_UPDATER="$3"
}
configure build rewrite OFF
cmake --build "$T/build" --parallel 4
cd "$T/build"
ctest -N -L standalone >"$T/tests"
grep -q standalone_rewrite "$T/tests"
ctest -L standalone --output-on-failure
cd - >/dev/null
if configure bad full OFF >"$T/log" 2>&1; then exit 1; fi
grep -q DRYDOCK_STANDALONE "$T/log"
if configure updater rewrite ON >"$T/log" 2>&1; then exit 1; fi
grep -q DRYDOCK_BUILD_UPDATER "$T/log"
[ ! -e "$ATTEMPTS" ] || { cat "$ATTEMPTS" >&2; exit 1; }
passed=1
echo 'PASS: standalone.sh'
