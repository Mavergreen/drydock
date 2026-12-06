#!/bin/sh
# platform: macOS-only -- Mach-O fixtures built with clang22 and ld64.lld, and mkbindstream
# tests/weak_def_test.sh -- the `weak-def announce SYMBOL...` statement.
#
# Facts about a result come from mkbindstream's `dump` (a stream's bytes) and
# `info` (offsets, __LINKEDIT's size, the header's flags), and from the
# rewrite's own report; never from otool or nm text.
set -eu
BIN="${1:?usage: weak_def_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
[ -x "$DMR" ] || { echo "weak_def_test: $DMR not found" >&2; exit 1; }
[ -x "$BIN/makefat" ] || { echo "weak_def_test: need makefat in $BIN" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/lib/toolchain.sh"
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FF="-mmacosx-version-min=10.9"
T=$(mktemp -d "${TMPDIR:-/tmp}/weak_def_test.XXXXXX")
T=$(cd "$T" && pwd -P)

fails=0
ok()   { echo "PASS $1"; }
bad()  { echo "FAIL $1: $2"; fails=$((fails + 1)); }
reached_end=0
passed=
trap 'rc=$?; rm -rf "$T"; if [ "$reached_end" -eq 0 ]; then
    echo "weak_def_test: FATAL -- aborted early (exit $rc); everything after the last PASS/FAIL line never ran" >&2
fi; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT

"$HOST_CC" -O2 -o "$T/mkbindstream" "$HERE/mkbindstream.c"
MKB="$T/mkbindstream"

field() { "$MKB" info "$1" | awk -v k="$2" -v n="$3" '$1 == k { print $n }'; }
weak_hex() { "$MKB" dump "$1" weak; }
# hex NAME... -- the announcements of NAME..., a DONE, and zero padding to 8.
hex() {
    printf '%s' "$*" | awk '{
        out = ""; n = 0
        for (i = 1; i <= NF; i++) {
            out = out "48"; n++
            for (j = 1; j <= length($i); j++) { out = out sprintf("%02x", ord[substr($i, j, 1)]); n++ }
            out = out "00"; n++
        }
        out = out "00"; n++
        while (n % 8) { out = out "00"; n++ }
        print out
    } BEGIN { for (c = 32; c < 127; c++) ord[sprintf("%c", c)] = c }'
}
has_weak_defines() { f=$(field "$1" flags 2 2>/dev/null) || f=; [ $(( ${f:-0} & 0x8000 )) -ne 0 ]; }

# run FILE OUT STATEMENT... -- the statements, one per line, on stdin.
run() {
    run_in=$1 run_out=$2; shift 2
    rm -f "$run_out"
    run_rc=0
    printf '%s\n' "$@" | "$DMR" "$run_in" "$run_out" >"$T/run.out" 2>"$T/run.err" || run_rc=$?
    return 0
}
# refused NAME FILE PATTERN STATEMENT -- exit 1, nothing written, PATTERN on stderr.
refused() {
    run "$2" "$T/refused.out" "$4"
    [ "$run_rc" -eq 1 ] && [ ! -e "$T/refused.out" ] && grep -q -- "$3" "$T/run.err" \
        && ok "refused: $1" \
        || bad "refused: $1" "exit $run_rc, wanted 1 and /$3/: $(cat "$T/run.err")"
}

cat >"$T/p.c" <<'EOF'
int strong(void) { return 1; }
int strong2(void) { return 2; }
int strong3(void) { return 3; }
int strong4(void) { return 4; }
__attribute__((weak)) int weakdef(void) { return 5; }
__asm__(".globl _abs\n_abs = 0x10\n");
int main(void) { return strong() + strong2() + strong3() + strong4() + weakdef(); }
EOF
"$CC" $FF -o "$T/p" "$T/p.c"
# The same program less its weak definition: ld64.lld writes it no weak-bind
# stream. Its header is made to lack MH_WEAK_DEFINES, so setting it is seen.
sed 's/ + weakdef()//; /weakdef/d' "$T/p.c" >"$T/s.c"
"$CC" $FF -o "$T/s" "$T/s.c"
"$MKB" clearflag "$T/s" "$T/p0" 8000

# ============================================================================
# into an empty weak-bind stream
# ============================================================================
[ "$(field "$T/p0" weak 3)" = 0 ] && ! has_weak_defines "$T/p0" \
    && ok "empty: precondition -- no weak-bind stream, no MH_WEAK_DEFINES" \
    || bad "empty: precondition" "$("$MKB" info "$T/p0")"
run "$T/p0" "$T/one" "weak-def announce _strong"
[ "$run_rc" -eq 0 ] && ok "empty: weak-def announce _strong succeeds" \
    || bad "empty: announce" "exit $run_rc: $(cat "$T/run.err")"
[ "$(weak_hex "$T/one")" = "$(hex _strong)" ] \
    && ok "empty: ... the weak-bind stream is 48 \"_strong\" 00, a DONE, padded to 8" \
    || bad "empty: bytes" "$(weak_hex "$T/one"), wanted $(hex _strong)"
has_weak_defines "$T/one" \
    && ok "empty: ... and the header now has MH_WEAK_DEFINES (0x8000)" \
    || bad "empty: MH_WEAK_DEFINES" "$("$MKB" info "$T/one")"
[ "$(field "$T/one" linkedit 2)" -gt "$(field "$T/p0" linkedit 2)" ] &&
    grep -q "__LINKEDIT extended by [0-9,]* bytes" "$T/run.err" \
    && ok "empty: ... __LINKEDIT grew to hold it, and the report says so" \
    || bad "empty: grew" "$(field "$T/p0" linkedit 2) -> $(field "$T/one" linkedit 2): $(cat "$T/run.err")"
grep -q "announced 1 strong definition (0 already announced)" "$T/run.err" \
    && ok "empty: ... and the report counts what it announced" \
    || bad "empty: report" "$(cat "$T/run.err")"

run "$T/one" "$T/two" "weak-def announce _strong"
[ "$run_rc" -eq 0 ] && cmp -s "$T/one" "$T/two" \
    && ok "again: announcing what is announced changes no byte" \
    || bad "again" "exit $run_rc: $(cat "$T/run.err"); $(cmp "$T/one" "$T/two" 2>&1)"
grep -q "announced 0 strong definitions (1 already announced)" "$T/run.err" \
    && ok "again: ... and the report says it was already announced" \
    || bad "again: report" "$(cat "$T/run.err")"

# ============================================================================
# merged with what is there, in strcmp order
# ============================================================================
# ld64.lld gives _weakdef a weak bind of its own: _strong sorts before it.
# Its offset is the linker's to choose: one ULEB byte, then DO_BIND and DONE.
weak_hex "$T/p" | grep -q "^405f7765616b646566005172[0-7][0-9a-f]9000" \
    && ok "linked: precondition -- the linker's weak-bind stream starts with _weakdef's bind" \
    || bad "linked: precondition" "$(weak_hex "$T/p")"
run "$T/p" "$T/p.out" "weak-def announce _strong"
[ "$run_rc" -eq 0 ] &&
    [ "$(weak_hex "$T/p.out")" = "485f7374726f6e6700$(weak_hex "$T/p" | cut -c1-30)" ] \
    && ok "linked: the announcement goes before _weakdef's bind, which keeps its own" \
    || bad "linked" "exit $run_rc: $(weak_hex "$T/p.out" 2>&1): $(cat "$T/run.err")"
"$MKB" set "$T/p" "$T/ann" weak ann:_strong done
run "$T/ann" "$T/ann.out" "weak-def announce _strong2 _strong"
[ "$run_rc" -eq 0 ] && [ "$(weak_hex "$T/ann.out")" = "$(hex _strong _strong2)" ] \
    && ok "merge: _strong2 goes after the existing _strong, in strcmp order" \
    || bad "merge" "exit $run_rc: $(weak_hex "$T/ann.out" 2>&1), wanted $(hex _strong _strong2): $(cat "$T/run.err")"
grep -q "announced 1 strong definition (1 already announced)" "$T/run.err" \
    && ok "merge: ... and the report counts one new, one already there" \
    || bad "merge: report" "$(cat "$T/run.err")"

run "$T/p0" "$T/four" "weak-def announce _strong4 _strong3 _strong2 _strong"
[ "$run_rc" -eq 0 ] && [ "$(weak_hex "$T/four")" = "$(hex _strong _strong2 _strong3 _strong4)" ] &&
    grep -q "weak-def announce _strong4 _strong3 _strong2 _strong$" "$T/run.err" \
    && ok "list: four operands are all announced, sorted, and the report's statement line names all four" \
    || bad "list" "exit $run_rc: $(weak_hex "$T/four" 2>&1): $(cat "$T/run.err")"

# ============================================================================
# refusals
# ============================================================================
refused "a symbol the image does not export" "$T/p0" "_nosuch: .*does not export" "weak-def announce _strong _nosuch"
refused "a weak definition" "$T/p" "_weakdef: .*weak definition" "weak-def announce _weakdef"
refused "an absolute symbol" "$T/p0" "_abs: .*absolute" "weak-def announce _abs"
"$MKB" noexports "$T/p0" "$T/noexp"
"$MKB" indr "$T/noexp" "$T/reex" _strong2
"$DMR" exports "$T/reex" | awk -F'\t' 'NR==1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
    $c["symbol"] == "_strong2" && $c["kind"] == "reexport" { f = 1 } END { exit !f }' \
    && ok "re-export: precondition -- exports reports _strong2 as a re-export" \
    || bad "re-export: precondition" "$("$DMR" exports "$T/reex" 2>&1)"
refused "a re-exported symbol" "$T/reex" "_strong2: .*reexport" "weak-def announce _strong2"
run "$T/noexp" "$T/noexp.out" "weak-def announce _strong"
[ "$run_rc" -eq 0 ] && [ "$(weak_hex "$T/noexp.out")" = "$(hex _strong)" ] \
    && ok "symbol table: with no export trie, a definition read from the symbol table is announced" \
    || bad "symbol table" "exit $run_rc: $(cat "$T/run.err")"

"$CC" -mmacosx-version-min=12.0 -Wl,-fixup_chains -o "$T/chained" "$T/p.c"
refused "chained fixups" "$T/chained" "write \`fixups set classic\` first" "weak-def announce _strong"

"$CC" $FF -c -o "$T/p.o" "$T/p.c"
refused "a relocatable object" "$T/p.o" "is for linked images" "weak-def announce _strong"

cp "$T/p0" "$T/kext"
printf '\013' | dd of="$T/kext" bs=1 seek=12 conv=notrunc 2>/dev/null
refused "a filetype that is not an executable, dylib or bundle" "$T/kext" "_strong: .*filetype" "weak-def announce _strong"

# ============================================================================
# fat: every slice
# ============================================================================
"$BIN/makefat" "$T/fat" "$T/p0" 0x1000007 3 12 "$T/p0" 0x1000007 8 12
run "$T/fat" "$T/fat.out" "weak-def announce _strong"
[ "$run_rc" -eq 0 ] || bad "fat" "exit $run_rc: $(cat "$T/run.err")"
for a in x86_64 x86_64h; do
    "$LIPO" -thin "$a" -output "$T/fat.$a" "$T/fat.out"
    [ "$(weak_hex "$T/fat.$a")" = "$(hex _strong)" ] && has_weak_defines "$T/fat.$a" \
        && ok "fat: the $a slice announces _strong and has MH_WEAK_DEFINES" \
        || bad "fat: $a" "$(weak_hex "$T/fat.$a"); $("$MKB" info "$T/fat.$a")"
done

reached_end=1
echo "weak_def_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: weak_def_test.sh'
