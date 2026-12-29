#!/bin/sh
# platform: host-agnostic -- clang22 builds a Mach-O addon; nothing built here runs.
set -eu
: "${DRYDOCK_ELECTRON:?CTest names the built tool}"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/electron-native.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
. "$ROOT/tests/lib/toolchain.sh"
mkdir -p "$T/inst/bin" "$T/inst/share/drydock/electron" "$T/inst/share/drydock/loads" \
  "$T/inst/share/drydock/objc" "$T/inst/share/drydock/resources"
cp "$DRYDOCK_ELECTRON" "$T/inst/bin/drydock-electron"
for part in electron loads objc resources; do
  ln -s "$ROOT/reference/$part" "$T/inst/share/drydock/$part/reference"
done
sh "$ROOT/tests/electron/make-app.sh" "$T/apps" plain
APP=$T/apps/plain/Sample.app
mkdir -p "$T/apps/bad" "$T/apps/module" "$T/apps/renamed" "$T/apps/fat" "$T/apps/nib" \
  "$T/apps/storyboard" "$T/apps/ambiguous" "$T/apps/lookup" "$T/apps/api99"
cp -R "$APP" "$T/apps/bad/Sample.app"
cp -R "$APP" "$T/apps/module/Sample.app"
cp -R "$APP" "$T/apps/renamed/Sample.app"
cp -R "$APP" "$T/apps/fat/Sample.app"
cp -R "$APP" "$T/apps/nib/Sample.app"
cp -R "$APP" "$T/apps/storyboard/Sample.app"
cp -R "$APP" "$T/apps/ambiguous/Sample.app"
cp -R "$APP" "$T/apps/lookup/Sample.app"
cp -R "$APP" "$T/apps/api99/Sample.app"
printf 'not a nib\n' > "$T/apps/nib/Sample.app/Contents/Resources/Bad.nib"
cp -R "$ROOT/tests/resources/fixtures/nib/Main.storyboardc" \
  "$T/apps/storyboard/Sample.app/Contents/Resources/S.storyboardc"
cat > "$T/demo.c" <<'E'
extern void napi_create_string_utf8(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { napi_create_string_utf8(); }
__attribute__((visibility("default"))) int node_api_module_get_api_version_v1(void) { return 3; }
E
"$CC" -bundle -undefined dynamic_lookup -o "$APP/Contents/Resources/demo.node" "$T/demo.c"
sed 's/return 3;/return 99;/' "$T/demo.c" > "$T/api99.c"
"$CC" -bundle -undefined dynamic_lookup -o "$T/apps/api99/Sample.app/Contents/Resources/demo.node" "$T/api99.c"
cat > "$T/lookup.c" <<'E'
extern void napi_create_string_utf8(void);
extern void *dlsym(void *, const char *);
__attribute__((visibility("default"))) void napi_register_module_v1(void) {
    napi_create_string_utf8(); (void)dlsym(0, "napi_create_string_utf8");
}
E
"$CC" -bundle -undefined dynamic_lookup -o "$T/apps/lookup/Sample.app/Contents/Resources/demo.node" "$T/lookup.c"
mkdir -p "$T/apps/unpacked"
cp -R "$APP" "$T/apps/unpacked/Sample.app"
UP=$T/apps/unpacked/Sample.app/Contents/Resources
rm "$UP/demo.node"
mkdir -p "$UP/app.asar.unpacked/lib"
cp "$APP/Contents/Resources/demo.node" "$UP/app.asar.unpacked/lib/demo.node"
mkdir -p "$T/apps/arm"
cp -R "$APP" "$T/apps/arm/Sample.app"
ARM=$T/apps/arm/Sample.app/Contents/Resources
python3 -B - "$ARM/demo.node" <<'PY'
import struct, sys
with open(sys.argv[1], 'wb') as f:
    f.write(struct.pack('<IIIIIIII', 0xfeedfacf, 0x0100000c, 0, 8, 0, 0, 0, 0))
PY
mkdir -p "$ARM/linux-arm64"
cp "$ARM/demo.node" "$ARM/linux-arm64/other.node"
python3 -B - "$ROOT/tests/lib" "$UP/app.asar" "$UP/app.asar.unpacked/lib/demo.node" <<'PY'
import os, sys
sys.path.insert(0, sys.argv[1])
from asar import Blob, asar
b = Blob()
files = {'package.json': b.add(b'{"name":"sample","main":"main.js"}'),
         'main.js': b.add(b'"use strict"\n'),
         'lib': {'files': {'demo.node': {'size': os.path.getsize(sys.argv[3]), 'unpacked': True}}}}
with open(sys.argv[2], 'wb') as f:
    f.write(asar(files, b.b))
PY
cp "$APP/Contents/Resources/demo.node" "$T/apps/renamed/Sample.app/Contents/Resources/demo.plugin"
cat > "$T/bad.c" <<'E'
extern void SSL_new(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { SSL_new(); }
E
"$CC" -bundle -undefined dynamic_lookup -o "$T/apps/bad/Sample.app/Contents/Resources/demo.node" "$T/bad.c"
cat > "$T/module.c" <<'E'
extern void uv_async_init(void);
__attribute__((visibility("default"))) void node_register_module_v145(void) { uv_async_init(); }
E
"$CC" -bundle -undefined dynamic_lookup -o "$T/apps/module/Sample.app/Contents/Resources/demo.node" "$T/module.c"
cat > "$T/ambiguous.c" <<'E'
__attribute__((visibility("default"))) void node_register_module_vbad(void) {}
E
"$CC" -bundle -undefined dynamic_lookup -o "$T/apps/ambiguous/Sample.app/Contents/Resources/demo.plugin" \
  "$T/ambiguous.c"
"$CC" -bundle -undefined dynamic_lookup -mmacosx-version-min=11.0 -o "$T/modern.node" "$T/bad.c"
cp "$T/modern.node" "$UP/app.asar.unpacked/lib/bad.node"
python3 -B - "$ROOT/tests/lib" "$UP/app.asar" "$UP/app.asar.unpacked/lib/demo.node" \
  "$UP/app.asar.unpacked/lib/bad.node" <<'PY'
import os, sys
sys.path.insert(0, sys.argv[1])
from asar import Blob, asar
b = Blob()
files = {'package.json': b.add(b'{"name":"sample","main":"main.js"}'),
         'main.js': b.add(b'"use strict"\n'),
         'lib': {'files': {'demo.node': {'size': os.path.getsize(sys.argv[3]), 'unpacked': True},
                           'bad.node': {'size': os.path.getsize(sys.argv[4]), 'unpacked': True}}}}
with open(sys.argv[2], 'wb') as f:
    f.write(asar(files, b.b))
PY
python3 -B - "$T/modern.node" "$APP/Contents/Resources/demo.node" \
  "$T/apps/fat/Sample.app/Contents/Resources/fat.node" <<'PY'
import struct, sys
modern, ordinary = (open(p, 'rb').read() for p in sys.argv[1:3])
def arch(cpu, subtype, offset, data):
    return struct.pack('>IIIII', cpu, subtype, offset, len(data), 12)
cpu = 0x01000007
second = 4096 + ((len(modern) + 4095) // 4096) * 4096
head = struct.pack('>II', 0xcafebabe, 2)
head += arch(cpu, 3, 4096, modern) + arch(cpu, 8, second, ordinary)
with open(sys.argv[3], 'wb') as f:
    f.write(head.ljust(4096, b'\0'))
    f.write(modern.ljust(second - 4096, b'\0'))
    f.write(ordinary)
PY
"$T/inst/bin/drydock-electron" analyze --report "$T/report.json" "$APP" > "$T/summary"
"$T/inst/bin/drydock-electron" analyze --report "$T/bad.json" "$T/apps/bad/Sample.app" > "$T/bad.sum"
"$T/inst/bin/drydock-electron" analyze --report "$T/module.json" "$T/apps/module/Sample.app" > "$T/module.sum"
"$T/inst/bin/drydock-electron" analyze --report "$T/renamed.json" "$T/apps/renamed/Sample.app" > "$T/renamed.sum"
"$T/inst/bin/drydock-electron" analyze --report "$T/fat.json" "$T/apps/fat/Sample.app" > "$T/fat.sum"
"$T/inst/bin/drydock-electron" analyze --report "$T/nib.json" "$T/apps/nib/Sample.app" > "$T/nib.sum"
"$T/inst/bin/drydock-electron" analyze --report "$T/storyboard.json" "$T/apps/storyboard/Sample.app" > "$T/storyboard.sum"
"$T/inst/bin/drydock-electron" analyze --report "$T/ambiguous.json" "$T/apps/ambiguous/Sample.app" > "$T/ambiguous.sum"
"$T/inst/bin/drydock-electron" analyze --report "$T/unpacked.json" "$T/apps/unpacked/Sample.app" > "$T/unpacked.sum"
"$T/inst/bin/drydock-electron" analyze --report "$T/arm.json" "$T/apps/arm/Sample.app" > "$T/arm.sum"
"$T/inst/bin/drydock-electron" analyze --report "$T/lookup.json" "$T/apps/lookup/Sample.app" > "$T/lookup.sum"
"$T/inst/bin/drydock-electron" analyze --report "$T/api99.json" "$T/apps/api99/Sample.app" > "$T/api99.sum"
python3 -B - "$T/report.json" "$T/bad.json" "$T/module.json" "$T/renamed.json" "$T/fat.json" \
  "$T/nib.json" "$T/storyboard.json" "$T/ambiguous.json" "$T/unpacked.json" "$T/arm.json" "$T/lookup.json" "$T/api99.json" <<'PY'
import json, sys
def load(path):
    with open(path) as f:
        return json.load(f)
report, bad, module, renamed, fat, nib, storyboard, ambiguous, unpacked, arm, lookup, api99 = map(load, sys.argv[1:])
rows = [row for row in report['native'] if row['path'] == 'Contents/Resources/demo.node']
assert len(rows) == 1, rows
row = rows[0]
assert row['kind'] == 'addon', row
assert row['napi'] == 3, row
assert row['outcome'] == 'supported', row
assert len(row['sha256']) == 64, row
assert not any(n['path'] == 'Contents/MacOS/Sample' for n in report['native']), report['native']
for sample in (bad, module):
    rows = [row for row in sample['native'] if row['path'] == 'Contents/Resources/demo.node']
    assert len(rows) == 1 and rows[0]['outcome'] == 'unresolved', rows
    findings = [f for f in sample['findings'] if f['place'] == 'Contents/Resources/demo.node'
                and f['code'] == 'addon-rebuild']
    assert len(findings) == 1 and findings[0]['if_used'] == 'unsupported', findings
assert '_SSL_new' in next(f['why'] for f in bad['findings'] if f['code'] == 'addon-rebuild'), bad['findings']
assert '145' in next(f['why'] for f in module['findings'] if f['code'] == 'addon-rebuild'), module['findings']
rows = [row for row in api99['native'] if row['path'] == 'Contents/Resources/demo.node']
assert len(rows) == 1 and rows[0]['outcome'] == 'unresolved', rows
findings = [f for f in api99['findings'] if f['place'] == 'Contents/Resources/demo.node'
            and f['code'] == 'addon-rebuild']
assert len(findings) == 1 and findings[0]['if_used'] == 'unsupported' \
       and '99' in findings[0]['why'], findings
rows = [row for row in renamed['native'] if row['path'] == 'Contents/Resources/demo.plugin']
assert len(rows) == 1 and rows[0]['kind'] == 'addon', rows
rows = [row for row in fat['native'] if row['path'] == 'Contents/Resources/fat.node']
assert len(rows) == 1 and rows[0]['outcome'] == 'unresolved', rows
findings = [f for f in fat['findings'] if f['place'] == 'Contents/Resources/fat.node']
assert [f['code'] for f in findings] == ['native-floor'], findings
findings = [f for f in nib['findings'] if f['place'] == 'Contents/Resources/Bad.nib']
assert len(findings) == 1 and findings[0]['outcome'] == 'unsupported', findings
findings = [f for f in storyboard['findings'] if f['place'] == 'Contents/Resources/S.storyboardc']
assert len(findings) == 1 and findings[0]['code'] == 'native-nibs' \
       and findings[0]['outcome'] == 'unsupported', findings
rows = [row for row in ambiguous['native'] if row['path'] == 'Contents/Resources/demo.plugin']
assert len(rows) == 1 and rows[0]['kind'] == 'addon', rows
findings = [f for f in ambiguous['findings'] if f['place'] == 'Contents/Resources/demo.plugin']
assert len(findings) == 1 and findings[0]['code'] == 'addon-rebuild' \
       and findings[0]['if_used'] == 'unsupported', findings
rows = [row for row in unpacked['native'] if row['path'] == 'Contents/Resources/app.asar/lib/demo.node']
assert len(rows) == 1 and rows[0]['kind'] == 'addon' and rows[0]['outcome'] == 'supported', rows
rows = [row for row in unpacked['native'] if row['path'] == 'Contents/Resources/app.asar/lib/bad.node']
assert len(rows) == 1 and rows[0]['outcome'] == 'unresolved', rows
findings = [f for f in unpacked['findings'] if f['place'] == 'Contents/Resources/app.asar/lib/bad.node']
assert len(findings) == 1 and findings[0]['code'] == 'native-floor' \
       and findings[0]['if_used'] == 'unsupported', findings
findings = [f for f in arm['findings'] if f['place'] == 'Contents/Resources/demo.node']
assert len(findings) == 1 and findings[0]['code'] == 'native-arch' \
       and findings[0]['if_used'] == 'unsupported', findings
notes = [f for f in arm['notes'] if f['place'] == 'Contents/Resources/linux-arm64/other.node']
assert len(notes) == 1 and notes[0]['code'] == 'native-other-platform', notes
findings = [f for f in lookup['findings'] if f['place'] == 'Contents/Resources/demo.node']
assert len(findings) == 1 and findings[0]['code'] == 'node-addon-lookup' \
       and findings[0]['id'] == 'cap:node-addon-lookup', findings
print('PASS electron_native_test')
PY
passed=1
echo 'PASS: electron_native_test.sh'
