#!/bin/sh
# platform: macOS-only -- runs fixtures through 10.9's dyld; skips (77) on any other host
# tests/import_weaken_runs_test.sh -- 10.9's dyld binds a lazy import that has been
# moved into the non-lazy bind stream as a weak import, at launch, so a program
# whose library lacks the symbol still launches. Its lazy binder ignores the
# weak-import flag, which is why the bind has to move. Tests dyld, not Drydock.
set -u
BIN="${1:?usage: import_weaken_runs_test.sh <bindir>}"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ "$(uname -s)" != Darwin ] || [ "$(uname -r | cut -d. -f1)" != 13 ] || [ "${DRYDOCK_HOST_ARM64:-}" = 1 ]; then
    echo "SKIP: a lazy bind's weak-import handling is 10.9's dyld; this is not 10.9"; exit 77
fi
. "$ROOT/tests/lib/toolchain.sh"

T=$(mktemp -d "${TMPDIR:-/tmp}/import_weaken_runs_test.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM

fails=0
ok()  { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }

"$HOST_CC" -O2 -o "$T/mkbindstream" "$HERE/mkbindstream.c" || exit 1
MKB="$T/mkbindstream"
OBJDUMP=${OBJDUMP:-$(dirname "$NM")/llvm-objdump}

mkdir -p "$T/build/lib" "$T/run/lib" "$T/absent"
echo 'int fw(void) { return 42; }' >"$T/w.c"
echo 'int other(void) { return 1; }' >"$T/o.c"
cat >"$T/prog.c" <<'C'
#include <stdio.h>
extern int fw(void);
int (*volatile p)(void) = fw;
int main(int argc, char **argv) {
    printf("launched\n"); fflush(stdout);
    if (p) printf("guarded %d\n", fw());
    if (argc > 1 && argv[1][0] == 'u') printf("%d\n", fw());
    return 0;
}
C
"$CC" -dynamiclib -install_name @rpath/libw.dylib -o "$T/build/lib/libw.dylib" "$T/w.c" || exit 1
"$CC" -dynamiclib -install_name @rpath/libw.dylib -o "$T/absent/libw.dylib" "$T/o.c" || exit 1
"$CC" -o "$T/build/prog" "$T/prog.c" "$T/build/lib/libw.dylib" -Wl,-rpath,@loader_path/lib || exit 1

# ordinal DYLIB_BASENAME_FRAGMENT -- the 1-based position in the load commands.
ordinal() { "$OBJDUMP" --macho --dylibs-used "$1" | awk -v n="$2" 'NR > 1 { i++; if (index($1, n)) { print i; exit } }'; }
# segindex PROG SEG -- zero-based segment number and vmaddr
segs() { "$OBJDUMP" --macho --private-headers "$1" | awk '/^  segname / { n++ } /^  segname / { s = $2 } /^   vmaddr / && s != "" && !seen[s]++ { print n - 1, s, $2 }'; }

P="$T/build/prog"
segs "$P" >"$T/segs"
toks=
"$OBJDUMP" --macho --bind "$P" | awk '$1 ~ /^__/ && $3 ~ /^0x/ { print $1, $3, $6, $7 }' >"$T/binds"
[ -s "$T/binds" ] || { echo "import_weaken_runs_test: no binds read" >&2; exit 1; }
while read -r seg addr dylib sym; do
    set -- $(awk -v s="$seg" '$2 == s { print $1, $3 }' "$T/segs")
    idx=$1 base=$2
    o=$(ordinal "$P" "/$dylib.")
    [ -n "$o" ] || o=$(ordinal "$P" "$dylib.")
    case $sym in
    _fw) kind=wsym ;;
    *) kind=sym ;;
    esac
    toks="$toks ord:$o $kind:$sym type:1 seg:$idx:$(printf %x $((addr - base))) do"
done <"$T/binds"
"$OBJDUMP" --macho --lazy-bind "$P" | awk '$1 ~ /^__/ && $3 ~ /^0x/ && $5 == "_fw" { print $1, $3, $4 }' >"$T/lazy"
[ "$(wc -l <"$T/lazy" | tr -d ' ')" = 1 ] || { echo "import_weaken_runs_test: expected one lazy _fw slot" >&2; exit 1; }
read -r seg addr dylib <"$T/lazy"
set -- $(awk -v s="$seg" '$2 == s { print $1, $3 }' "$T/segs")
toks="$toks ord:$(ordinal "$P" "$dylib.") wsym:_fw type:1 seg:$1:$(printf %x $((addr - $2))) do"
"$MKB" set "$P" "$T/build/prog.moved" bind $toks done || exit 1
chmod +x "$T/build/prog.moved"

"$OBJDUMP" --macho --lazy-bind "$T/build/prog.moved" | grep -q '_fw$' \
    && ok "prog.moved: fw is still in the lazy stream" || bad "prog.moved lazy" "no lazy _fw"
"$MKB" dump "$T/build/prog.moved" lazy >"$T/moved.lazy"
"$MKB" dump "$P" lazy >"$T/orig.lazy"
cmp -s "$T/moved.lazy" "$T/orig.lazy" \
    && ok "prog.moved: the lazy stream is untouched" || bad "lazy stream" "differs"
[ "$("$MKB" dump "$T/build/prog.moved" bind)" != "$("$MKB" dump "$P" bind)" ] \
    && ok "prog.moved: the bind stream was rewritten" || bad "bind stream" "unchanged"

cp "$P" "$T/run/prog"; cp "$T/build/prog.moved" "$T/run/prog.moved"
cp "$T/build/lib/libw.dylib" "$T/run/lib/libw.dylib"

# runs NAME WANTED_RC WANTED_OUT CMD...
runs() {
    name=$1 wrc=$2 wout=$3; shift 3
    out=$("$@" 2>"$T/err"); rc=$?
    [ "$rc" -eq "$wrc" ] && [ "$out" = "$wout" ] && ok "$name" \
        || bad "$name" "exit $rc (wanted $wrc), output '$out' (wanted '$wout'), stderr '$(cat "$T/err")'"
}
nl='
'
runs "present lib, prog.moved: launched, guarded 42" 0 "launched${nl}guarded 42" "$T/run/prog.moved"
runs "present lib, prog: launched, guarded 42" 0 "launched${nl}guarded 42" "$T/run/prog"

cp "$T/absent/libw.dylib" "$T/run/lib/libw.dylib"
runs "absent lib, prog: dyld refuses the launch" 133 "" "$T/run/prog"
grep -q 'Symbol not found' "$T/err" && ok "absent lib, prog: dyld says Symbol not found" \
    || bad "absent prog stderr" "$(cat "$T/err")"
runs "absent lib, prog.moved: launches, no guarded line" 0 "launched" "$T/run/prog.moved"
runs "absent lib, prog.moved unguarded: launched, then SIGSEGV" 139 "launched" "$T/run/prog.moved" unguarded
! grep -q 'Symbol not found' "$T/err" && ok "absent lib, prog.moved unguarded: killed by the call, not by dyld" \
    || bad "unguarded stderr" "$(cat "$T/err")"

echo "import_weaken_runs_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: import_weaken_runs_test.sh'
