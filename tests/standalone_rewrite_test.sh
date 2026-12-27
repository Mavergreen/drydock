#!/bin/sh
# platform: macOS-only -- inspect a local x86_64 fixture without running it.
set -eu
compiler=$4
inspect=$5
T=$(mktemp -d "${TMPDIR:-/tmp}/drydock-stage.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
unset DRYDOCK_MACHO_REWRITE_COMPAT_DIR DESTDIR
"$1" --install "$2" --prefix "$T/stage" --config "$3"
mv "$T/stage" "$T/moved tree"
bin="$T/moved tree/bin"
dmr="$bin/drydock-macho-rewrite"
[ -s "$bin/../share/man/man1/drydock-macho-rewrite.1" ]
for tool in patch_macho change_dylib add_version_min rename_segment retag_swift_classes fix_macho insert_dylib bake-mavericks-shim; do
    [ -x "$bin/$tool" ]
done
for tool in drydock-codesign drydock-electron drydock-objc drydock-patch drydock-resources drydock-verdict drydock-xcode; do
    [ ! -e "$bin/$tool" ]
done
"$dmr" --capabilities >"$T/caps"
grep -qx 'statement dylib replace 2' "$T/caps"
echo 'int main(void) { return 0; }' >"$T/main.c"
"$compiler" -arch x86_64 -mmacosx-version-min=10.9 "$T/main.c" -o "$T/main"
"$dmr" loads "$T/main" >"$T/loads"
grep -Fq "$(printf '\tentry\t-\t%s\tfound\t' "$T/main")" "$T/loads"
grep -Fq "$(printf '\t/usr/lib/libSystem.B.dylib\tfloor\tabsolute')" "$T/loads"
mv "$bin/../share/drydock/loads/reference/floor.tsv" "$T/removed"
if "$dmr" loads "$T/main" 2>"$T/err"; then exit 1; fi
grep -Fq 'floor.tsv' "$T/err"

old=/usr/lib/libSystem.B.dylib
new=/usr/lib/libTest.B.dylib
echo "dylib replace $old $new" >"$T/script"
"$dmr" "$T/main" "$T/result" <"$T/script"
"$bin/change_dylib" "$T/main" -change "$old" "$new"
cmp "$T/main" "$T/result"
"$inspect" -L "$T/main" >"$T/deps"
grep -Fq "$new (" "$T/deps"
printf 'bad image' >"$T/bad"
cp "$T/bad" "$T/original"
rc=0
"$bin/change_dylib" "$T/bad" -change "$old" "$new" || rc=$?
[ "$rc" -eq 1 ]
cmp "$T/bad" "$T/original"
passed=1
echo 'PASS: standalone_rewrite_test.sh'
