#!/bin/sh
# A test-only Electron binary forces fchdir(saved) to fail, then restores through a backup descriptor.
set -eu
: "${DRYDOCK_ELECTRON_CWD_TEST:?CTest names the fault-enabled binary}"
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/electron-cwd-failure.XXXXXX")
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/inst/bin" "$T/inst/share/drydock/electron" "$T/inst/share/drydock/loads" \
  "$T/inst/share/drydock/objc" "$T/inst/share/drydock/resources" "$T/apps"
cp "$DRYDOCK_ELECTRON_CWD_TEST" "$T/inst/bin/drydock-electron"
ln -s "$ROOT/reference/electron" "$T/inst/share/drydock/electron/reference"
ln -s "$ROOT/reference/loads" "$T/inst/share/drydock/loads/reference"
ln -s "$ROOT/reference/objc" "$T/inst/share/drydock/objc/reference"
ln -s "$ROOT/reference/resources" "$T/inst/share/drydock/resources/reference"
sh "$HERE/electron/make-app.sh" "$T/apps" plain
E=$T/inst/bin/drydock-electron
APP=$T/apps/plain/Sample.app
"$E" analyze "$APP" >"$T/control.out" 2>"$T/control.err"
[ ! -s "$T/control.err" ]
rc=0
DRYDOCK_EJ_FAIL_RESTORE=1 "$E" analyze "$APP" >"$T/fault.out" 2>"$T/fault.err" || rc=$?
[ "$rc" -eq 5 ] || { echo "FAIL: forced cwd restore exit $rc, expected 5" >&2; cat "$T/fault.err" >&2; exit 1; }
[ ! -s "$T/fault.out" ] || { echo 'FAIL: summary was written after cwd restore failure' >&2; exit 1; }
grep -Fq 'source reading could not preserve the working directory.' "$T/fault.err" || {
  echo 'FAIL: missing cwd restore failure message' >&2; cat "$T/fault.err" >&2; exit 1;
}
echo 'PASS forced cwd restore failure: exit 5 and accurate message'
