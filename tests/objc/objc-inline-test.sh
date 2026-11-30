#!/bin/sh
# platform: host-agnostic -- builds the inline fixture with clang22 (ThinLTO, lld) and its dsymutil, then analyzes it;
#           the analyzer reads the .dSYM alone.
# spec: src/objc/main.c --dsym -- analyze and resolve take a link-time .dSYM, bound to every 64-bit artifact slice by
#       LC_UUID, and give each send its inline chain; a .dSYM of another build, missing a slice, unreadable, or
#       disagreeing with the artifact's own symbols is exit 4. Without inlined rows, the report differs only by its
#       hash.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
FX="$HERE/fixtures/inline"
REF="$ROOT/reference/objc"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-inline-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/err" ] || tail -5 "$T/err" >&2; exit 1; }

# spec: build NAME SRCDIR: $T/NAME/root/bin/app linked by lld from SRCDIR's app.c and other.c under ThinLTO, and
#       $T/NAME/app.dSYM
build() {
  mkdir -p "$T/$1/root/bin" "$T/$1/lto"
  # platform: env -i keeps CPATH and SDKROOT from steering the fixture away from the pinned SDK.
  env -i PATH=/usr/bin:/bin "$CC" -g -O2 -flto=thin -c "$2/app.c" -o "$T/$1/app.o" &&
  env -i PATH=/usr/bin:/bin "$CC" -g -O2 -flto=thin -c "$2/other.c" -o "$T/$1/other.o" &&
  env -i PATH=/usr/bin:/bin "$CC" -O2 -flto=thin "$T/$1/app.o" "$T/$1/other.o" -lobjc -o "$T/$1/root/bin/app" \
    -Wl,-object_path_lto,"$T/$1/lto" &&
  "$DSYMUTIL" "$T/$1/root/bin/app" -o "$T/$1/app.dSYM" 2>"$T/err"
}
uuid() { "$DWARFDUMP" --uuid "$1" | awk -v a="($2)" '$3 == a { print $2 }'; }
sha() { shasum -a 256 "$1" | cut -c1-64; }
n=0
# spec: analyze ROOT ARTIFACT [--dsym X]...: rc, $T/report and $T/err
analyze() {
  r=$1 art=$2; shift 2
  n=$((n + 1))
  rc=0; "$DRYDOCK_OBJC" analyze --artifact "$art" --root "$r" --references "$REF" --report "$T/report.$n" --mode strict \
    "$@" 2>"$T/err" || rc=$?
  ln -sf "$T/report.$n" "$T/report"
}
codes() { sed -n 's/.*"code": "\([^"]*\)".*/\1/p' "$T/report" | sort -u | tr '\n' ' '; }
# spec: refused WHAT DETAIL-FRAGMENT: the last analysis exited 4 with dsym-mismatch alone, a detail holding the fragment
refused() {
  [ "$rc" = 4 ] || fail "$1: exit $rc, want 4"
  [ "$(codes)" = "dsym-mismatch " ] || fail "$1: errors '$(codes)', want 'dsym-mismatch '"
  grep '"code": "dsym-mismatch"' "$T/report" | grep -F -- "$2" >/dev/null || fail "$1: no dsym-mismatch detail with '$2'"
}
undsym() { sed 's/, "dsym": {"sha256": "[0-9a-f]*"}//' "$1"; }

build a "$FX" || fail 'building the fixture'
A=$T/a/root/bin/app
DW=$T/a/app.dSYM/Contents/Resources/DWARF/app
UA=$(uuid "$A" x86_64)
[ -n "$UA" ] && [ "$UA" = "$(uuid "$DW" x86_64)" ] || fail "the fixture and its .dSYM do not share an LC_UUID"

# Positive control: the fixture measures on its own.
analyze "$T/a/root" "$A"
bare_rc=$rc
[ "$bare_rc" = 0 ] || [ "$bare_rc" = 1 ] || fail "the fixture without --dsym: exit $bare_rc"
cp "$T/report" "$T/bare"
grep -F '"dsym"' "$T/bare" >/dev/null && fail 'a report without --dsym names a .dSYM'

# The matching .dSYM, as its bundle and as its DWARF file: the same exit, the report gains the file's hash alone.
for x in "$T/a/app.dSYM" "$DW"; do
  analyze "$T/a/root" "$A" --dsym "$x"
  [ "$rc" = "$bare_rc" ] || fail "--dsym $x: exit $rc, want $bare_rc; errors '$(codes)'"
  grep -F "\"dsym\": {\"sha256\": \"$(sha "$DW")\"}" "$T/report" >/dev/null || fail "--dsym $x: the report lacks the .dSYM's sha256"
  undsym "$T/report" | cmp - "$T/bare" >/dev/null || fail "--dsym $x: the report differs beyond the .dSYM hash"
done

# --dsym at most once.
rc=0; "$DRYDOCK_OBJC" analyze --artifact "$A" --root "$T/a/root" --references "$REF" --report "$T/twice" \
  --dsym "$DW" --dsym "$DW" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] || fail "--dsym twice: exit $rc, want 2"

# The same sources with one constant changed: the same function names, another LC_UUID.
mkdir -p "$T/src-b"
sed 's/argc > 99/argc > 98/' "$FX/app.c" >"$T/src-b/app.c"
cmp "$FX/app.c" "$T/src-b/app.c" >/dev/null && fail 'the constant was not changed'
cp "$FX/other.c" "$T/src-b/other.c"
build b "$T/src-b" || fail 'building the changed fixture'
UB=$(uuid "$T/b/app.dSYM" x86_64)
[ -n "$UB" ] && [ "$UB" != "$UA" ] || fail "the changed build has the same LC_UUID"
analyze "$T/a/root" "$A" --dsym "$T/b/app.dSYM"
refused 'another build' "x86_64"
grep '"code": "dsym-mismatch"' "$T/report" | grep -F "$UA" | grep -F "$UB" >/dev/null || fail "another build: the detail does not name $UA and $UB"

# A fat artifact (x86_64 and arm64) whose .dSYM holds x86_64 alone: the arm64 slice is not bound.
# platform: the arm64 slice is built by $CC_ARM64 where clang22 targets arm64; elsewhere (10.9's clang22 has no
#           AArch64 backend) it is the x86_64 build under arm64's cputype, as objc-inline-map-test.sh's is.
if [ -x "${DRYDOCK_MAKEFAT:-}" ]; then cp "$DRYDOCK_MAKEFAT" "$T/makefat"
else "$HOST_CC" -O2 -o "$T/makefat" "$ROOT/tests/makefat.c" || fail 'building makefat'; fi
CC_SAVE=$CC
if CC=$CC_ARM64 build arm "$FX" 2>/dev/null; then
  arm_art=$T/arm/root/bin/app arm_dw=$T/arm/app.dSYM/Contents/Resources/DWARF/app
else
  arm_art=$A arm_dw=$DW
fi
CC=$CC_SAVE
mkdir -p "$T/fat/root/bin" "$T/fat/app.dSYM/Contents/Resources/DWARF"
"$T/makefat" "$T/fat/root/bin/app" "$A" 0x1000007 3 12 "$arm_art" 0x100000c 0 14 >/dev/null || fail 'makefat: the artifact'
"$T/makefat" "$T/fat/app.dSYM/Contents/Resources/DWARF/app" "$DW" 0x1000007 3 12 "$arm_dw" 0x100000c 0 14 >/dev/null ||
  fail 'makefat: the .dSYM'
analyze "$T/fat/root" "$T/fat/root/bin/app"
fat_rc=$rc
[ "$fat_rc" = 0 ] || [ "$fat_rc" = 1 ] || fail "the fat fixture without --dsym: exit $fat_rc"
analyze "$T/fat/root" "$T/fat/root/bin/app" --dsym "$T/fat/app.dSYM"
[ "$rc" = "$fat_rc" ] || fail "the fat fixture with its fat .dSYM: exit $rc, want $fat_rc; errors '$(codes)'"
analyze "$T/fat/root" "$T/fat/root/bin/app" --dsym "$T/a/app.dSYM"
refused 'a .dSYM without arm64' 'arm64'

# A .dSYM with the artifact's LC_UUID whose functions are named otherwise disagrees with the artifact's symbols.
mkdir -p "$T/src-c"
sed 's/7fixture5outer/7fixture5outar/' "$FX/app.c" >"$T/src-c/app.c"
cmp "$FX/app.c" "$T/src-c/app.c" >/dev/null && fail 'outer was not renamed'
cp "$FX/other.c" "$T/src-c/other.c"
build c "$T/src-c" || fail 'building the renamed fixture'
UC=$(uuid "$T/c/app.dSYM" x86_64)
[ -n "$UC" ] || fail 'the renamed build has no LC_UUID'
DC=$T/c/app.dSYM/Contents/Resources/DWARF/app
OLD=$(echo "$UC" | tr -d '-') NEW=$(echo "$UA" | tr -d '-') perl -0777 -pi -e \
  '$o = pack("H*", $ENV{OLD}); $n = pack("H*", $ENV{NEW}); s/\Q$o\E/$n/ == 1 or die "LC_UUID not found once\n"' "$DC" ||
  fail 'rewriting the renamed .dSYM to the fixture LC_UUID'
[ "$(uuid "$DC" x86_64)" = "$UA" ] || fail 'the renamed .dSYM does not carry the fixture LC_UUID'
analyze "$T/a/root" "$A" --dsym "$T/c/app.dSYM"
refused 'a .dSYM naming other functions' '__RNvCs1In_7fixture5outar'

# An unreadable path, and files that are not a .dSYM, are refused.
for x in "$T/absent.dSYM" "$FX/app.c" "$A"; do
  analyze "$T/a/root" "$A" --dsym "$x"
  [ "$rc" = 4 ] || fail "--dsym $x: exit $rc, want 4"
  [ -n "$(codes)" ] || fail "--dsym $x: no error recorded"
done

# resolve takes --dsym too, bound the same way.
cat >"$T/reviewed.json" <<'EOF'
{"schema": 2, "kind": "objc-build-evidence", "crates": [{"name": "fixture", "version": "1.0.0"}],
 "guards": [], "type_evidence": [], "position_evidence": [{"id": "p-alone", "path": "fixture::alone"}]}
EOF
rc=0; "$DRYDOCK_OBJC" resolve --artifact "$A" --reviewed "$T/reviewed.json" --output "$T/resolved" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] || fail "resolve without --dsym: exit $rc"
rc=0; "$DRYDOCK_OBJC" resolve --artifact "$A" --reviewed "$T/reviewed.json" --output "$T/resolved.d" --dsym "$T/a/app.dSYM" \
  2>"$T/err" || rc=$?
[ "$rc" = 0 ] || fail "resolve with the matching --dsym: exit $rc"
cmp "$T/resolved" "$T/resolved.d" >/dev/null || fail 'resolve with the matching --dsym writes otherwise'
rc=0; "$DRYDOCK_OBJC" resolve --artifact "$A" --reviewed "$T/reviewed.json" --output "$T/resolved.b" --dsym "$T/b/app.dSYM" \
  2>"$T/err" || rc=$?
[ "$rc" = 4 ] || fail "resolve with another build's --dsym: exit $rc, want 4"
grep -F "dsym-mismatch" "$T/err" | grep -F "$UB" >/dev/null || fail "resolve with another build's --dsym: no dsym-mismatch naming $UB"
[ ! -e "$T/resolved.b" ] || fail 'resolve wrote output despite the mismatch'

# Rows whose function is not inlined: objc-evidence-schema2-test.sh's row cases, with and without a matching .dSYM,
# give the same report but for its hash.
SDK=$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch x86_64)
mkdir -p "$T/plain/root/bin"
# platform: env -i keeps CPATH and SDKROOT from steering the fixture away from the pinned SDK.
env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$SDK" -mmacosx-version-min=10.9 -O1 -g \
  "$HERE/fixtures/plain.c" -o "$T/plain/root/bin/plain" || fail 'building plain'
"$DSYMUTIL" "$T/plain/root/bin/plain" -o "$T/plain/plain.dSYM" 2>"$T/err" || fail 'dsymutil: plain'
P=$T/plain/root/bin/plain
for ev in valid.json no-records.json crate-prerelease.json; do
  sed "s/@ARTIFACT_SHA256@/$(sha "$P")/" "$HERE/fixtures/evidence-schema2/$ev" >"$T/ev"
  analyze "$T/plain/root" "$P" --build-evidence "$T/ev"
  [ "$rc" = 0 ] || fail "$ev without --dsym: exit $rc, errors '$(codes)'"
  cp "$T/report" "$T/plain.bare"
  analyze "$T/plain/root" "$P" --build-evidence "$T/ev" --dsym "$T/plain/plain.dSYM"
  [ "$rc" = 0 ] || fail "$ev with --dsym: exit $rc, errors '$(codes)'"
  grep -F '"dsym": {"sha256": "' "$T/report" >/dev/null || fail "$ev: the report lacks the .dSYM's sha256"
  undsym "$T/report" | cmp - "$T/plain.bare" >/dev/null || fail "$ev: --dsym changes the report beyond its hash"
done

passed=1
echo 'PASS: objc-inline-test.sh'
