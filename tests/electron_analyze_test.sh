#!/bin/sh
# platform: host-agnostic -- drydock-electron analyze on the small apps that tests/electron/make-app.sh writes
#   usage: electron_analyze_test.sh [--update]   (DRYDOCK_ELECTRON names the drydock-electron to run)
#          --update rewrites tests/electron/expected/analyze.txt, for a person to read before it is committed.
# expected/analyze.txt has a paragraph for each row of make-app.sh's table: what was chosen, then every finding and note
# but javascript-not-read. An app that differs from "plain" only in one thing shows what that thing alone adds.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
: "${DRYDOCK_ELECTRON:?names the built drydock-electron (CTest sets it)}"
PY=$(command -v python3) || PY=$(command -v python) || { echo 'FAIL: no python3 or python' >&2; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/electron-analyze.XXXXXX") || exit 1
passed=
trap 'rc=$?; chmod -R u+rwx "$T"; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }

mkdir -p "$T/inst/bin" "$T/inst/share/drydock/electron" "$T/inst/share/drydock/loads" \
  "$T/inst/share/drydock/objc" "$T/inst/share/drydock/resources" "$T/apps" "$T/out" || exit 1
cp "$DRYDOCK_ELECTRON" "$T/inst/bin/drydock-electron" || exit 1
ln -s "$ROOT/reference/electron" "$T/inst/share/drydock/electron/reference" || exit 1
ln -s "$ROOT/reference/loads" "$T/inst/share/drydock/loads/reference" || exit 1
ln -s "$ROOT/reference/objc" "$T/inst/share/drydock/objc/reference" || exit 1
ln -s "$ROOT/reference/resources" "$T/inst/share/drydock/resources/reference" || exit 1
E=$T/inst/bin/drydock-electron
A=$T/apps
OUT=$T/out
sh "$HERE/electron/make-app.sh" "$A" all || exit 1
KINDS=$(sh "$HERE/electron/make-app.sh" "$A" list) || exit 1

# run NAME APP [ARG...]: analyzes APP into $OUT/NAME.json, .sum and .err, and sets rc
run() {
  name=$1 app=$2
  rc=0; "$E" analyze --report "$OUT/$name.json" "$app" >"$OUT/$name.sum" 2>"$OUT/$name.err" || rc=$?
}
flat() { "$PY" "$HERE/electron/flatten.py" "$@" || exit 1; }

for k in $KINDS; do
  case $k in converted|not-electron) continue ;; esac
  run "$k" "$A/$k/Sample.app"
  [ "$rc" = 0 ] && [ ! -s "$OUT/$k.err" ] || bad "$k" "exit $rc, stderr $(cat "$OUT/$k.err")"
done
flat "$OUT"/*.json
for k in $KINDS; do
  f=$OUT/$k.json.txt
  [ -f "$f" ] || continue
  echo "== $k: $(sed -n -e 's,^payload\.chosen=,,p' "$f" | sed 's,^Contents/Resources/,,') $(sed -n 's,^payload\.main=,,p' "$f") $(sed -n 's,^payload\.module=,,p' "$f")"
  grep -E '^(finding|note) ' "$f" | grep -v '^finding javascript-not-read '
done >"$T/got.txt"
WANT=$HERE/electron/expected/analyze.txt
if [ "${1:-}" = --update ]; then cp "$T/got.txt" "$WANT"; passed=1; exit 0; fi
diff "$WANT" "$T/got.txt" >"$T/diff" && ok "$(grep -c '^==' "$WANT") apps: what loads, and every finding" \
  || bad "expected/analyze.txt" "$(cat "$T/diff")"

says() {  # NAME LINE...: NAME's report has each LINE
  n=$1; shift
  for l in "$@"; do
    grep -Fx -e "$l" "$OUT/$n.json.txt" >/dev/null && ok "$n: $l" || bad "$n" "no line '$l'"
  done
}
lacks() { grep -F -e "$2" "$OUT/$1.json.txt" >/dev/null && bad "$1" "it has '$2'" || ok "$1: no '$2'"; }

# --- the report's fields ---
FW='Contents/Frameworks/Electron Framework.framework'
says plain 'fields archives bundle content electron findings format fuses native notes payload removed replaced slices tool unread' \
  'bundle.identifier=org.example.sample' 'bundle.version=1.2.3' 'bundle.executable=Sample' 'content.interface=1' 'content.content=0' \
  'content.sha256=3dc63b888b99bac9c6d9263d446d7aff79fa135fbf179f56ba3e7668f510eef2' \
  'electron.version=44.12.2' 'electron.chrome=150.0.7871.216' 'electron.node=24.23.0' \
  "evidence $FW/Versions/A/Electron Framework: Chrome/150.0.7871.216 Electron/44.12.2" \
  "evidence $FW/Versions/A/Electron Framework: node-v24.23.0-headers.tar.gz" \
  "evidence $FW/Versions/A/Resources/Info.plist: CFBundleVersion 44.12.2" \
  'payload.root=Contents/Resources/app.asar' 'payload.by=order' 'payload.link_app=null' 'unread.javascript=1' \
  "removed $FW: It is Electron." "removed Contents/Frameworks/Sample Helper (GPU).app: It is Electron's helper." \
  'removed Contents/MacOS/Sample: The converted app has its own launcher.' 'archive Contents/Resources/app.asar' \
  "slice $FW/Versions/A/Electron Framework x86_64" 'slice Contents/Frameworks/Squirrel.framework/Squirrel x86_64' \
  'finding javascript-not-read unresolved app: 1 known JavaScript source has not been analyzed; the module graph is incomplete.'
says no-pair 'electron.version=null' 'electron.chrome=null' 'electron.node=24.23.0' 'fuses=null'
says no-plist 'bundle.identifier=null' 'bundle.executable=null'
says id-bad 'bundle.identifier=null'
says no-version-key 'bundle.version=null'
says fuses-set 'fuse run_as_node=on' 'fuse node_options=removed' 'fuse cookie_encryption=off' 'fuse wasm_trap_handlers=on'
says none 'payload.root=null' 'payload.chosen=null' 'payload.by=null' 'payload.main=null' 'payload.module=null'
says none 'unread.javascript=0' \
  'finding javascript-not-read unresolved app: No JavaScript source is known; the module graph is incomplete.'
says main-no-ext 'unread.javascript=1'
says main-bare 'payload.main=start' 'unread.javascript=1'
says main-module-no-ext 'unread.javascript=2'
says main-long 'unread.javascript=2'
says node-major 'more node-major id=cap:node-major if_used=null'
says node-minor 'more node-minor id=cap:node-minor if_used=null'
says unpacked-missing 'more unpacked-missing id=null if_used=unsupported'
says universal-asar 'payload.root=Contents/Resources/app.asar' 'payload.by=name' 'payload.link_app=app-x64.asar' \
  "slice $FW/Versions/A/Electron Framework x86_64" "slice $FW/Versions/A/Electron Framework arm64" \
  'removed Contents/Resources/app.asar: It only loads the code beside it.' \
  'removed Contents/Resources/app-arm64.asar: It is for Macs with Apple silicon.' 'unread.javascript=1'
says universal-dir 'payload.link_app=app-x64' 'payload.by=name' 'removed Contents/Resources/app-arm64: It is for Macs with Apple silicon.'
says both-15 "removed Contents/Resources/app: Electron doesn't load it." 'unread.javascript=1'
says other-archive 'removed Contents/Resources/APP-legacy.asar.unpacked: It belongs to an archive that is left out.'
says default-only 'archive Contents/Resources/default_app.asar'
says scripts 'unread.javascript=4'
says bang 'unread.javascript=3'
says archives 'unread.javascript=1'
# The file beside the archive is the archive's, and is there once, whatever the disk makes of its name.
says unpacked 'slice Contents/Resources/app.asar/lib/n.node x86_64'
lacks unpacked 'slice Contents/Resources/app.asar.unpacked'
says unpacked-case 'slice Contents/Resources/app.asar/lib/café.node x86_64'
lacks unpacked-case 'app.asar.unpacked'
says unpacked-same 'unread.javascript=1'
says unpacked-asar 'unread.javascript=2' 'archive Contents/Resources/app.asar/in.asar'
lacks unpacked-asar 'app.asar.unpacked'

# --- one app, whatever it is called ---
ln -s "$A/plain/Sample.app" "$T/link.app"
mkdir "$T/else"; cp -R "$A/plain/Sample.app" "$T/else/Ünusual!name.app"
same() { cmp "$OUT/plain.json" "$OUT/$1.json" && ok "$1: the same report" || bad "$1" "another report"; }
run by-link "$T/link.app"; same by-link
run by-copy "$T/else/Ünusual!name.app"; same by-copy
run by-slash "$A/plain/Sample.app/"; same by-slash
rc=0; (cd "$A/plain/Sample.app" && "$E" analyze --report "$OUT/by-dot.json" . >"$OUT/by-dot.sum") || rc=$?; same by-dot
grep "$T" "$OUT"/*.json >/dev/null && bad "host paths" "a report has one" || ok "no report has a path of this computer"

# --- the summary ---
first() { l=$(sed -n 1p "$OUT/$1.sum"); [ "$l" = "$2" ] && ok "$1: $2" || bad "$1" "its first line is '$l'"; }
first plain 'Sample.app: Electron 44.12.2. 0 problems, 1 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source).'
first none "Sample.app: Electron 44.12.2. 1 problem, 1 more if the app uses the parts they are in. JavaScript graph incomplete (0 known sources)."
first by-link 'link.app: Electron 44.12.2. 0 problems, 1 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source).'
first by-dot 'Sample.app: Electron 44.12.2. 0 problems, 1 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source).'
first unpacked-missing 'Sample.app: Electron 44.12.2. 0 problems, 2 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source).'
first unpacked-unlisted 'Sample.app: Electron 44.12.2. 2 problems, 2 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source).'
first dir-no-pair "Sample.app: Electron, of a version that isn't known. 3 problems, 1 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source)."
summary() { cat >"$T/want"; diff "$T/want" "$OUT/$1.sum" >"$T/diff" && ok "$1: the whole summary" || bad "$1" "$(cat "$T/diff")"; }
summary control <<'S'
Sample.app: Electron 44.12.2. 1 problem, 1 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source).

Can be fixed:
  Contents/Resources/app.asar/a\x09b\x1b[1m: On a Mac's disk, "A\x09b\x1b[1m" and "a\x09b\x1b[1m" are one name.
    To fix: Remove the one that the app doesn't use.
  Contents/Frameworks/Squirrel.framework/Squirrel: no-symbol-table @0x0. drydock-objc could not measure the image
    To fix: Resolve the native finding before using this file.
S
summary min-11 <<'S'
Sample.app: Electron 44.12.2. 0 problems, 1 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source).

Can be fixed:
  Contents/Frameworks/Squirrel.framework/Squirrel: no-symbol-table @0x0. drydock-objc could not measure the image
    To fix: Resolve the native finding before using this file.

Conversion changes:
  Contents/Info.plist: LSMinimumSystemVersion asks for macOS 11.0.
    Conversion sets it for 10.9.
S
summary node-minor <<'S'
Sample.app: Electron 44.12.2. 1 problem, 1 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source).

Can be fixed:
  Contents/Frameworks/Squirrel.framework/Squirrel: no-symbol-table @0x0. drydock-objc could not measure the image
    To fix: Resolve the native finding before using this file.

No fix is known:
  The app was made for Node 24.25.0, and it may run on one as old as 24.24.
S
summary update-yml <<'S'
Sample.app: Electron 44.12.2. 0 problems, 1 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source).

Can be fixed:
  Contents/Frameworks/Squirrel.framework/Squirrel: no-symbol-table @0x0. drydock-objc could not measure the image
    To fix: Resolve the native finding before using this file.

Notes:
  Contents/Resources/app-update.yml: The app may update itself, and an update would replace the converted app.
S

# --- exits ---
refused() {  # NAME WANT TEXT: the last run exited WANT, said TEXT, and wrote nothing else
  [ "$rc" = "$2" ] && grep -F -e "$3" "$OUT/$1.err" >/dev/null && [ ! -s "$OUT/$1.sum" ] && [ ! -e "$OUT/$1.json" ] \
    && ok "$1: exit $2, $3" || bad "$1" "exit $rc, stderr $(cat "$OUT/$1.err")"
}
run converted "$A/converted/Sample.app"; refused converted 4 'it is already converted'
run not-electron "$A/not-electron/Sample.app"; refused not-electron 4 "it isn't an Electron app"
run gone "$T/gone.app"; refused gone 4 "it can't be read"
cp "$ROOT/tests/fixtures/walk/links.zip" "$T/Sample.zip"
run zip "$T/Sample.zip"; refused zip 2 'unpack it'
echo mine >"$T/mine.json"
rc=0; "$E" analyze --report "$T/mine.json" "$A/plain/Sample.app" >"$OUT/exists.sum" 2>"$OUT/exists.err" || rc=$?
refused exists 2 'writes a new file'
[ "$(cat "$T/mine.json")" = mine ] && ok 'the file that was there is unchanged' || bad exists 'the file changed'
rc=0; "$E" analyze --report "$T/none/r.json" "$A/plain/Sample.app" >"$OUT/nodir.sum" 2>"$OUT/nodir.err" || rc=$?
refused nodir 5 "$T/none/r.json"
mkdir "$T/shut"; chmod 555 "$T/shut"
if [ "$(id -u)" = 0 ]; then echo 'N/A a folder without permission to write: root can write in it'
else
  rc=0; "$E" analyze --report "$T/shut/r.json" "$A/plain/Sample.app" >"$OUT/shut.sum" 2>"$OUT/shut.err" || rc=$?
  refused shut 5 "$T/shut"
  [ -z "$(ls -A "$T/shut")" ] && ok 'nothing is left there' || bad shut "it holds $(ls -A "$T/shut")"
fi
rc=0; "$E" analyze "$A/plain/Sample.app" >&- 2>"$OUT/closed.err" || rc=$?
: >"$OUT/closed.sum"; refused closed 5 "the summary can't be written"
usage() {
  rc=0; "$E" "$@" >"$OUT/usage.sum" 2>"$OUT/usage.err" || rc=$?
  refused usage 2 'usage: drydock-electron analyze'
}
usage; usage convert x; usage analyze; usage analyze a b; usage analyze --mode; usage analyze --mode other "$A/plain/Sample.app"
usage analyze --mode strict --mode strict "$A/plain/Sample.app"
rc=0; "$E" analyze --mode strict --report "$OUT/strict.json" -- "$A/plain/Sample.app" >"$OUT/strict.sum" 2>"$OUT/strict.err" || rc=$?
[ "$rc" = 1 ] && [ ! -s "$OUT/strict.err" ] && cmp "$OUT/strict.sum" "$OUT/plain.sum" && same strict || bad strict "exit $rc or changed output"
rc=0; "$E" analyze --mode strict "$A/not-electron/Sample.app" >/dev/null 2>&1 || rc=$?
[ "$rc" = 4 ] || bad strict "unreadable app exit $rc"
rc=0; "$E" analyze --mode strict --report "$T/none/strict.json" "$A/plain/Sample.app" >/dev/null 2>&1 || rc=$?
[ "$rc" = 5 ] || bad strict "report error exit $rc"
rc=0; "$E" analyze --mode strict "$A/plain/Sample.app" >&- 2>/dev/null || rc=$?
[ "$rc" = 5 ] || bad strict "summary error exit $rc"
usage analyze --report; usage analyze --report a --report b c; usage analyze ''
rc=0; "$E" analyze -- "$A/plain/Sample.app" >/dev/null 2>&1 || rc=$?
[ "$rc" = 0 ] && ok "-- ends the options" || bad -- "exit $rc"
mkdir -p "$T/bare/bin"; cp "$DRYDOCK_ELECTRON" "$T/bare/bin/drydock-electron"
rc=0; "$T/bare/bin/drydock-electron" analyze "$A/plain/Sample.app" >"$OUT/bare.sum" 2>"$OUT/bare.err" || rc=$?
refused bare 4 'Install Drydock again'

# --- 100,000 files in ten seconds or so, not in the hours that comparing each with each would take ---
sh "$HERE/electron/make-app.sh" "$A" huge || exit 1
rc=0; (ulimit -t 60 && "$E" analyze "$A/huge/Sample.app" >"$OUT/huge.sum" 2>"$OUT/huge.err") || rc=$?
[ "$rc" = 0 ] || bad huge "exit $rc, $(cat "$OUT/huge.err")"
first huge 'Sample.app: Electron 44.12.2. 65535 problems, 34465 more if the app uses the parts they are in. JavaScript graph incomplete (1 known source).'
[ "$(wc -l <"$OUT/huge.sum")" -lt 30 ] && ok 'huge: a summary to read' || bad huge "$(wc -l <"$OUT/huge.sum") lines"

echo "electron_analyze_test: $fails failure(s)"
[ "$fails" = 0 ] || exit 1
passed=1
echo 'PASS: electron_analyze_test.sh'
