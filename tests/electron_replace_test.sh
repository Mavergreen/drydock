#!/bin/sh
# platform: host-agnostic -- the replacement and fixture readers do not run the Mach-O files.
# A replacement is read for one analysis; no app file is changed.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
: "${DRYDOCK_ELECTRON:?}"
PY=$(command -v python3) || exit 1
T=$(mktemp -d "${TMPDIR:-/tmp}/electron-replace.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
mkdir -p "$T/inst/bin" "$T/inst/share/drydock/electron" "$T/inst/share/drydock/loads" \
  "$T/inst/share/drydock/objc" "$T/inst/share/drydock/resources"
cp "$DRYDOCK_ELECTRON" "$T/inst/bin/drydock-electron"
for kind in electron loads objc resources; do
  ln -s "$ROOT/reference/$kind" "$T/inst/share/drydock/$kind/reference"
done
E=$T/inst/bin/drydock-electron
sh "$HERE/electron/make-app.sh" "$T/apps" plain unpacked unpacked-case unpacked-missing main-unpacked-missing universal-asar
APP=$T/apps/unpacked/Sample.app
MISS=$T/apps/unpacked-missing/Sample.app
PATH_IN=Contents/Resources/app.asar/lib/n.node
ORIG=$APP/Contents/Resources/app.asar.unpacked/lib/n.node
cp "$APP/Contents/MacOS/Sample" "$T/new.node"
ln -s new.node "$T/alias.node"
"$PY" - "$T/bad.node" <<'PY'
import sys
open(sys.argv[1], 'wb').write(bytes.fromhex('cffaedfe'))
PY
"$PY" - "$ORIG" "$T/before" <<'PY'
import hashlib, sys
open(sys.argv[2], 'w').write(hashlib.sha256(open(sys.argv[1], 'rb').read()).hexdigest())
PY
"$E" analyze --replace "$PATH_IN=$T/new.node" --report "$T/good.json" "$APP" >"$T/good.sum"
(cd "$T" && "$E" analyze --replace "$PATH_IN=alias.node" --report "$T/alias.json" "$APP" >"$T/alias.sum") || exit 1
"$E" analyze --replace "$PATH_IN=$T/bad.node" --report "$T/bad.json" "$APP" >"$T/bad.sum"
"$E" analyze --replace "$PATH_IN=$T/new.node" --report "$T/missing.json" "$MISS" >"$T/missing.sum"
CASE_PATH=Contents/Resources/app.asar/lib/café.node
"$E" analyze --replace "$CASE_PATH=$T/new.node" --report "$T/case.json" "$T/apps/unpacked-case/Sample.app" >"$T/case.sum"
cp -R "$APP" "$T/fat.app"
FAT=$T/fat.app/Contents/Resources/app.asar.unpacked/lib/n.node
cp "$T/apps/universal-asar/Sample.app/Contents/Frameworks/Electron Framework.framework/Versions/A/Electron Framework" "$FAT"
"$E" analyze --replace "$PATH_IN=$T/new.node" --report "$T/fat.json" "$T/fat.app" >"$T/fat.sum"
"$PY" - "$T" "$PATH_IN" "$ORIG" <<'PY'
import hashlib, json, os, sys
t, path, orig = sys.argv[1:]
digest = lambda p: hashlib.sha256(open(p, 'rb').read()).hexdigest()
for name, absent in [('good', False), ('missing', True)]:
    report = json.load(open(os.path.join(t, name + '.json')))
    rows = report['replaced']
    assert len(rows) == 1, rows
    row = rows[0]
    assert row['path'] == path and row['file'] == 'new.node', row
    assert row['replacement_sha256'] == digest(os.path.join(t, 'new.node')), row
    assert row['original_sha256'] == (None if absent else digest(orig)), row
    addon = [v for v in report['native'] if v['path'] == path]
    assert len(addon) == 1 and addon[0]['sha256'] == row['replacement_sha256'], addon
    assert not any(f['code'] == 'unpacked-missing' and f['place'] == path for f in report['findings']), report['findings']
fat = json.load(open(os.path.join(t, 'fat.json')))
assert fat['replaced'][0]['original_sha256'] == digest(os.path.join(t, 'fat.app/Contents/Resources/app.asar.unpacked/lib/n.node'))
assert [v['slices'] for v in fat['native'] if v['path'] == path] == [['x86_64']]
bad = json.load(open(os.path.join(t, 'bad.json')))
assert bad['replaced'][0]['replacement_sha256'] == digest(os.path.join(t, 'bad.node'))
assert [v['sha256'] for v in bad['native'] if v['path'] == path] == [digest(os.path.join(t, 'bad.node'))]
alias = json.load(open(os.path.join(t, 'alias.json')))
assert alias['replaced'][0]['file'] == 'alias.node'
assert alias['replaced'][0]['replacement_sha256'] == digest(os.path.join(t, 'new.node'))
case = json.load(open(os.path.join(t, 'case.json')))
assert case['replaced'][0]['path'] == 'Contents/Resources/app.asar/lib/café.node'
assert open(os.path.join(t, 'before')).read() == digest(orig)
print('PASS replacement report, relative symlink source, malformed replacement judged, missing and case-variant unpacked entries, thin for fat, unchanged app')
PY

check2() {
  want=$1; shift
  rc=0
  "$E" analyze "$@" >"$T/refused.sum" 2>"$T/refused.err" || rc=$?
  [ "$rc" -eq "$want" ] && [ ! -s "$T/refused.sum" ] || {
    echo "FAIL expected exit $want for $*; got $rc: $(cat "$T/refused.err")" >&2; exit 1;
  }
}
check2 2 --replace "$PATH_IN=$T/absent.node" "$APP"
check2 2 --replace "$PATH_IN=$T" "$APP"
check2 2 --replace "Contents/Resources/app.asar/main.js=$T/new.node" "$APP"
check2 2 --replace "Contents/Resources/app.asar/main.js=$T/new.node" "$T/apps/main-unpacked-missing/Sample.app"
check2 2 --replace "Contents/Resources/no.node=$T/new.node" "$APP"
check2 2 --replace "Contents/Resources/app.asar.unpacked/lib/n.node=$T/new.node" "$APP"
check2 2 --replace "$PATH_IN=$T/new.node" --replace "$PATH_IN=$T/new.node" "$APP"
echo 'PASS refused missing, directory, JavaScript, absent JavaScript, unmatched, physical twin, duplicate'
passed=1
echo 'PASS: electron_replace_test.sh'
