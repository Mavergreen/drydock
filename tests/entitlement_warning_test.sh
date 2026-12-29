#!/bin/sh
# platform: host-agnostic -- synthetic linked images, never executed
set -eu
T=$(mktemp -d "${TMPDIR:-/tmp}/entitlement-warning.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
cd "$T"
rewrite=$DRYDOCK_MACHO_REWRITE
for kind in sandbox no-sandbox other broken signable; do
    "$DRYDOCK_CODESIGN_IMAGE" "$kind" "$kind"
done
"$DRYDOCK_CODESIGN" sign --identifier org.example.private --room 256 signable plain >/dev/null
# A minimal i386 Mach-O header, enough for the pass-through slice.
printf '\316\372\355\376\007\0\0\0\003\0\0\0\002\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0' >i386
"$DRYDOCK_MAKEFAT" both sandbox 0x01000007 3 12 no-sandbox 0x0100000c 0 14
"$DRYDOCK_MAKEFAT" first sandbox 0x01000007 3 12 i386 7 3 12
"$DRYDOCK_MAKEFAT" last plain 0x01000007 3 12 no-sandbox 0x0100000c 0 14

fail() { echo "FAIL $*" >&2; cat err >&2; exit 1; }
edit() {
    want=$1 file=$2 out=$3
    shift 3
    rc=0
    printf '%s\n' "$@" | "$rewrite" "$file" "$out" >stdout 2>err || rc=$?
    [ "$rc" = "$want" ] || fail "$file exit $rc, expected $want"
    if grep -aE 'entitlement|private|secret' stdout >/dev/null; then fail "$file stdout"; fi
}
warnings() {
    : >expected
    for line do printf '%s\n' "$line" >>expected; done
    grep -aE 'entitlement|private|secret' err >actual || :
    diff -u expected actual || fail "$file warnings"
}
strip='load-command delete codesig'
loss='warning: removing this signature would discard entitlements'
yes="$loss including com.apple.security.app-sandbox (true)"
no="$loss including com.apple.security.app-sandbox (false)"

edit 0 sandbox out "$strip"
warnings "sandbox [x86_64] $yes"
# Synthetic daemon outside a bundle, never executed.
mkdir -p usr/libexec
cp sandbox usr/libexec/exampled
edit 0 usr/libexec/exampled daemon.out "$strip"
warnings "usr/libexec/exampled [x86_64] $yes"
cmp out daemon.out
edit 0 plain plain.out "$strip"
warnings
cmp out plain.out
edit 0 no-sandbox out "$strip"
warnings "no-sandbox [arm64] $no"
edit 0 other out "$strip"
warnings "other [x86_64] $loss"
edit 0 broken out "$strip"
warnings 'broken [x86_64] warning: cannot assess entitlement loss from removing this signature'
edit 1 signable out "$strip"
warnings
edit 0 signable out allow-unmatched "$strip"
warnings
edit 0 sandbox out 'load-command delete uuid'
warnings
"$rewrite" info sandbox >stdout 2>err
warnings
edit 0 sandbox out allow-unmatched 'load-command delete uuid' "$strip" "$strip"
warnings "sandbox [x86_64] $yes"
edit 0 both out "$strip"
warnings "both [x86_64] $yes" "both [arm64] $no"
edit 0 both out 'arch arm64' "$strip"
warnings "both [arm64] $no"
edit 0 first out "$strip"
warnings "first [x86_64] $yes"
edit 0 last out "$strip"
warnings "last [arm64] $no"

echo untouched >out
edit 1 sandbox out "$strip" 'load-command delete source-version'
warnings "sandbox [x86_64] $yes"
[ "$(cat out)" = untouched ] || fail "refusal changed output"
edit 2 sandbox missing/out "$strip"
warnings "sandbox [x86_64] $yes"
odd=$(printf 'new\nline')
cp sandbox "$odd"
edit 0 "$odd" out "$strip"
warnings "new\\x0aline [x86_64] $yes"
# The legacy in-place wrapper captures stdout but forwards warnings.
# platform: its hard-link check uses BSD stat.
if [ "$(uname -s)" = Darwin ]; then
    cp sandbox legacy
    "$(dirname "$rewrite")/change_dylib" legacy -strip-lc codesig >stdout 2>err || fail wrapper
    [ "$(grep 'warning: .*entitlement' err)" = "legacy [x86_64] $yes" ] || fail wrapper
    cmp legacy plain.out
fi
passed=1
echo 'PASS: entitlement_warning_test.sh'
