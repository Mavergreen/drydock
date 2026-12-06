#!/bin/sh
# platform: macOS-only -- runs fixtures through 10.9's dyld; skips (77) on any other host
# tests/import_weaken_runs_test.sh -- 10.9's dyld binds a lazy import that has been
# moved into the non-lazy bind stream as a weak import, at launch, so a program
# whose library lacks the symbol still launches. Its lazy binder ignores the
# weak-import flag, which is why the bind has to move. `import weaken` makes
# the move. And `import flatten` makes a bind flat-lookup, so dyld takes it
# from whichever loaded image defines it.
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

P="$T/build/prog"
echo 'import weaken _fw @rpath/libw.dylib' | "$BIN/drydock-macho-rewrite" "$P" "$T/build/prog.moved" \
    || { echo "import_weaken_runs_test: import weaken refused" >&2; exit 1; }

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

# --- import flatten: fw from a second loaded library -------------------------
echo 'int x(void) { return 0; }' >"$T/x.c"
echo 'int fw(void) { return 43; }' >"$T/xfw.c"
"$CC" -dynamiclib -install_name @rpath/libx.dylib -o "$T/build/lib/libx.dylib" "$T/x.c" || exit 1
"$CC" -dynamiclib -install_name @rpath/libx.dylib -o "$T/absent/libx.dylib" "$T/xfw.c" || exit 1
"$CC" -o "$T/build/progx" "$T/prog.c" "$T/build/lib/libw.dylib" \
    -Wl,-needed_library,"$T/build/lib/libx.dylib" -Wl,-rpath,@loader_path/lib || exit 1
echo 'import flatten _fw @rpath/libw.dylib' | "$BIN/drydock-macho-rewrite" "$T/build/progx" "$T/build/progx.flat" \
    || { echo "import_weaken_runs_test: import flatten refused" >&2; exit 1; }
cp "$T/build/progx" "$T/run/progx"; cp "$T/build/progx.flat" "$T/run/progx.flat"
cp "$T/build/lib/libw.dylib" "$T/run/lib/libw.dylib"
cp "$T/absent/libx.dylib" "$T/run/lib/libx.dylib"
runs "flatten, both define fw: the first loaded, libw, supplies it" 0 "launched${nl}guarded 42" "$T/run/progx.flat"
cp "$T/absent/libw.dylib" "$T/run/lib/libw.dylib"
runs "flatten, libw lacks fw: progx is refused by dyld" 133 "" "$T/run/progx"
runs "flatten, libw lacks fw: progx.flat takes fw from libx" 0 "launched${nl}guarded 43" "$T/run/progx.flat"

echo "import_weaken_runs_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: import_weaken_runs_test.sh'
