#!/bin/sh
# platform: host-agnostic
# Exercises the opt-in drydock-electron-graph CLI against a synthetic .app
# bundle using real vendored drydock-lexbor-gate and drydock-oxc-gate binaries,
# verifying both Piece 3 canonical JSON and fail-closed RFC 8785 JCS ea_report.
set -eu

CLI="${DRYDOCK_ELECTRON_GRAPH:-}"
CONTENT="${DRYDOCK_ELECTRON_CONTENT:-}"
LXB="${DRYDOCK_LEXBOR_GATE:-}"
OXC="${DRYDOCK_OXC_GATE:-}"
DUMP="${DRYDOCK_GRAPH_CLI_DUMP:-}"

[ -n "$CLI" ] && [ -x "$CLI" ] || { echo "DRYDOCK_ELECTRON_GRAPH required" >&2; exit 2; }
[ -n "$CONTENT" ] && [ -d "$CONTENT" ] || { echo "DRYDOCK_ELECTRON_CONTENT required" >&2; exit 2; }
[ -n "$LXB" ] && [ -x "$LXB" ] || { echo "DRYDOCK_LEXBOR_GATE required" >&2; exit 2; }
[ -n "$OXC" ] && [ -x "$OXC" ] || { echo "DRYDOCK_OXC_GATE required" >&2; exit 2; }

D="$(mktemp -d "${TMPDIR:-/tmp}/drydock-graph-cli.XXXXXX")"
passed=
trap 'rc=$?; rm -rf "${D:?}"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM

fail() { echo "FAIL: $*" >&2; exit 1; }

APP="$D/Sample.app"
RES="$APP/Contents/Resources/app"
mkdir -p "$RES"

cat >"$APP/Contents/Info.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>com.example.sample</string>
  <key>CFBundleExecutable</key><string>Sample</string>
</dict></plist>
EOF

printf '{"name":"sample","main":"main.js"}\n' >"$RES/package.json"
printf "const h=require('./helper');require.resolve('./helper',{paths:['.']});eval('1');\n" >"$RES/main.js"
printf "module.exports={ok:true};\n" >"$RES/helper.js"
printf '<!doctype html><meta charset="utf-8"><script src="helper.js"></script>\n' >"$RES/index.html"
printf '<!doctype html><meta charset="utf-16"><script src="helper.js"></script>\n' >"$RES/utf16.html"
dd if=/dev/zero bs=1024 count=2048 2>/dev/null | tr '\000' 'a' >"$RES/over_2m.js"
printf ';' >>"$RES/over_2m.js"
[ "$(wc -c <"$RES/over_2m.js" | tr -d ' ')" -eq 2097153 ] || fail "over_2m size"

# 1. Default canonical Piece 3 JSON (twice for determinism)
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" "$APP" >"$D/g1.json"
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" "$APP" >"$D/g2.json"
cmp "$D/g1.json" "$D/g2.json" || fail "piece3 json not deterministic"
grep -Fq '"schema":"drydock.electron.piece3.report.v1"' "$D/g1.json" || fail "missing schema"
grep -Fq '"edges_complete":false' "$D/g1.json" || fail "missing fail-closed edges_complete:false"
! grep -Fq '"edges_complete":true' "$D/g1.json" || fail "unexpected edges_complete:true"
grep -Fq '"graph_incomplete":true' "$D/g1.json" || fail "missing graph_incomplete:true"
grep -Fq '"js_unknown_context":2' "$D/g1.json" || fail "missing Decision 1 js_unknown_context:2 for helper.js and over_2m.js"
grep -Fq 'HTML document encoding is not proved safe UTF-8.' "$D/g1.json" || fail "missing utf16 encoding fail-closed reason"
! grep -Fq 'unrecognized type attribute' "$D/g1.json" || fail "unexpected unrecognized type attribute on classic script tags"

# 1b. End-to-end module & unknown script_type through drydock-electron-graph
MODAPP="$D/ModTypes.app"
MRES="$MODAPP/Contents/Resources/app"
mkdir -p "$MRES"
cp "$APP/Contents/Info.plist" "$MODAPP/Contents/Info.plist"
printf '{"name":"modtypes","main":"main.js"}\n' >"$MRES/package.json"
printf "module.exports={};\n" >"$MRES/main.js"
printf '<!doctype html><meta charset="utf-8"><script type="module" src="m.js"></script>\n' >"$MRES/mod.html"
printf '<!doctype html><meta charset="utf-8"><script type="importmap">{}</script>\n' >"$MRES/unk.html"
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" "$MODAPP" >"$D/modtypes.json"
grep -Fq '"inline_added":0' "$D/modtypes.json" || fail "expected importmap not added (inline_added:0)"
grep -Fq '"external_added":1' "$D/modtypes.json" || fail "missing modtypes external_added:1"
grep -Fq 'Inline script has an unrecognized type attribute.' "$D/modtypes.json" || fail "expected importmap unrecognized type attribute"
! grep -Fq 'Script element has an unrecognized type attribute.' "$D/modtypes.json" || fail "unexpected external unrecognized type attribute on module script"
! grep -Fq '"edges_complete":true' "$D/modtypes.json" || fail "unexpected edges_complete:true on modtypes.json"

# 2. Fail-closed RFC 8785 JCS ea_report projection
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" --ea-json "$APP" >"$D/ea1.json"
grep -Fq '"outcome":"unresolved"' "$D/ea1.json" || fail "missing unresolved outcome in ea_json"
! grep -Fq '"outcome":"supported"' "$D/ea1.json" || fail "unexpected supported outcome in ea_json"
! grep -Fq '"outcome":"will-adapt"' "$D/ea1.json" || fail "unexpected will-adapt outcome in ea_json"

# 3. Main script > 2 MiB triggers js_resource_limited:1 before invoking Oxc
HUGE="$D/HugeMain.app"
HRES="$HUGE/Contents/Resources/app"
mkdir -p "$HRES"
cp "$APP/Contents/Info.plist" "$HUGE/Contents/Info.plist"
printf '{"name":"huge","main":"over_2m.js"}\n' >"$HRES/package.json"
cp "$RES/over_2m.js" "$HRES/over_2m.js"
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" "$HUGE" >"$D/huge.json"
grep -Fq '"js_resource_limited":1' "$D/huge.json" || fail "missing js_resource_limited:1 for huge main.js"
grep -Fq '"js_failed":1' "$D/huge.json" || fail "missing js_failed:1 for huge main.js"
grep -Fq '2 MiB Oxc RSS budget' "$D/huge.json" || fail "missing 2 MiB budget reason"
! grep -Fq '"edges_complete":true' "$D/huge.json" || fail "unexpected edges_complete:true on huge.json"

# A sibling renderer bundle has no proven context. The page diagnostic
# precedes the Oxc budget check even when the referenced file is oversized.
RENDER="$D/Renderer.app"
WEB="$RENDER/Contents/Resources/app-dist"
mkdir -p "$RENDER/Contents/Resources/app"
cp "$APP/Contents/Info.plist" "$RENDER/Contents/Info.plist"
cp "$RES/package.json" "$RENDER/Contents/Resources/app/"
cp "$RES/helper.js" "$RENDER/Contents/Resources/app/main.js"
mkdir -p "$WEB/_expo/static/js/web"
cp "$RES/over_2m.js" "$WEB/_expo/static/js/web/index.js"
printf '<!doctype html><meta charset="utf-8"><script defer src="/_expo/static/js/web/index.js"></script>\n' >"$WEB/index.html"
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" "$RENDER" >"$D/renderer.json"
grep -Fq '"specifier":"/_expo/static/js/web/index.js"' "$D/renderer.json" || fail "missing renderer script URL"
grep -Fq 'External script URL resolution is not qualified.' "$D/renderer.json" || fail "missing page refusal"
grep -Fq '"pages_fail_closed":1' "$D/renderer.json" || fail "expected renderer page refusal"
grep -Fq '"js_processed":1' "$D/renderer.json" || fail "expected only main.js processed"
grep -Fq '"js_failed":0' "$D/renderer.json" || fail "unexpected renderer JS failure"
grep -Fq '"js_complete":1' "$D/renderer.json" || fail "expected only main.js completed"
grep -Fq '"js_unknown_context":1' "$D/renderer.json" || fail "expected one unknown renderer context"
grep -Fq '"js_resource_limited":0' "$D/renderer.json" || fail "unexpected renderer resource refusal"
! grep -Fq '2 MiB Oxc RSS budget' "$D/renderer.json" || fail "unexpected renderer budget reason"
grep -Fq '"graph_incomplete":true' "$D/renderer.json" || fail "renderer graph must remain incomplete"
! grep -Fq '"edges_complete":true' "$D/renderer.json" || fail "unexpected complete renderer edges"

# 4. --resolver e4 triggers Electron 4.0.0 resolve_load_mismatch & quirks end-to-end
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" --resolver e4 "$APP" >"$D/e4.json"
grep -Fq '"edges_resolve_load_mismatch":1' "$D/e4.json" || fail "missing e4 edges_resolve_load_mismatch:1"
grep -Fq '"resolve_paths_opt_fails_rel"' "$D/e4.json" || fail "missing e4 resolve_paths_opt_fails_rel quirk"
! grep -Fq '"edges_complete":true' "$D/e4.json" || fail "unexpected edges_complete:true on e4.json"

# 4b. --resolver xhost (ER_VER_OTHER) refuses both HTML pages conservatively
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" --resolver xhost "$APP" >"$D/xhost.json"
grep -Fq '"pages_resolver_refused":2' "$D/xhost.json" || fail "missing xhost pages_resolver_refused:2"
grep -Fq '"cross_host_case_ambiguous"' "$D/xhost.json" || fail "missing xhost cross_host_case_ambiguous quirk"

# 4c. --resolver e28 runs cleanly and reports its measured quirk flags
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" --resolver e28 "$APP" >"$D/e28.json"
grep -Fq '"cross_host_case_ambiguous"' "$D/e28.json" || fail "missing e28 cross_host_case_ambiguous quirk"
grep -Fq '"no_import_meta_resolve"' "$D/e28.json" || fail "missing e28 no_import_meta_resolve quirk"
! grep -Fq '"edges_complete":true' "$D/e28.json" || fail "unexpected edges_complete:true on e28.json"

# 4d. --resolver e44 runs cleanly and reports its measured quirk flags
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" --resolver e44 "$APP" >"$D/e44.json"
grep -Fq '"cross_host_case_ambiguous"' "$D/e44.json" || fail "missing e44 cross_host_case_ambiguous quirk"
grep -Fq '"import_meta_resolve_nonexistent"' "$D/e44.json" || fail "missing e44 import_meta_resolve_nonexistent quirk"
! grep -Fq '"edges_complete":true' "$D/e44.json" || fail "unexpected edges_complete:true on e44.json"

# 5. Unknown or missing --resolver value exits rc=2
rc=0
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --resolver bogus "$APP" >"$D/bogus.out" 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "bogus resolver: rc=$rc want=2"
rc=0
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  "$APP" --resolver >"$D/missing_res.out" 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "missing resolver value: rc=$rc want=2"

# 6. Explicit --entry override on a converted-style unpacked app.asar/ + app -> app.asar fixture
CONV="$D/Converted.app"
CRES="$CONV/Contents/Resources/app.asar"
mkdir -p "$CRES/dist"
cp "$APP/Contents/Info.plist" "$CONV/Contents/Info.plist"
ln -s app.asar "$CONV/Contents/Resources/app"
printf '{"name":"converted","main":"dist/main.js"}\n' >"$CRES/package.json"
printf "const h=require('./helper');\n" >"$CRES/dist/main.js"
printf "module.exports={ok:true};\n" >"$CRES/dist/helper.js"
printf '<!doctype html><meta charset="utf-8"><script src="dist/helper.js"></script>\n' >"$CRES/index.html"

# Without --entry, ep_choose() stays strict (missing_main:true, js_processed:0)
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app.asar" "$CONV" >"$D/conv_strict.json" 2>"$D/conv_strict.err"
grep -Fq '"missing_main":true' "$D/conv_strict.json" || fail "converted strict missing_main:true"
grep -Fq '"js_processed":0' "$D/conv_strict.json" || fail "converted strict js_processed:0"
grep -Fq '"graph_incomplete":true' "$D/conv_strict.json" || fail "converted strict graph_incomplete:true"
! grep -Fq '"edges_complete":true' "$D/conv_strict.json" || fail "unexpected edges_complete:true on conv_strict.json"

# With --entry, entry is overridden while keeping ep_choose() strict and graph incomplete
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app.asar" \
  --entry "Contents/Resources/app.asar/dist/main.js" \
  "$CONV" >"$D/conv_entry.json" 2>"$D/conv_entry.err"
grep -Fq 'ep_choose() remained strict' "$D/conv_entry.err" || fail "missing strict override stderr note"
grep -Fq '"missing_main":false' "$D/conv_entry.json" || fail "converted entry missing_main:false"
grep -Fq '"js_processed":2' "$D/conv_entry.json" || fail "converted entry js_processed:2 (propagated ./helper)"
grep -Fq '"js_complete":2' "$D/conv_entry.json" || fail "converted entry js_complete:2 (propagated ./helper)"
grep -Fq '"js_unknown_context":0' "$D/conv_entry.json" || fail "converted entry js_unknown_context:0"
grep -Fq '"main_place":"Contents/Resources/app.asar/dist/main.js"' "$D/conv_entry.json" || fail "converted entry main_place"
grep -Fq '"graph_incomplete":true' "$D/conv_entry.json" || fail "converted entry graph_incomplete:true"
! grep -Fq '"edges_complete":true' "$D/conv_entry.json" || fail "unexpected edges_complete:true on conv_entry.json"

# --entry combined with --ea-json remains fail-closed (outcome:unresolved)
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app.asar" \
  --entry "Contents/Resources/app.asar/dist/main.js" \
  --ea-json "$CONV" >"$D/conv_entry_ea.json" 2>"$D/conv_entry_ea.err"
grep -Fq '"outcome":"unresolved"' "$D/conv_entry_ea.json" || fail "missing unresolved outcome on conv_entry_ea.json"
! grep -Fq '"outcome":"supported"' "$D/conv_entry_ea.json" || fail "unexpected supported outcome on conv_entry_ea.json"

# --entry must be rejected (rc=2) when ep_choose() already selected a payload
rc=0
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --entry "Contents/Resources/app/helper.js" "$APP" >"$D/chosen_entry.out" 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "entry on chosen payload: rc=$rc want=2"

# Invalid --entry values must all exit rc=2
for bad in \
  "" \
  "/Contents/Resources/app.asar/dist/main.js" \
  "Contents/Resources/app.asar/../app.asar/dist/main.js" \
  "Contents/Resources/app.asar/./dist/main.js" \
  "Contents/Resources/app.asar//dist/main.js" \
  'Contents/Resources/app.asar\dist\main.js' \
  "Contents/Resources/app.asar/dist/main.js/" \
  "Contents/Resources/app.asar/dist/missing.js" \
  "Contents/Resources/app.asar/index.html" \
  "Contents/Resources/app.asar/package.json" \
  "Contents/Resources/app.asar/dist"; do
  rc=0
  "$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
    --entry "$bad" "$CONV" >"$D/bad_entry.out" 2>&1 || rc=$?
  [ "$rc" -eq 2 ] || fail "bad entry '$bad': rc=$rc want=2"
done
# Control byte in --entry must exit rc=2
CTRL="$(printf 'Contents/Resources/app.asar/dist/\001main.js')"
rc=0
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --entry "$CTRL" "$CONV" >"$D/ctrl_entry.out" 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "control-byte entry: rc=$rc want=2"
# JS file under broken package.json (EJ_UNKNOWN mode) must exit rc=2
mkdir -p "$CRES/badpkg"
printf '{not json\n' >"$CRES/badpkg/package.json"
printf 'module.exports={};\n' >"$CRES/badpkg/x.js"
rc=0
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --entry "Contents/Resources/app.asar/badpkg/x.js" "$CONV" >"$D/badpkg_entry.out" 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "EJ_UNKNOWN mode entry: rc=$rc want=2"
# Non-opaque archive disguised as .js (e.g. ZIP header) must exit rc=2
printf 'PK\003\004xxxxxxxxxxxxxxxxxxxxxxxx' >"$CRES/dist/fake.js"
rc=0
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --entry "Contents/Resources/app.asar/dist/fake.js" "$CONV" >"$D/fake_entry.out" 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "non-opaque .js entry: rc=$rc want=2"
# Symlink pointing at JS must also exit rc=2
ln -s main.js "$CRES/dist/link_main.js"
rc=0
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --entry "Contents/Resources/app.asar/dist/link_main.js" "$CONV" >"$D/link_entry.out" 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "symlink entry: rc=$rc want=2"
# Duplicate --entry and missing --entry value exit rc=2
rc=0
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --entry "Contents/Resources/app.asar/dist/main.js" \
  --entry "Contents/Resources/app.asar/dist/helper.js" \
  "$CONV" >"$D/dup_entry.out" 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "duplicate entry: rc=$rc want=2"
rc=0
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  "$CONV" --entry >"$D/missing_entry_val.out" 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "missing entry value: rc=$rc want=2"

# 6b. Same bytes in four layouts. Only the analyzer and parser gates run.
PY=$(command -v python3) || PY=$(command -v python) || fail "Python required for ASAR controls"
LIB=$(cd "$(dirname "$0")/lib" && pwd)
"$PY" -E -B - "$LIB" "$D" "$CLI" "$CONTENT" "$OXC" "$LXB" <<'PY'
import hashlib, json, os, shutil, subprocess, sys
lib, tmp, cli, content, oxc, lxb = sys.argv[1:]
sys.path[0] = lib
from asar import Blob, asar

app = os.path.join(tmp, 'Layouts.app')
resources = os.path.join(app, 'Contents', 'Resources')
directory = os.path.join(resources, 'app')
archive = directory + '.asar'
os.makedirs(directory)
shutil.copyfile(os.path.join(tmp, 'Sample.app', 'Contents', 'Info.plist'),
                os.path.join(app, 'Contents', 'Info.plist'))
files = [('main.js', b"require('./session');\n"),
         ('session.js', b"require('./exchange');\n"),
         ('exchange.js', b"module.exports = 1;\n")]
digests = [hashlib.sha256(data).hexdigest() for name, data in files]
blob, index = Blob(), {}
for name, data in files + [('package.json', b'{"main":"main.js"}\n')]:
    with open(os.path.join(directory, name), 'wb') as out:
        out.write(data)
    index[name] = blob.add(data)

def check(layout, count, followed):
    root = 'Contents/Resources/' + ('app' if layout == 'directory' else 'app.asar')
    args = [cli, '--content', content, '--oxc-gate', oxc, '--lexbor-gate', lxb, '--app-path', root]
    if layout == 'explicit':
        args += ['--entry', root + '/main.js']
    with open(os.path.join(tmp, layout + '.err'), 'w+') as log:
        report = json.loads(subprocess.check_output(args + [app], stderr=log))
        log.seek(0)
        err = log.read()
    s, g = report['summary'], report['graph']
    assert s['files_indexed'] == 3 and s['js_processed'] == s['js_complete'] == count, (layout, s)
    assert s['js_unknown_context'] == 3 - count, (layout, s)
    assert s['graph_incomplete'] is True and g['graph_incomplete'] is True, layout
    assert g['roots_complete'] is False and all(x['edges_complete'] is False for x in g['sources']), layout
    assert sorted(x['sha256'] for x in g['sources'] if x['context'] == 'unknown') == sorted(digests), layout
    assert sorted(x['sha256'] for x in g['sources'] if x['context'] == 'commonjs') == sorted(digests[:count]), layout
    assert g['missing_main'] is (count == 0), layout
    override = "ep_choose() remained strict (chosen=none," in err
    assert override == (layout == 'explicit'), (layout, err)
    if not count:
        assert g['main_source_index'] is None and 'edges_followed=' not in err and 'frontier:' not in err, err
        return
    main = g['sources'][g['main_source_index']]
    assert main['root'] and main['sha256'] == digests[0] and main['context'] == 'commonjs', layout
    packed = layout == 'archive'
    assert 'files=%d, edges_followed=%d, conflicts=0, hazard_skipped=0, skipped_unresolvable=%d, limit_hit=0)' % (
        count, followed, int(packed)) in err, (layout, err)
    frontier, = [json.loads(line.split('frontier: ', 1)[1]) for line in err.splitlines() if 'frontier: ' in line]
    # For extensionless ./session, tree_path_exists_any rejects the intermediate
    # MW_ASAR before the .js candidate check. The shared bucket does not imply a symlink.
    assert frontier['local_unresolved']['count'] == 0, (layout, frontier)
    assert frontier['refused_hazard_or_symlink'] == {
        'count': int(packed), 'unique': int(packed), 'truncated': False,
        'items': ['./session'] if packed else []}, (layout, frontier)

check('directory', 3, 2)
saved = os.path.join(tmp, 'layout-input')
os.rename(directory, saved)
with open(archive, 'wb') as out:
    out.write(asar(index, blob.b))
check('archive', 1, 0)
os.unlink(archive)
os.rename(saved, archive)
os.symlink('app.asar', archive + '.unpacked')
check('expanded', 0, 0)
check('explicit', 3, 2)
PY

# 7. Strict bounded local-relative context propagation tests
PROPAPP="$D/Prop.app"
PRES="$PROPAPP/Contents/Resources/app"
mkdir -p "$PRES/sub" "$PRES/pkg" "$PRES/dotdir" "$PRES/cleandir"
cp "$APP/Contents/Info.plist" "$PROPAPP/Contents/Info.plist"
printf '{"name":"prop","main":"main.js"}\n' >"$PRES/package.json"
printf "module.exports={};\n" >"$PROPAPP/Contents/Resources/outside.js"
cat >"$PRES/main.js" <<'EOF'
const h = require('./helper');
const a = require('./a');
const c = require('./cleandir');
const s = require('./shadow_holder');
const ev = require('./eval_holder');
const fn = require('./fn_holder');
const wt = require('./with_holder');
const pkg = require('some-bare-pkg');
const esc = require('../outside.js');
const lnk = require('./link_target');
const symup = require('./symdir/../no_collapse');
const pdir = require('./pkg');
const traildot = require('./dotdir/.');
EOF
printf "module.exports = require('./sub/leaf');\n" >"$PRES/helper.js"
printf "module.exports = 1;\n" >"$PRES/sub/leaf.js"
printf "module.exports = require('./b');\n" >"$PRES/a.js"
printf "module.exports = require('./a');\n" >"$PRES/b.js"
printf "module.exports = 2;\n" >"$PRES/cleandir/index.js"
printf "let o=require;{let require=o;require('./secret');}\n" >"$PRES/shadow_holder.js"
printf "module.exports={};\n" >"$PRES/secret.js"
printf "eval('1');require('./after_eval');\n" >"$PRES/eval_holder.js"
printf "module.exports={};\n" >"$PRES/after_eval.js"
printf "new Function('return 1');require('./after_fn');\n" >"$PRES/fn_holder.js"
printf "module.exports={};\n" >"$PRES/after_fn.js"
printf "with({}){require('./after_with');}\n" >"$PRES/with_holder.js"
printf "module.exports={};\n" >"$PRES/after_with.js"
printf "module.exports={};\n" >"$PRES/real_target.js"
ln -s real_target.js "$PRES/link_target.js"
ln -s sub "$PRES/symdir"
printf "module.exports={};\n" >"$PRES/no_collapse.js"
printf '{"name":"pkg","main":"entry.js"}\n' >"$PRES/pkg/package.json"
printf "module.exports={};\n" >"$PRES/pkg/entry.js"
printf "module.exports={};\n" >"$PRES/pkg/index.js"
printf "module.exports={};\n" >"$PRES/dotdir/index.js"

# Expected propagated CJS files (10): main.js, helper.js, sub/leaf.js, a.js, b.js,
# cleandir/index.js, shadow_holder.js, eval_holder.js, fn_holder.js, with_holder.js
# Expected NOT propagated (11): outside.js, secret.js, after_eval.js, after_fn.js,
# after_with.js, real_target.js, link_target.js, no_collapse.js, pkg/entry.js, pkg/index.js, dotdir/index.js
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" "$PROPAPP" >"$D/prop.json" 2>"$D/prop.err"
grep -Fq 'propagated local-relative contexts' "$D/prop.err" || fail "missing propagation stderr note"
grep -Fq '"js_processed":10' "$D/prop.json" || fail "prop js_processed != 10"
grep -Fq '"js_complete":10' "$D/prop.json" || fail "prop js_complete != 10"
grep -Fq '"graph_incomplete":true' "$D/prop.json" || fail "prop graph_incomplete:true"
! grep -Fq '"edges_complete":true' "$D/prop.json" || fail "unexpected edges_complete:true on prop.json"
grep -Fq 'hazard_skipped=3' "$D/prop.err" || fail "expected hazard_skipped=3 (eval, Function, with)"
grep -Fq '"shadowed_kept_unknown":1' "$D/prop.json" || fail "expected shadowed_kept_unknown=1"
grep -Fq '"js_unknown_context":10' "$D/prop.json" || fail "prop js_unknown_context != 10"
grep -Fq '"js_unread_seeds":1' "$D/prop.json" || fail "prop js_unread_seeds != 1 (link_target.js symlink)"

# 7c. ESM propagation (exact .mjs/.js only, no extension guessing, no % URL encoding)
ESMAPP="$D/EsmProp.app"
ERES="$ESMAPP/Contents/Resources/app"
mkdir -p "$ERES"
cp "$APP/Contents/Info.plist" "$ESMAPP/Contents/Info.plist"
printf '{"name":"esmprop","type":"module","main":"main.mjs"}\n' >"$ERES/package.json"
printf "import './leaf.mjs';\nexport { x } from './reexp.js';\nimport 'bare-pkg';\nimport './unguessed';\nimport './a%%20b.mjs';\n" >"$ERES/main.mjs"
printf "export const y = 1;\n" >"$ERES/leaf.mjs"
printf "export const x = 2;\n" >"$ERES/reexp.js"
printf "export const z = 3;\n" >"$ERES/unguessed.mjs"
printf "export const p = 4;\n" >"$ERES/a%20b.mjs"
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" "$ESMAPP" >"$D/esmprop.json" 2>"$D/esmprop.err"
grep -Fq '"js_processed":3' "$D/esmprop.json" || fail "esmprop js_processed != 3"
grep -Fq '"js_complete":3' "$D/esmprop.json" || fail "esmprop js_complete != 3"
grep -Fq '"js_unknown_context":2' "$D/esmprop.json" || fail "esmprop js_unknown_context != 2"
grep -Fq '"graph_incomplete":true' "$D/esmprop.json" || fail "esmprop graph_incomplete:true"
! grep -Fq '"edges_complete":true' "$D/esmprop.json" || fail "unexpected edges_complete:true on esmprop.json"
grep -Fq '"local_unresolved":{"count":1,"items":["./unguessed"],"truncated":false,"unique":1}' "$D/esmprop.err" || fail "missing esmprop local_unresolved ./unguessed"
grep -Fq '"bare_package":{"count":1,"items":["bare-pkg"],"truncated":false,"unique":1}' "$D/esmprop.err" || fail "missing esmprop bare_package bare-pkg"
grep -Fq '"refused_hazard_or_symlink":{"count":1,"items":["./a%20b.mjs"],"truncated":false,"unique":1}' "$D/esmprop.err" || fail "missing esmprop refused ./a%20b.mjs"

# 7d. Structured propagation frontier classification (diagnostic only, never closes completeness)
FRAPP="$D/Frontier.app"
FRES="$FRAPP/Contents/Resources/app"
mkdir -p "$FRES"
cp "$APP/Contents/Info.plist" "$FRAPP/Contents/Info.plist"
printf '{"name":"frontier","main":"main.js"}\n' >"$FRES/package.json"
cat >"$FRES/main.js" <<'EOF'
const p = require('node:path');
const nx = require('node:nonexistent');
const emptyNode = require('node:');
const wsNode = require('node: fs');
const up = require('NODE:path');
const fileUrl = require('FILE:/foo');
const dataUrl = require('DATA:text/plain,x');
const dot = require('.');
const dotdot = require('..');
const el = require('electron');
const sc = require('@scope/pkg');
const ws = require('ws');
const dy = import('./dyn.js');
const sh = (() => { let require = p; return require('node:fs'); })();
const miss = require('./missing.js');
const dup = require('ws');
EOF
"$CLI" --content "$CONTENT" --oxc-gate "$OXC" --lexbor-gate "$LXB" \
  --app-path "Contents/Resources/app" "$FRAPP" >"$D/frontier.json" 2>"$D/frontier.err"
grep -Fq '"schema":"drydock.electron.cli.frontier.v1"' "$D/frontier.err" || fail "missing frontier schema"
grep -Fq '"node_prefixed":{"count":2,"items":["node:nonexistent","node:path"],"truncated":false,"unique":2}' "$D/frontier.err" || fail "bad node_prefixed bucket"
grep -Fq '"electron_builtin":{"count":1,"items":["electron"],"truncated":false,"unique":1}' "$D/frontier.err" || fail "bad electron_builtin bucket"
grep -Fq '"bare_package":{"count":4,"items":["@scope/pkg","NODE:path","ws"],"truncated":false,"unique":3}' "$D/frontier.err" || fail "bad bare_package bucket"
grep -Fq '"dynamic_import":{"count":1,"items":["./dyn.js"],"truncated":false,"unique":1}' "$D/frontier.err" || fail "bad dynamic_import bucket"
grep -Fq '"local_unresolved":{"count":1,"items":["./missing.js"],"truncated":false,"unique":1}' "$D/frontier.err" || fail "bad local_unresolved bucket"
grep -Fq '"esm_static_unfollowed":{"count":0,"items":[],"truncated":false,"unique":0}' "$D/frontier.err" || fail "bad esm_static_unfollowed bucket"
grep -Fq '"refused_hazard_or_symlink":{"count":2,"items":[".",".."],"truncated":false,"unique":2}' "$D/frontier.err" || fail "bad refused . and .. bucket"
grep -Fq '"shadowed_or_unresolved_binding":{"count":5,"items":["DATA:text/plain,x","FILE:/foo","node:","node: fs","node:fs"],"truncated":false,"unique":5}' "$D/frontier.err" || fail "bad shadowed_or_unresolved_binding bucket"
grep -Fq '"edges_complete":false' "$D/frontier.json" || fail "frontier edges_complete must stay false"
! grep -Fq '"edges_complete":true' "$D/frontier.json" || fail "unexpected edges_complete:true on frontier.json"
grep -Fq '"graph_incomplete":true' "$D/frontier.json" || fail "frontier graph_incomplete must stay true"

if [ -n "$DUMP" ]; then
  {
    for f in g1.json ea1.json huge.json e4.json xhost.json e28.json e44.json; do
      printf '=== %s ===\n' "$f"
      cat "$D/$f"
    done
  } >"$DUMP"
fi

passed=1
echo 'PASS: electron_graph_cli_test.sh'
