#!/bin/sh
# platform: host-agnostic -- links x86_64 fixtures with clang22 against the pinned 10.9 SDK, then analyzes them
# spec: src/objc/main.c load_dependency_map -- analyze --dependency-map FILE: each non-system load is resolved by the
#       map, keyed by its loader and install name, instead of from the root's files; a malformed map is refused.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
REF="$ROOT/reference/objc"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-dependency-map-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/err" ] || tail -5 "$T/err" >&2; exit 1; }
ok() { echo "PASS $1"; }

# An app that sends to a class 10.9 lacks and loads its own @rpath/libo.dylib, staged under names of no layout.
cd "$T"
printf 'int o(void) { return 1; }\n' >o.c
"$CC" -O1 -dynamiclib -install_name @rpath/libo.dylib -o libo.dylib o.c
printf '%s\n' '#include <objc/runtime.h>' '#include <objc/message.h>' 'int o(void);' \
  'int main(void) { return ((void *(*)(void *, SEL))objc_msgSend)((void *)objc_getClass("NSVisualEffectView"), sel_registerName("new")) != 0 || o(); }' >app.c
"$CC" -O1 -o app app.c libo.dylib -lobjc -Wl,-rpath,@loader_path/.
mkdir s
cp app s/m0
cp libo.dylib s/m1
# run NAME [MAP_LINES...]: analyze s/m0 with the map of those lines (none: no --dependency-map); rc set.
run() {
  n=$1; shift
  rm -f "$T/$n.json"
  if [ "$1" = - ]; then
    rc=0; "$DRYDOCK_OBJC" analyze --artifact s/m0 --root s --references "$REF" --mode strict --report "$T/$n.json" 2>"$T/err" || rc=$?
    return
  fi
  printf 'drydock-objc dependency map 1\n' >"$T/$n.map"
  for l in "$@"; do printf '%s\n' "$l" >>"$T/$n.map"; done
  rc=0; "$DRYDOCK_OBJC" analyze --artifact s/m0 --root s --references "$REF" --mode strict --dependency-map "$T/$n.map" \
    --report "$T/$n.json" 2>"$T/err" || rc=$?
}
TAB=$(printf '\t')
row() { printf '%s\t%s\t%s\t%s' "$1" "$2" "$3" "$4"; }
open_send() { grep -q '"selector": "new", "framework": [^,]*, [^}]*"verdict": "un\(supported\|resolved\)"' "$T/$1.json"; }

run tree -
[ "$rc" = 4 ] && grep -q '"code": "missing-dependency", "slice": "x86_64", "address": "0x0", "detail": "@rpath/libo.dylib: not found inside the shipped root"}' "$T/tree.json" \
  && ! grep -q '"dependency' "$T/tree.json" \
  && ok "without the map, the root's own files: missing, as before, and no map in the report" || fail "no map: exit $rc"

run found "$(row m0 @rpath/libo.dylib found m1)"
[ "$rc" = 1 ] && grep -q '"path": "m1", "sha256": "[0-9a-f]*", "slices": \["x86_64"\], "loaded_by": "m0", "load": "load", "install_name": "@rpath/libo.dylib"' "$T/found.json" \
  && grep -q '"errors": \[\]' "$T/found.json" && open_send found \
  && ok "found: the mapped file is read as a shipped image, and the open send is a finding (exit 1)" || fail "found: exit $rc"
want=$(shasum -a 256 "$T/found.map" | cut -c1-64)
grep -q "\"dependency_map\": {\"sha256\": \"$want\"}" "$T/found.json" && ok "found: the report holds the map's SHA-256" \
  || fail "found: the map's digest $want is not in the report"

for st in missing outside unknown-context; do
  case $st in missing) code=missing-dependency ;; outside) code=outside-dependency ;; *) code=unknown-context-dependency ;; esac
  run "$st" "$(row m0 @rpath/libo.dylib "$st" -)"
  [ "$rc" = 4 ] && grep -q "\"code\": \"$code\", \"slice\": \"x86_64\", \"address\": \"0x0\", \"detail\": \"@rpath/libo.dylib: [^\"]*\", \"dependency\": \"@rpath/libo.dylib\"}" "$T/$st.json" \
    && open_send "$st" && ok "$st: error $code naming the library, and the sends are still classified" || fail "$st: exit $rc"
done
run unmapped "$(row m1 @rpath/libo.dylib found m1)"
[ "$rc" = 4 ] && grep -q '"code": "unmapped-dependency"' "$T/unmapped.json" && ok "a load the map does not name: unmapped-dependency" \
  || fail "unmapped: exit $rc"

# Malformed maps: each refused with malformed-dependency-map, exit 4.
bad() {
  label=$1; shift
  run bad "$@"
  [ "$rc" = 4 ] && grep -q '"code": "malformed-dependency-map"' "$T/bad.json" && ! open_send bad && ok "malformed: $label" \
    || fail "malformed $label: exit $rc"
}
bad "three fields" "m0${TAB}@rpath/libo.dylib${TAB}found"
bad "five fields" "$(row m0 @rpath/libo.dylib found m1)${TAB}x"
bad "an empty field" "$(row m0 '' found m1)"
bad "an unknown status" "$(row m0 @rpath/libo.dylib present m1)"
bad "found without a file" "$(row m0 @rpath/libo.dylib found -)"
bad "missing with a file" "$(row m0 @rpath/libo.dylib missing m1)"
bad "an absolute loader" "$(row /m0 @rpath/libo.dylib found m1)"
bad "the same key twice" "$(row m0 @rpath/libo.dylib found m1)" "$(row m0 @rpath/libo.dylib missing -)"
bad "a file outside the root" "$(row m0 @rpath/libo.dylib found ../libo.dylib)"
printf 'drydock-objc dependency map 2\n' >"$T/hdr.map"
rc=0; "$DRYDOCK_OBJC" analyze --artifact s/m0 --root s --references "$REF" --dependency-map "$T/hdr.map" --report "$T/hdr.json" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -q '"code": "malformed-dependency-map", "slice": null, "address": "0x0", "detail": "line 1: ' "$T/hdr.json" \
  && ok "malformed: another header" || fail "header: exit $rc"
printf 'drydock-objc dependency map 1\nm0\t@rpath/libo.dylib\tfound\tm1' >"$T/nl.map"
rc=0; "$DRYDOCK_OBJC" analyze --artifact s/m0 --root s --references "$REF" --dependency-map "$T/nl.map" --report "$T/nl.json" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -q '"detail": "line 2: no line end"' "$T/nl.json" && ok "malformed: a last line with no line end" || fail "no newline: exit $rc"
rc=0; "$DRYDOCK_OBJC" analyze --artifact s/m0 --root s --references "$REF" --dependency-map "$T/nope.map" --report "$T/nope.json" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -q '"code": "unreadable-input"' "$T/nope.json" && ok "a map that cannot be read: unreadable-input" || fail "unreadable: exit $rc"
rc=0; "$DRYDOCK_OBJC" analyze --artifact s/m0 --root s --references "$REF" --dependency-map "$T/found.map" --root-kind volume \
  --report "$T/vol.json" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] && [ ! -f "$T/vol.json" ] && ok "with --root-kind volume: a usage error" || fail "volume: exit $rc"
rc=0; "$DRYDOCK_OBJC" analyze --artifact s/m0 --root s --references "$REF" --dependency-map "$T/found.map" --dependency-map "$T/found.map" \
  --report "$T/twice.json" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] && ok "given twice: a usage error" || fail "twice: exit $rc"

passed=1
echo 'PASS: objc-dependency-map-test.sh'
