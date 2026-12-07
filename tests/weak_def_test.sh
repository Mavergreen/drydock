#!/bin/sh
# platform: macOS-only -- Mach-O fixtures built with clang22 and ld64.lld, and mkbindstream
# tests/weak_def_test.sh -- the `weak-def announce SYMBOL...` statement, and the
# `weak-defs` report that writes it.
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
grep -q "^      set MH_WEAK_DEFINES$" "$T/run.err" \
    && ok "empty: ... and says it set MH_WEAK_DEFINES" \
    || bad "empty: flag log" "$(cat "$T/run.err")"

run "$T/one" "$T/two" "weak-def announce _strong"
[ "$run_rc" -eq 0 ] && cmp -s "$T/one" "$T/two" \
    && ok "again: announcing what is announced changes no byte" \
    || bad "again" "exit $run_rc: $(cat "$T/run.err"); $(cmp "$T/one" "$T/two" 2>&1)"
grep -q "announced 0 strong definitions (1 already announced)" "$T/run.err" \
    && ok "again: ... and the report says it was already announced" \
    || bad "again: report" "$(cat "$T/run.err")"
grep -q "set MH_WEAK_DEFINES" "$T/run.err" \
    && bad "again: flag log" "the flag was already set, yet: $(cat "$T/run.err")" \
    || ok "again: ... and, the flag already set, does not say it set MH_WEAK_DEFINES"
"$MKB" clearflag "$T/one" "$T/one0" 8000
run "$T/one0" "$T/one1" "weak-def announce _strong"
[ "$run_rc" -eq 0 ] && has_weak_defines "$T/one1" && [ "$(weak_hex "$T/one1")" = "$(hex _strong)" ] &&
    grep -q "announced 0 strong definitions (1 already announced)" "$T/run.err" &&
    grep -q "^      set MH_WEAK_DEFINES$" "$T/run.err" \
    && ok "flag only: announced but with MH_WEAK_DEFINES clear, it sets the flag, adds nothing, and says so" \
    || bad "flag only" "exit $run_rc: $(weak_hex "$T/one1" 2>&1): $(cat "$T/run.err")"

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

# ============================================================================
# weak-defs: the report of what the program has not announced
# ============================================================================
FLOOR="$ROOT/tests/data/loads/floor-mini.tsv"
mkdir -p "$T/lib"
cat >"$T/w.c" <<'EOF'
__attribute__((weak)) int strong(void) { return 10; }
__attribute__((weak)) int strong2(void) { return 20; }
int w(void) { return strong() + strong2(); }
EOF
"$CC" $FF -dynamiclib -install_name @rpath/libw.dylib -o "$T/lib/libw.dylib" "$T/w.c"
LIBW="$T/lib/libw.dylib"
# Each program calls w(), so the linker keeps its load of libw.
printf 'int w(void);\nint strong(void) { return 1; }\nint strong2(void) { return 2; }\nint main(void) { return strong() + strong2() + w(); }\n' >"$T/sw.c"
printf 'int w(void);\nint strong(void) { return 1; }\nint main(void) { return strong() + w(); }\n' >"$T/s1.c"
"$CC" $FF -o "$T/sw" "$T/sw.c" "$LIBW" -Wl,-rpath,"$T/lib"
"$CC" $FF -o "$T/s1" "$T/s1.c" "$LIBW" -Wl,-rpath,"$T/lib"
# The linker announces both itself; emptied, nothing is.
"$MKB" set "$T/sw" "$T/sw0" weak done
"$MKB" set "$T/s1" "$T/s10" weak done

# wd OUT ARG... -- run `weak-defs`, stdout to OUT, stderr to OUT.err; sets wd_rc.
wd() {
    wd_out=$1; shift
    wd_rc=0
    "$DMR" weak-defs "$@" >"$wd_out" 2>"$wd_out.err" || wd_rc=$?
}
H=$(printf 'arch\tsymbol\tlibrary\tannounced')
row() { printf '%s\t%s\t%s\t%s' "$1" "$2" "$LIBW" "$3"; }

wd "$T/wd.sw0" --floor "$FLOOR" "$T/sw0"
want=$(printf '%s\n%s\n%s\n\n%s' "$H" "$(row x86_64 _strong no)" "$(row x86_64 _strong2 no)" \
    "weak-def announce-colliding $LIBW")
[ "$wd_rc" -eq 1 ] && [ "$(cat "$T/wd.sw0")" = "$want" ] \
    && ok "weak-defs: both unannounced, a row each and one announce-colliding statement naming libw, exit 1" \
    || bad "weak-defs: unannounced" "exit $wd_rc; got [$(cat "$T/wd.sw0")], wanted [$want]; $(cat "$T/wd.sw0.err")"
grep -q "1 floor image" "$T/wd.sw0.err" \
    && ok "weak-defs: ... and stderr says one floor image went uncompared" \
    || bad "weak-defs: floor count" "$(cat "$T/wd.sw0.err")"

run "$T/sw0" "$T/sw1" "$(tail -1 "$T/wd.sw0")"
wd "$T/wd.sw1" --floor "$FLOOR" "$T/sw1"
want=$(printf '%s\n%s\n%s' "$H" "$(row x86_64 _strong yes)" "$(row x86_64 _strong2 yes)")
[ "$run_rc" -eq 0 ] && [ "$wd_rc" -eq 0 ] && [ "$(cat "$T/wd.sw1")" = "$want" ] \
    && ok "weak-defs: after its statement runs, both are announced and there is no statement, exit 0" \
    || bad "weak-defs: after" "script exit $run_rc, report exit $wd_rc: [$(cat "$T/wd.sw1")]; $(cat "$T/run.err" "$T/wd.sw1.err")"

wd "$T/wd.sw" --floor "$FLOOR" "$T/sw"
[ "$wd_rc" -eq 0 ] && [ "$(cat "$T/wd.sw")" = "$want" ] \
    && ok "weak-defs: as ld64.lld linked it, both are already announced" \
    || bad "weak-defs: as linked" "exit $wd_rc: [$(cat "$T/wd.sw")]; $(cat "$T/wd.sw.err")"

"$MKB" clearflag "$T/sw" "$T/swnf" 8000
wd "$T/wd.swnf" --floor "$FLOOR" "$T/swnf"
want=$(printf '%s\n%s\n%s\n\n%s' "$H" "$(row x86_64 _strong no)" "$(row x86_64 _strong2 no)" \
    "weak-def announce-colliding $LIBW")
[ "$wd_rc" -eq 1 ] && [ "$(cat "$T/wd.swnf")" = "$want" ] \
    && ok "weak-defs: announcements without MH_WEAK_DEFINES abort like none, so the rows say no and the statement follows" \
    || bad "weak-defs: flag clear" "exit $wd_rc: [$(cat "$T/wd.swnf")], wanted [$want]; $(cat "$T/wd.swnf.err")"
run "$T/swnf" "$T/swnf1" "$(tail -1 "$T/wd.swnf")"
wd "$T/wd.swnf1" --floor "$FLOOR" "$T/swnf1"
[ "$run_rc" -eq 0 ] && [ "$wd_rc" -eq 0 ] && cmp -s "$T/wd.swnf1" "$T/wd.sw" \
    && ok "weak-defs: ... and running that statement, which only sets the flag, leaves nothing unannounced" \
    || bad "weak-defs: flag clear, after" "script exit $run_rc, report exit $wd_rc: [$(cat "$T/wd.swnf1")]; $(cat "$T/run.err" "$T/wd.swnf1.err")"

wd "$T/wd.s10" --floor "$FLOOR" "$T/s10"
want=$(printf '%s\n%s\n\n%s' "$H" "$(row x86_64 _strong no)" "weak-def announce-colliding $LIBW")
[ "$wd_rc" -eq 1 ] && [ "$(cat "$T/wd.s10")" = "$want" ] \
    && ok "weak-defs: a program defining only _strong gets one row; _strong2 is not its finding" \
    || bad "weak-defs: subset" "exit $wd_rc: [$(cat "$T/wd.s10")], wanted [$want]; $(cat "$T/wd.s10.err")"

wd "$T/wd.named" --floor "$FLOOR" "$T/sw0" "$T/lib/../lib/libw.dylib"
[ "$wd_rc" -eq 1 ] && cmp -s "$T/wd.named" "$T/wd.sw0" \
    && ok "weak-defs: libw reached through the graph and named too gives its rows once" \
    || bad "weak-defs: named and reached" "exit $wd_rc: $(diff "$T/wd.sw0" "$T/wd.named")"
wd "$T/wd.p0" --floor "$FLOOR" "$T/p0" "$LIBW"
want=$(printf '%s\n%s\n%s\n\n%s' "$H" "$(row x86_64 _strong no)" "$(row x86_64 _strong2 no)" \
    "weak-def announce-colliding $LIBW")
[ "$wd_rc" -eq 1 ] && [ "$(cat "$T/wd.p0")" = "$want" ] \
    && ok "weak-defs: a library named on the command line is compared though the program does not load it" \
    || bad "weak-defs: named only" "exit $wd_rc: [$(cat "$T/wd.p0")]; $(cat "$T/wd.p0.err")"

"$BIN/makefat" "$T/fsame" "$T/sw0" 0x1000007 3 12 "$T/sw0" 0x1000007 8 12
wd "$T/wd.fsame" --floor "$FLOOR" "$T/fsame"
want=$(printf '%s\n%s\n%s\n%s\n%s\n\n%s' "$H" "$(row x86_64 _strong no)" "$(row x86_64 _strong2 no)" \
    "$(row x86_64h _strong no)" "$(row x86_64h _strong2 no)" "weak-def announce-colliding $LIBW")
[ "$wd_rc" -eq 1 ] && [ "$(cat "$T/wd.fsame")" = "$want" ] \
    && ok "weak-defs: fat, slices agreeing: rows per slice, one statement" \
    || bad "weak-defs: fat agrees" "exit $wd_rc: [$(cat "$T/wd.fsame")], wanted [$want]; $(cat "$T/wd.fsame.err")"

"$BIN/makefat" "$T/fdiff" "$T/s10" 0x1000007 3 12 "$T/sw0" 0x1000007 8 12
wd "$T/wd.fdiff" --floor "$FLOOR" "$T/fdiff"
want=$(printf '%s\n%s\n%s\n%s\n\n%s' "$H" "$(row x86_64 _strong no)" \
    "$(row x86_64h _strong no)" "$(row x86_64h _strong2 no)" "weak-def announce-colliding $LIBW")
[ "$wd_rc" -eq 1 ] && [ "$(cat "$T/wd.fdiff")" = "$want" ] \
    && ok "weak-defs: fat, slices differing: still one statement, which computes each slice's set" \
    || bad "weak-defs: fat differs" "exit $wd_rc: [$(cat "$T/wd.fdiff")], wanted [$want]; $(cat "$T/wd.fdiff.err")"
run "$T/fdiff" "$T/fd2" "$(tail -1 "$T/wd.fdiff")"
wd "$T/wd.fd2" --floor "$FLOOR" "$T/fd2"
[ "$run_rc" -eq 0 ] && [ "$wd_rc" -eq 0 ] \
    && ok "weak-defs: ... and that statement, run, leaves nothing unannounced in either slice" \
    || bad "weak-defs: fat statement" "script exit $run_rc, report exit $wd_rc: [$(cat "$T/wd.fd2")]; $(cat "$T/run.err" "$T/wd.fd2.err")"

mkdir -p "$T/lib dir"
cp "$LIBW" "$T/lib dir/libw \"#1\" bob's.dylib"
wd "$T/wd.space" --floor "$FLOOR" "$T/p0" "$T/lib dir/libw \"#1\" bob's.dylib"
run "$T/p0" "$T/space" "$(tail -1 "$T/wd.space")"
[ "$wd_rc" -eq 1 ] && [ "$run_rc" -eq 0 ] && [ "$(weak_hex "$T/space")" = "$(hex _strong _strong2)" ] \
    && ok "weak-defs: a library path with a blank, both quotes and a # is quoted so its statement runs" \
    || bad "weak-defs: quoting" "report exit $wd_rc, script exit $run_rc: $(tail -1 "$T/wd.space"): $(cat "$T/run.err")"

cp "$LIBW" "$T/lib/bob's.dylib"
wd "$T/wd.apos" --floor "$FLOOR" "$T/p0" "$T/lib/bob's.dylib"
run "$T/p0" "$T/apos" "$(tail -1 "$T/wd.apos")"
[ "$wd_rc" -eq 1 ] && [ "$run_rc" -eq 0 ] && [ "$(weak_hex "$T/apos")" = "$(hex _strong _strong2)" ] \
    && ok "weak-defs: a library path whose only special character is a single quote is quoted so its statement runs" \
    || bad "weak-defs: single quote" "report exit $wd_rc, script exit $run_rc: $(tail -1 "$T/wd.apos"): $(cat "$T/run.err")"

ln -s libw.dylib "$T/lib/libw-link.dylib"
wd "$T/wd.link" --floor "$FLOOR" "$T/p0" "$T/lib/libw-link.dylib"
[ "$wd_rc" -eq 1 ] && [ "$(tail -1 "$T/wd.link")" = "weak-def announce-colliding $T/lib/libw-link.dylib" ] \
    && ok "weak-defs: a library reached through a symlink is named by the link, which survives the file's next version" \
    || bad "weak-defs: symlink" "exit $wd_rc: $(cat "$T/wd.link")"

mkdir -p "$T/emptyroot"
wd "$T/wd.missing" --root "$T/emptyroot" --floor "$FLOOR" "$T/sw0"
[ "$wd_rc" -eq 3 ] && [ ! -s "$T/wd.missing" ] && grep -q "@rpath/libw.dylib" "$T/wd.missing.err" \
    && ok "weak-defs: a library it loads and could not read exits 3, naming it, with no report" \
    || bad "weak-defs: missing" "exit $wd_rc: [$(cat "$T/wd.missing")]; $(cat "$T/wd.missing.err")"
"$CC" $FF -o "$T/swk" "$T/s1.c" -Wl,-weak_library,"$LIBW" -Wl,-rpath,"$T/lib"
"$MKB" set "$T/swk" "$T/swk0" weak done
wd "$T/wd.swk" --root "$T/emptyroot" --floor "$FLOOR" "$T/swk0"
[ "$wd_rc" -eq 0 ] && [ "$(cat "$T/wd.swk")" = "$H" ] && grep -q "1 load not compared" "$T/wd.swk.err" \
    && ok "weak-defs: a weak load not found is not compared, as dyld skips it, and stderr says so" \
    || bad "weak-defs: missing weak load" "exit $wd_rc: [$(cat "$T/wd.swk")]; $(cat "$T/wd.swk.err")"
# A load of a system path that is in neither --root nor the floor table.
"$CC" $FF -dynamiclib -install_name /usr/lib/libdrydocknotinfloor.dylib -o "$T/libnf.dylib" "$T/w.c"
"$CC" $FF -o "$T/snf" "$T/s1.c" "$T/libnf.dylib"
"$MKB" set "$T/snf" "$T/snf0" weak done
wd "$T/wd.snf" --floor "$FLOOR" "$T/snf0"
[ "$wd_rc" -eq 0 ] && [ "$(cat "$T/wd.snf")" = "$H" ] && grep -q "1 load not compared" "$T/wd.snf.err" \
    && ok "weak-defs: an unread system load is not compared, and stderr says so" \
    || bad "weak-defs: unread system load" "exit $wd_rc: [$(cat "$T/wd.snf")]; $(cat "$T/wd.snf.err")"

wd "$T/wd.usage" --floor "$FLOOR"
[ "$wd_rc" -eq 2 ] && ok "weak-defs: no FILE is a usage error, exit 2" || bad "weak-defs: usage" "exit $wd_rc"
wd "$T/wd.nofile" --floor "$FLOOR" "$T/no-such-file"
[ "$wd_rc" -eq 3 ] && ok "weak-defs: an unreadable FILE exits 3" || bad "weak-defs: unreadable" "exit $wd_rc"
wd "$T/wd.badlib" --floor "$FLOOR" "$T/sw0" "$T/w.c"
[ "$wd_rc" -eq 3 ] && grep -q "w.c" "$T/wd.badlib.err" \
    && ok "weak-defs: a LIB that is not a Mach-O exits 3, naming it" \
    || bad "weak-defs: malformed lib" "exit $wd_rc: $(cat "$T/wd.badlib.err")"

# ============================================================================
# announce-colliding: the set weak-defs reports, computed at rewrite time
# ============================================================================
run "$T/sw0" "$T/c1" "weak-def announce-colliding $LIBW"
[ "$run_rc" -eq 0 ] && [ "$(weak_hex "$T/c1")" = "$(hex _strong _strong2)" ] && has_weak_defines "$T/c1" \
    && ok "colliding: both of libw's weak definitions the program defines strongly are announced" \
    || bad "colliding" "exit $run_rc: $(weak_hex "$T/c1" 2>&1): $(cat "$T/run.err")"
grep -q "^      colliding with 1 library: 2 symbols$" "$T/run.err" &&
    grep -q "^      newly announced: _strong _strong2$" "$T/run.err" \
    && ok "colliding: ... and the report counts the library and names what it announced" \
    || bad "colliding: report" "$(cat "$T/run.err")"
run "$T/sw0" "$T/c1x" "weak-def announce _strong _strong2"
cmp -s "$T/c1" "$T/c1x" \
    && ok "colliding: ... byte for byte what naming them gives" \
    || bad "colliding: same bytes" "$(cmp "$T/c1" "$T/c1x" 2>&1)"
run "$T/c1" "$T/c2" "weak-def announce-colliding $LIBW"
[ "$run_rc" -eq 0 ] && cmp -s "$T/c1" "$T/c2" &&
    grep -q "^      already announced: _strong _strong2$" "$T/run.err" &&
    ! grep -q "newly announced" "$T/run.err" \
    && ok "colliding again: no byte changes, and the report says both were already announced" \
    || bad "colliding again" "exit $run_rc: $(cmp "$T/c1" "$T/c2" 2>&1): $(cat "$T/run.err")"
run "$T/s10" "$T/c3" "weak-def announce-colliding $LIBW"
[ "$run_rc" -eq 0 ] && [ "$(weak_hex "$T/c3")" = "$(hex _strong)" ] \
    && ok "colliding: a program defining only _strong announces only _strong" \
    || bad "colliding: subset" "exit $run_rc: $(weak_hex "$T/c3" 2>&1): $(cat "$T/run.err")"
run "$T/swnf" "$T/c4" "weak-def announce-colliding $LIBW"
[ "$run_rc" -eq 0 ] && has_weak_defines "$T/c4" &&
    grep -q "announced 0 strong definitions (2 already announced)" "$T/run.err" &&
    grep -q "^      set MH_WEAK_DEFINES$" "$T/run.err" \
    && ok "colliding: announced but with MH_WEAK_DEFINES clear, it sets the flag and adds nothing" \
    || bad "colliding: flag only" "exit $run_rc: $(cat "$T/run.err")"
printf 'int other(void) { return 0; }\n' >"$T/none.c"
"$CC" $FF -dynamiclib -install_name @rpath/libnone.dylib -o "$T/lib/libnone.dylib" "$T/none.c"
run "$T/sw0" "$T/c5" "weak-def announce-colliding $T/lib/libnone.dylib"
[ "$run_rc" -eq 0 ] && cmp -s "$T/sw0" "$T/c5" &&
    grep -q "^      colliding with 1 library: 0 symbols$" "$T/run.err" \
    && ok "colliding: nothing collides, so it succeeds and changes no byte" \
    || bad "colliding: empty" "exit $run_rc: $(cmp "$T/sw0" "$T/c5" 2>&1): $(cat "$T/run.err")"
"$CC" $FF -dynamiclib -install_name @rpath/libw2.dylib -o "$T/lib/libw2.dylib" "$T/w.c"
run "$T/sw0" "$T/c6" "weak-def announce-colliding $LIBW $LIBW $T/lib/libw2.dylib"
[ "$run_rc" -eq 0 ] && cmp -s "$T/c1" "$T/c6" &&
    grep -q "^      colliding with 3 libraries: 2 symbols$" "$T/run.err" \
    && ok "colliding: a symbol several LIBs define weakly is announced once" \
    || bad "colliding: duplicates" "exit $run_rc: $(cmp "$T/c1" "$T/c6" 2>&1): $(cat "$T/run.err")"
run "$T/fdiff" "$T/c7" "weak-def announce-colliding $LIBW"
[ "$run_rc" -eq 0 ] || bad "colliding: fat" "exit $run_rc: $(cat "$T/run.err")"
"$LIPO" -thin x86_64 -output "$T/c7.x86_64" "$T/c7"
"$LIPO" -thin x86_64h -output "$T/c7.x86_64h" "$T/c7"
[ "$(weak_hex "$T/c7.x86_64")" = "$(hex _strong)" ] && [ "$(weak_hex "$T/c7.x86_64h")" = "$(hex _strong _strong2)" ] \
    && ok "colliding: fat, each slice announces its own set" \
    || bad "colliding: fat sets" "$(weak_hex "$T/c7.x86_64") / $(weak_hex "$T/c7.x86_64h")"
refused "colliding: a LIB that does not exist" "$T/sw0" "weak-def announce-colliding: $T/no-such-lib.dylib: cannot open or read" "weak-def announce-colliding $T/no-such-lib.dylib"
refused "colliding: announce's refusals speak for this statement" "$T/chained" "weak-def announce-colliding _strong _strong2: .*write \`fixups set classic\` first" "weak-def announce-colliding $LIBW"
refused "colliding: nothing collides, but announce could never write this image" "$T/chained" "weak-def announce-colliding: .*write \`fixups set classic\` first" "weak-def announce-colliding $T/lib/libnone.dylib"
refused "colliding: a LIB that is not a Mach-O" "$T/sw0" "w.c" "weak-def announce-colliding $T/w.c"
# libw with its cputype made CPU_TYPE_ARM64 (0x0100000c, little-endian at offset 4): no slice for x86_64.
cp "$LIBW" "$T/lib/libarm.dylib"
printf '\014\000\000\001' | dd of="$T/lib/libarm.dylib" bs=1 seek=4 conv=notrunc 2>/dev/null
run "$T/sw0" "$T/c8" "weak-def announce-colliding $T/lib/libarm.dylib $LIBW"
[ "$run_rc" -eq 0 ] && cmp -s "$T/c1" "$T/c8" &&
    grep -q "libarm.dylib has no x86_64 slice; not compared" "$T/run.err" \
    && ok "colliding: a LIB with no slice for this one is skipped, as dyld would not load it, and the report says so" \
    || bad "colliding: no slice" "exit $run_rc: $(cmp "$T/c1" "$T/c8" 2>&1): $(cat "$T/run.err")"
# A universal program whose second slice no LIB serves: the line weak-defs writes still runs.
cp "$T/sw0" "$T/sw0arm"
printf '\014\000\000\001' | dd of="$T/sw0arm" bs=1 seek=4 conv=notrunc 2>/dev/null
"$BIN/makefat" "$T/funi" "$T/sw0" 0x1000007 3 12 "$T/sw0arm" 0x100000c 0 12
wd "$T/wd.funi" --floor "$FLOOR" "$T/funi" "$LIBW"
run "$T/funi" "$T/funi.out" "$(tail -1 "$T/wd.funi")"
[ "$wd_rc" -eq 1 ] && [ "$run_rc" -eq 0 ] \
    && ok "colliding: weak-defs' line runs on a universal program whose arm64 slice libw does not serve" \
    || bad "colliding: universal" "report exit $wd_rc, script exit $run_rc: $(cat "$T/wd.funi" "$T/run.err")"

reached_end=1
echo "weak_def_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: weak_def_test.sh'
