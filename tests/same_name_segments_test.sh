#!/bin/sh
# platform: macOS-only -- Mach-O fixtures built with clang22 and ld64.lld, run on this host
# tests/same_name_segments_test.sh -- `segment rename __DATA_CONST __DATA` (which
# `target 10.9` derives where __DATA_CONST carries __objc_ sections) leaves two
# adjacent segments named __DATA. A bind's segment index counts LC_SEGMENT_64
# commands in load-command order, as dyld reads it, so the rename leaves every
# bind stream byte for byte as the linker wrote it, and 10.9's dyld binds both
# segments. llvm-objdump instead numbers segments by where consecutive
# sections' segment names change, so it counts the two __DATA as one and
# rejects the second's index as "bad segIndex (too large)". The second renamed
# in a copy, it reads the same streams cleanly: the index is the only thing
# it objects to.
set -u
BIN="${1:?usage: same_name_segments_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$ROOT/tests/lib/toolchain.sh"
. "$ROOT/tests/lib/exec-arch.sh"
CC_ARCH=$("$CC" -dumpmachine | sed 's/-.*//')
OBJDUMP=$(dirname "$NM")/llvm-objdump

T=$(mktemp -d "${TMPDIR:-/tmp}/same_name_segments_test.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM
fails=0
ok()  { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }

"$HOST_CC" -O2 -o "$T/mkbindstream" "$HERE/mkbindstream.c" || exit 1
MKB="$T/mkbindstream"

echo 'int fw(void) { return 42; }' >"$T/w.c"
cat >"$T/p.c" <<'C'
#include <stdio.h>
extern int fw(void);
int (*const cp)(void) = fw;
int (*volatile dp)(void) = fw;
int main(void) { printf("%d %d\n", cp(), dp()); return 0; }
C
"$CC" -dynamiclib -install_name "$T/libw.dylib" -o "$T/libw.dylib" "$T/w.c" || exit 1
# cp's pointer goes to __DATA_CONST, dp's stays in __DATA.
"$CC" -o "$T/p" "$T/p.c" "$T/libw.dylib" -Wl,-rename_section,__DATA,__const,__DATA_CONST,__const || exit 1

# segs FILE -- the LC_SEGMENT_64 names in load-command order, one line.
segs() { "$DMR" info "$1" | awk '$1 ~ /^segname=/ { sub("segname=", "", $1); printf "%s ", $1 }'; }
segs_p=$(segs "$T/p")
[ "$segs_p" = "__PAGEZERO __TEXT __DATA_CONST __DATA __LINKEDIT " ] \
    || bad "precondition" "segments are '$segs_p'"

printf 'segment rename __DATA_CONST __DATA\n' | "$DMR" "$T/p" "$T/p.out" >/dev/null 2>"$T/err" \
    || { echo "same_name_segments_test: segment rename refused: $(cat "$T/err")" >&2; exit 1; }
[ "$(segs "$T/p.out")" = "__PAGEZERO __TEXT __DATA __DATA __LINKEDIT " ] \
    && ok "renamed: two adjacent segments are named __DATA" \
    || bad "renamed" "segments are '$(segs "$T/p.out")'"
same=1
for st in bind lazy weak; do
    [ "$("$MKB" dump "$T/p.out" $st)" = "$("$MKB" dump "$T/p" $st)" ] || same=0
done
[ "$same" -eq 1 ] && ok "renamed: every bind stream is byte for byte the linker's, segment indices included" \
    || bad "streams" "the rename changed a bind stream"
n=$("$DMR" imports "$T/p.out" | awk -F'\t' 'NR==1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
    $c["symbol"] == "_fw" && $c["stream"] == "bind" { n++ } END { print n + 0 }')
[ "$n" -eq 2 ] && ok "renamed: drydock's own decoder reads both binds of _fw" \
    || bad "imports" "$n binds of _fw: $("$DMR" imports "$T/p.out" 2>&1)"

"$OBJDUMP" --macho --bind --lazy-bind --weak-bind "$T/p" >/dev/null 2>"$T/od.err" && [ ! -s "$T/od.err" ] \
    && ok "llvm-objdump reads the original" || bad "llvm-objdump, original" "$(cat "$T/od.err")"
if "$OBJDUMP" --macho --bind --lazy-bind --weak-bind "$T/p.out" >/dev/null 2>"$T/od.err" && [ ! -s "$T/od.err" ]; then
    ok "llvm-objdump reads the renamed image: it numbers segments by load command now"
else
    grep -q "BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB bad segIndex (too large)" "$T/od.err" \
        && ok "llvm-objdump rejects the renamed image's index into the second __DATA, and nothing else" \
        || bad "llvm-objdump, renamed" "$(cat "$T/od.err")"
fi
"$MKB" renameseg "$T/p.out" "$T/p.datb" 3 __DATB || exit 1
"$OBJDUMP" --macho --bind "$T/p.datb" >"$T/od.out" 2>"$T/od.err" && [ ! -s "$T/od.err" ] &&
    grep -q '^__DATA *__const .* _fw$' "$T/od.out" && grep -q '^__DATB *__data .* _fw$' "$T/od.out" \
    && ok "... the second renamed in a copy, llvm-objdump reads the same index into it" \
    || bad "llvm-objdump, second renamed" "$(cat "$T/od.err" "$T/od.out")"

if gate_row "$CC_ARCH" "runs: dyld binds the pointers in both __DATA segments"; then
    out=$("$T/p.out" 2>&1 || :)
    [ "$out" = "42 42" ] && ok "runs: dyld binds the pointers in both __DATA segments" \
        || bad "runs" "printed '$out', wanted '42 42'"
fi

echo "same_name_segments_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: same_name_segments_test.sh'
