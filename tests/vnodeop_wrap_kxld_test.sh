#!/bin/sh
# platform: macOS 10.9 only -- links with 10.9's kxld through kextutil, loading nothing
# tests/vnodeop_wrap_kxld_test.sh -- 10.9's kxld links a kext `vnodeop wrap`
# rewrote: each stub's jmp reaches the wrapper the library kext exports, and
# its lea the implementation the entry held.
#
#   DRYDOCK_RECAULK_KPI=RecaulkKPI.kext DRYDOCK_MACFUSE_KEXT=macfuse.kext \
#       sh tests/vnodeop_wrap_kxld_test.sh <bindir>
#
# DRYDOCK_MACFUSE_KEXT is mavergreen-fuse's prepared macfuse.kext (thinned,
# its renamex replaced), not yet wrapped. Exits 77 without both, or off 10.9.
set -u

BIN="${1:?usage: vnodeop_wrap_kxld_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
[ -x "$DMR" ] || { echo "vnodeop_wrap_kxld_test: $DMR not found or not executable" >&2; exit 1; }
KPI=${DRYDOCK_RECAULK_KPI:-} MACFUSE=${DRYDOCK_MACFUSE_KEXT:-}
[ -n "$KPI" ] && [ -n "$MACFUSE" ] || {
    echo "SKIP: vnodeop_wrap_kxld_test: set DRYDOCK_RECAULK_KPI and DRYDOCK_MACFUSE_KEXT"; exit 77; }
case $(sw_vers -productVersion 2>/dev/null) in
    10.9|10.9.*) ;;
    *) echo "SKIP: vnodeop_wrap_kxld_test: kxld here is not 10.9's"; exit 77 ;;
esac
for f in "$KPI/Contents/Info.plist" "$MACFUSE/Contents/Info.plist" "$MACFUSE/Contents/MacOS/macfuse" /mach_kernel; do
    [ -f "$f" ] || { echo "FAIL: vnodeop_wrap_kxld_test: no $f"; exit 1; }
done
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/lib/toolchain.sh"
OBJDUMP=$(dirname "$NM")/llvm-objdump
PB=/usr/libexec/PlistBuddy

T=$(mktemp -d "${TMPDIR:-/tmp}/vnodeop_wrap_kxld_test.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM

fail=0
ok()  { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fail=$((fail + 1)); }

WRAPPER=_recaulk_vnop_getattr_root_parentid
KPI_ID=$("$PB" -c 'Print :CFBundleIdentifier' "$KPI/Contents/Info.plist")
KPI_VERSION=$("$PB" -c 'Print :CFBundleVersion' "$KPI/Contents/Info.plist")
ID=$("$PB" -c 'Print :CFBundleIdentifier' "$MACFUSE/Contents/Info.plist")
KPI_AT=0xffffff7f80800000 AT=0xffffff7f81000000

# wrapped NAME SYMBOL: a copy of the kext, getattr wrapped to SYMBOL, listing the KPI at its own version.
wrapped() {
    cp -R "$MACFUSE" "$T/$1.kext"
    printf 'arch x86_64\nvnodeop wrap _vnop_getattr_desc %s\n' "$2" \
        | "$DMR" "$MACFUSE/Contents/MacOS/macfuse" "$T/$1.kext/Contents/MacOS/macfuse" >"$T/$1.wrap" 2>&1 \
        || { bad "$1: vnodeop wrap" "$(cat "$T/$1.wrap")"; return 1; }
    p="$T/$1.kext/Contents/Info.plist"
    "$PB" -c "Set :OSBundleLibraries:$KPI_ID $KPI_VERSION" "$p" 2>/dev/null \
        || "$PB" -c "Add :OSBundleLibraries:$KPI_ID string $KPI_VERSION" "$p"
}
# link NAME: kxld, unprivileged, loading nothing; rc in link_rc, output in $T/NAME.link, .sym files in $T/NAME.syms.
link() {
    mkdir -p "$T/$1.syms"
    link_rc=0
    kextutil -n -z -t -k /mach_kernel -s "$T/$1.syms" -d "$KPI" -a "$KPI_ID@$KPI_AT" -a "$ID@$AT" "$T/$1.kext" \
        </dev/null >"$T/$1.link" 2>&1 || link_rc=$?
}

if wrapped good "$WRAPPER"; then
    link good
    [ "$link_rc" -eq 0 ] && [ -f "$T/good.syms/$ID.sym" ] && ok "kxld links the wrapped kext" \
        || bad "link" "rc $link_rc: $(cat "$T/good.link")"
    export_at=$("$NM" "$T/good.syms/$KPI_ID.sym" 2>/dev/null | awk -v w="$WRAPPER" '$3 == w { print $1 }')
    "$OBJDUMP" -d --section=__drydock_wrap "$T/good.syms/$ID.sym" >"$T/stubs" 2>&1
    jmps=$(sed -n 's/.*jmp[[:space:]]*0x\([0-9a-f]*\).*/\1/p' "$T/stubs" | LC_ALL=C sort -u)
    nj=$(sed -n '/jmp/p' "$T/stubs" | wc -l | tr -d ' ')
    [ -n "$export_at" ] && [ "$nj" -ge 1 ] && [ "$jmps" = "$export_at" ] \
        && ok "every stub's jmp reaches $WRAPPER at 0x$export_at" || bad "jmp" "export '$export_at', jmps '$jmps'"
    # The originals, linked: the wrapped kext's leas against the unwrapped one's getattr implementations.
    "$OBJDUMP" -d --section=__drydock_wrap "$T/good.kext/Contents/MacOS/macfuse" \
        | sed -n 's/.*leaq.*## 0x\([0-9a-f]*\).*/\1/p' | LC_ALL=C sort -u >"$T/originals"
    sed -n 's/.*leaq.*## 0x\([0-9a-f]*\).*/\1/p' "$T/stubs" | LC_ALL=C sort -u >"$T/linked"
    while read -r o; do printf '%x\n' "$((AT + 0x$o))"; done <"$T/originals" | LC_ALL=C sort -u >"$T/want"
    [ -s "$T/want" ] && cmp -s "$T/want" "$T/linked" && ok "every stub's lea reaches its original, relocated" \
        || bad "lea" "want $(cat "$T/want"), linked $(cat "$T/linked")"
fi

# Positive control: a SYMBOL the KPI does not export is a link failure that names it.
if wrapped bad _drydock_no_such_export; then
    link bad
    [ "$link_rc" -ne 0 ] && grep -q '_drydock_no_such_export' "$T/bad.link" \
        && ok "control: an unexported SYMBOL fails the link, named" || bad "control" "rc $link_rc: $(cat "$T/bad.link")"
fi

[ "$fail" -eq 0 ] || exit 1
passed=1
echo 'PASS: vnodeop_wrap_kxld_test.sh'
