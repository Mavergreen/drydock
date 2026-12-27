#!/bin/sh
# platform: host-agnostic -- src/electron/framework.c on the frameworks of stock Electron 4.0.0 and Paseo 0.21.5, x64,
#   fetched by digest (tests/lib/pinned-input.sh) and read inside their zips. Skips (77) only when a zip is neither
#   cached nor fetchable, which no CI job allows (DRYDOCK_REQUIRE_INPUTS=1).
#   usage: electron_real_framework_test.sh   (DRYDOCK_ELECTRON_FRAMEWORK_TEST names the electron_framework_test to run)
set -u
: "${DRYDOCK_ELECTRON_FRAMEWORK_TEST:?names the built electron_framework_test (CTest sets it)}"
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
passed=
trap 'rc=$?; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0

check() { # NAME WANT
  zip=$(sh "$ROOT/tests/lib/pinned-input.sh" fetch "$1") || { rc=$?; [ "$fails" -eq 0 ] || rc=1; exit "$rc"; }
  got=$("$DRYDOCK_ELECTRON_FRAMEWORK_TEST" "$ROOT/reference/electron" "$zip" 2>&1)
  if [ "$got" = "$2" ]; then echo "PASS $1"; else printf 'FAIL %s:\n%s\nwanted:\n%s\n' "$1" "$got" "$2"; fails=$((fails + 1)); fi
}

check electron-v4.0.0-darwin-x64.zip 'electron 4.0.0
chrome 69.0.3497.106
node 10.11.0
fuses'
check Paseo-0.21.5-x64.zip 'electron 44.12.2
chrome 152.0.7977.169
node 24.23.0
fuses run_as_node=on cookie_encryption=off node_options=on node_cli_inspect=on embedded_asar_integrity_validation=off only_load_app_from_asar=off load_browser_process_specific_v8_snapshot=off grant_file_protocol_extra_privileges=on wasm_trap_handlers=on'

[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: electron_real_framework_test.sh'
