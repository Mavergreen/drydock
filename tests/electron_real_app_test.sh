#!/bin/sh
# platform: host-agnostic -- inspect checksum-pinned real Electron apps without running them.
set -u
: "${DRYDOCK_ELECTRON:?CTest names the built tool}"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
PY=$(command -v python3) || PY=$(command -v python) || { echo 'FAIL: no python3 or python' >&2; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/electron-real.XXXXXX") || exit 1
passed=
trap 'rc=$?; chmod -R u+rwx "$T"; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT

PASEO=$(sh "$ROOT/tests/lib/pinned-input.sh" fetch Paseo-0.21.5-x64.zip) || exit $?
STOCK=$(sh "$ROOT/tests/lib/pinned-input.sh" fetch electron-v4.0.0-darwin-x64.zip) || exit $?
mkdir -p "$T/paseo" "$T/stock" "$T/inst/bin" || exit 1
unzip -qq "$PASEO" -d "$T/paseo" || exit 1
unzip -qq "$STOCK" -d "$T/stock" || exit 1
cp "$DRYDOCK_ELECTRON" "$T/inst/bin/drydock-electron" || exit 1
for kind in electron loads objc resources; do
  mkdir -p "$T/inst/share/drydock/$kind" || exit 1
  ln -s "$ROOT/reference/$kind" "$T/inst/share/drydock/$kind/reference" || exit 1
done
E=$T/inst/bin/drydock-electron
"$E" analyze --report "$T/paseo.json" "$T/paseo/Paseo.app" >"$T/paseo.sum" || exit 1
"$E" analyze --report "$T/stock.json" "$T/stock/Electron.app" >"$T/stock.sum" || exit 1

"$PY" - "$T/paseo.json" "$T/stock.json" <<'PY'
import json, sys
p, stock = [json.load(open(name)) for name in sys.argv[1:]]
assert (p['electron']['version'], p['electron']['chrome'], p['electron']['node']) == (
    '44.12.2', '152.0.7977.169', '24.23.0')
assert p['fuses'] == ['cookie_encryption=off', 'embedded_asar_integrity_validation=off',
                      'grant_file_protocol_extra_privileges=on', 'load_browser_process_specific_v8_snapshot=off',
                      'node_cli_inspect=on', 'node_options=on', 'only_load_app_from_asar=off', 'run_as_node=on',
                      'wasm_trap_handlers=on']
assert p['payload']['root'] == p['payload']['chosen'] == 'Contents/Resources/app.asar'
assert p['payload']['main'] == 'dist/main.js'
codes = [f['code'] for f in p['findings']]
assert codes.count('unpacked-missing') == 11, codes
assert not set(codes) & {'unpacked-unlisted', 'unpacked-differs', 'names-collide'}, codes
assert any(n['code'] == 'updater' for n in p['notes'])
assert not any(f['place'] == 'Contents/MacOS/Paseo' for f in p['findings'])
removed = p['removed']
for framework in ('Squirrel', 'Mantle', 'ReactiveObjC'):
    assert any(framework + '.framework/' in x['path'] and x['reason'] == 'Only Electron loads it.'
               for x in removed), framework

expected = {
    'node_modules/@esbuild/darwin-x64/bin/esbuild': ('helper', 'native-floor'),
    'node_modules/@msgpackr-extract/msgpackr-extract-darwin-x64/node.napi.glibc.node': ('addon', 'native-floor'),
    'node_modules/esbuild/bin/esbuild': ('helper', 'native-floor'),
    'node_modules/node-pty/prebuilds/darwin-x64/pty.node': ('addon', 'native-cxx-runtimes'),
    'node_modules/node-pty/prebuilds/darwin-x64/spawn-helper': ('helper', 'native-code-signature'),
    'node_modules/sherpa-onnx-darwin-x64/libonnxruntime.1.23.2.dylib': ('library', 'native-chained-fixups'),
    'node_modules/sherpa-onnx-darwin-x64/libonnxruntime.dylib': ('library', 'native-chained-fixups'),
    'node_modules/sherpa-onnx-darwin-x64/libsherpa-onnx-c-api.dylib': ('library', 'native-floor'),
    'node_modules/sherpa-onnx-darwin-x64/libsherpa-onnx-cxx-api.dylib': ('library', 'native-floor'),
    'node_modules/sherpa-onnx-darwin-x64/sherpa-onnx.node': ('addon', 'native-floor'),
}
prefix = 'Contents/Resources/app.asar/'
got = {}
assert len(p['native']) == len(expected), len(p['native'])
for row in p['native']:
    assert row['path'].startswith(prefix), row
    assert row['path'][len(prefix):] not in got, row
    issues = [f['code'] for f in p['findings'] if f['place'] == row['path']]
    assert row['outcome'] == 'unresolved' and len(issues) == 1, row
    got[row['path'][len(prefix):]] = (row['kind'], issues[0])
assert got == expected, (got, expected)
assert stock['electron']['version'] == '4.0.0'
assert stock['payload']['root'] is None and stock['payload']['chosen'] is None, stock['payload']
assert any(a['path'] == 'Contents/Resources/default_app.asar' for a in stock['archives'])
assert any(f['code'] == 'no-payload' and f['place'] == 'Contents/Resources' for f in stock['findings'])
print('PASS pinned Paseo 0.21.5 native, payload, and file accounting; stock Electron 4 no payload')
PY
rc=$?
[ "$rc" -eq 0 ] || exit "$rc"
passed=1
echo 'PASS: electron_real_app_test.sh'
