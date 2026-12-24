#!/bin/sh
# platform: host-agnostic -- links x86_64 fixtures with clang22 against the pinned 10.9 SDK, then analyzes them
# spec: src/objc/main.c load_dependency_map -- analyze --dependency-map FILE: each non-system load is resolved by the
#       map, keyed by its loader and install name, instead of from the root's files, and each image is called by its
#       map name; a weak load the map finds is a load, one it finds missing nothing; a malformed map is refused.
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
# The same app weak-linking libo.dylib; an app loading two libraries that each define the class Dup.
"$CC" -O1 -o wapp app.c -Wl,-weak_library,libo.dylib -lobjc -Wl,-rpath,@loader_path/.
printf '%s\n' '__attribute__((objc_root_class)) @interface Dup { void *isa; } @end' '@implementation Dup @end' >dup.m
"$CC" -O1 -x objective-c -dynamiclib -install_name @rpath/libd1.dylib -o libd1.dylib dup.m -lobjc
"$CC" -O1 -x objective-c -dynamiclib -install_name @rpath/libd2.dylib -o libd2.dylib dup.m -lobjc
printf 'int main(void) { return 0; }\n' >main.c
"$CC" -O1 -o dapp main.c -Wl,-needed_library,libd1.dylib -Wl,-needed_library,libd2.dylib -Wl,-rpath,@loader_path/.
"$OTOOL" -l wapp | grep -q LC_LOAD_WEAK_DYLIB && "$OTOOL" -L dapp | grep -q libd2.dylib || fail "a fixture lacks its load"
mkdir s
cp app s/m0
cp libo.dylib s/m1
cp wapp s/m2
cp dapp s/m3
cp libd1.dylib s/m4
cp libd2.dylib s/m5
TAB=$(printf '\t')
# image FILE NAME, load LOADER INSTALL STATUS FILE: one map line
image() { printf 'image\t%s\t%s' "$1" "$2"; }
load() { printf 'load\t%s\t%s\t%s\t%s' "$1" "$2" "$3" "$4"; }
IMAGES="$(image m0 App.app/app)
$(image m1 App.app/libo.dylib)"
ART=s/m0
# run NAME [MAP_LINES...]: analyze $ART with a map of $IMAGES and those lines (none: no --dependency-map); rc set.
run() {
  n=$1; shift
  rm -f "$T/$n.json"
  if [ "$1" = - ]; then
    rc=0; "$DRYDOCK_OBJC" analyze --artifact "$ART" --root s --references "$REF" --mode strict --report "$T/$n.json" 2>"$T/err" || rc=$?
    return
  fi
  printf 'drydock-objc dependency map 1\n' >"$T/$n.map"
  [ -z "$IMAGES" ] || printf '%s\n' "$IMAGES" >>"$T/$n.map"
  for l in "$@"; do printf '%s\n' "$l" >>"$T/$n.map"; done
  rc=0; "$DRYDOCK_OBJC" analyze --artifact "$ART" --root s --references "$REF" --mode strict --dependency-map "$T/$n.map" \
    --report "$T/$n.json" 2>"$T/err" || rc=$?
}
open_send() { grep -q '"selector": "new", "framework": [^,]*, [^}]*"verdict": "un\(supported\|resolved\)"' "$T/$1.json"; }

run tree -
[ "$rc" = 4 ] && grep -q '"code": "missing-dependency", "slice": "x86_64", "address": "0x0", "detail": "@rpath/libo.dylib: not found inside the shipped root"}' "$T/tree.json" \
  && ! grep -q '"dependency' "$T/tree.json" \
  && ok "without the map, the root's own files: missing, as before, and no map in the report" || fail "no map: exit $rc"

run found "$(load m0 @rpath/libo.dylib found m1)"
[ "$rc" = 1 ] && grep -q '"path": "App.app/libo.dylib", "sha256": "[0-9a-f]*", "slices": \["x86_64"\], "loaded_by": "App.app/app", "load": "load", "install_name": "@rpath/libo.dylib"' "$T/found.json" \
  && grep -q '"artifact": {"path": "App.app/app", ' "$T/found.json" \
  && grep -q '"errors": \[\]' "$T/found.json" && open_send found \
  && ok "found: the mapped file is read as a shipped image, each called by its map name, and the open send is a finding (exit 1)" || fail "found: exit $rc"
want=$(shasum -a 256 "$T/found.map" | cut -c1-64)
grep -q "\"dependency_map\": {\"sha256\": \"$want\"}" "$T/found.json" && ok "found: the report holds the map's SHA-256" \
  || fail "found: the map's digest $want is not in the report"

for st in missing outside unknown-context; do
  case $st in missing) code=missing-dependency ;; outside) code=outside-dependency ;; *) code=unknown-context-dependency ;; esac
  run "$st" "$(load m0 @rpath/libo.dylib "$st" -)"
  [ "$rc" = 4 ] && grep -q "\"code\": \"$code\", \"slice\": \"x86_64\", \"address\": \"0x0\", \"detail\": \"@rpath/libo.dylib: [^\"]*\", \"dependency\": \"@rpath/libo.dylib\", \"loader\": \"App.app/app\"}" "$T/$st.json" \
    && open_send "$st" && ok "$st: error $code naming the library and its loader, and the sends are still classified" || fail "$st: exit $rc"
done
run unmapped "$(load m1 @rpath/libo.dylib found m1)"
[ "$rc" = 4 ] && grep -q '"code": "unmapped-dependency"' "$T/unmapped.json" && ok "a load the map does not name: unmapped-dependency" \
  || fail "unmapped: exit $rc"

# Malformed maps: each refused with malformed-dependency-map, exit 4.
bad() {
  label=$1; shift
  run bad "$@"
  [ "$rc" = 4 ] && grep -q '"code": "malformed-dependency-map"' "$T/bad.json" && ! open_send bad && ok "malformed: $label" \
    || fail "malformed $label: exit $rc"
}
bad "a load line of four fields" "load${TAB}m0${TAB}@rpath/libo.dylib${TAB}found"
bad "a load line of six fields" "$(load m0 @rpath/libo.dylib found m1)${TAB}x"
bad "an image line of two fields" "image${TAB}m1"
bad "an image line of four fields" "$(image m1 Other)${TAB}x"
bad "a line of no known kind" "name${TAB}m0${TAB}x"
bad "an untagged load line" "m0${TAB}@rpath/libo.dylib${TAB}found${TAB}m1"
bad "the same image twice" "$(image m1 Other)" "$(load m0 @rpath/libo.dylib found m1)"
bad "an absolute image" "$(image /m1 Other)" "$(load m0 @rpath/libo.dylib found m1)"
bad "a loader with no image line" "$(load m0 @rpath/libo.dylib found m1)" "$(load m2 @rpath/libo.dylib found m1)"
bad "a found file with no image line" "$(load m0 @rpath/libo.dylib found m2)"
IMAGES=$(image m1 App.app/libo.dylib)
bad "the artifact with no image line" "$(load m1 @rpath/x.dylib missing -)"
IMAGES="$(image m0 App.app/app)
$(image m1 App.app/libo.dylib)"
bad "an empty field" "$(load m0 '' found m1)"
bad "an unknown status" "$(load m0 @rpath/libo.dylib present m1)"
bad "found without a file" "$(load m0 @rpath/libo.dylib found -)"
bad "missing with a file" "$(load m0 @rpath/libo.dylib missing m1)"
bad "an absolute loader" "$(load /m0 @rpath/libo.dylib found m1)"
bad "the same key twice" "$(load m0 @rpath/libo.dylib found m1)" "$(load m0 @rpath/libo.dylib missing -)"
bad "a file outside the root" "$(load m0 @rpath/libo.dylib found ../libo.dylib)"
printf 'drydock-objc dependency map 2\n' >"$T/hdr.map"
rc=0; "$DRYDOCK_OBJC" analyze --artifact s/m0 --root s --references "$REF" --dependency-map "$T/hdr.map" --report "$T/hdr.json" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -q '"code": "malformed-dependency-map", "slice": null, "address": "0x0", "detail": "line 1: ' "$T/hdr.json" \
  && ok "malformed: another header" || fail "header: exit $rc"
printf 'drydock-objc dependency map 1\nimage\tm0\tApp.app/app' >"$T/nl.map"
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

# A weak load: found by the map, a load like any other; missing by it, nothing dyld needs.
ART=s/m2
IMAGES="$(image m2 App.app/wapp)
$(image m1 App.app/libo.dylib)"
run weakfound "$(load m2 @rpath/libo.dylib found m1)"
[ "$rc" = 1 ] && grep -q '"path": "App.app/libo.dylib", "sha256": "[0-9a-f]*", "slices": \["x86_64"\], "loaded_by": "App.app/wapp", "load": "weak"' "$T/weakfound.json" \
  && grep -q '"errors": \[\]' "$T/weakfound.json" && open_send weakfound \
  && ok "weak and found: read as a shipped image, no error" || fail "weak found: exit $rc"
run weakmissing "$(load m2 @rpath/libo.dylib missing -)"
[ "$rc" = 1 ] && grep -q '"errors": \[\]' "$T/weakmissing.json" && ! grep -q '"shipped_images"' "$T/weakmissing.json" && open_send weakmissing \
  && ok "weak and missing: no load and no error" || fail "weak missing: exit $rc"
run weakoutside "$(load m2 @rpath/libo.dylib outside -)"
[ "$rc" = 4 ] && grep -q '"code": "outside-dependency"' "$T/weakoutside.json" && ok "weak and outside: an error, as for a strong load" \
  || fail "weak outside: exit $rc"
run weaktree -
[ "$rc" = 4 ] && grep -q '"code": "unsupported-dependency"' "$T/weaktree.json" && ok "weak, without the map: unsupported-dependency, as before" \
  || fail "weak without the map: exit $rc"

# One class in two images: the error names each by its map name.
ART=s/m3
IMAGES="$(image m3 Dup.app/dapp)
$(image m4 Dup.app/One)
$(image m5 Dup.app/Two)"
run dup "$(load m3 @rpath/libd1.dylib found m4)" "$(load m3 @rpath/libd2.dylib found m5)"
[ "$rc" = 4 ] && grep -q '"code": "ambiguous-class", "slice": null, "address": "0x0", "detail": "class Dup is defined by both Dup.app/One and Dup.app/Two"}' "$T/dup.json" \
  && ok "a class defined twice: both images named by the map" || fail "dup: exit $rc"

# No report under a map it read calls an image by its file name in the root.
STAGED='(^|[^0-9A-Za-z_])m[0-9]+([^0-9A-Za-z_]|$)'
printf 'class Foo is defined by both m0 and m3\n' >"$T/seeded.txt"
grep -qE "$STAGED" "$T/seeded.txt" || fail "the file-name sweep misses a seeded one"
for n in found missing outside unknown-context unmapped weakfound weakmissing weakoutside dup; do
  ! grep -qE "$STAGED" "$T/$n.json" || fail "$n names an image by its file: $(grep -oE ".{20}$STAGED.{20}" "$T/$n.json" | head -1)"
done
ok "no report under a map it read names an image by its file in the root"

passed=1
echo 'PASS: objc-dependency-map-test.sh'
