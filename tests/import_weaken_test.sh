#!/bin/sh
# platform: macOS-only -- Mach-O fixtures built with the host's clang and ld64
# tests/import_weaken_test.sh -- the `import weaken SYMBOL LIB` and
# `import flatten SYMBOL LIB` statements.
#
# Fixtures are linked on this host with -mmacosx-version-min=10.9, so they
# carry LC_DYLD_INFO. Where a case needs a bind stream no linker can be asked
# for -- one symbol bound from two libraries, a stream with no room to grow
# into -- tests/mkbindstream.c writes it by hand into a linked binary. Facts
# about a result come from `drydock-macho-rewrite imports` and mkbindstream's
# `info` and `dump`, read by column name; never from otool or nm text.
set -eu
BIN="${1:?usage: import_weaken_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
[ -x "$DMR" ] || { echo "import_weaken_test: $DMR not found" >&2; exit 1; }
[ -x "$BIN/makefat" ] || { echo "import_weaken_test: need makefat in $BIN" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/lib/toolchain.sh"
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FF="-mmacosx-version-min=10.9"
T=$(mktemp -d "${TMPDIR:-/tmp}/import_weaken_test.XXXXXX")
T=$(cd "$T" && pwd -P)

fails=0
ok()   { echo "PASS $1"; }
bad()  { echo "FAIL $1: $2"; fails=$((fails + 1)); }
reached_end=0
passed=
trap 'rc=$?; rm -rf "$T"; if [ "$reached_end" -eq 0 ]; then
    echo "import_weaken_test: FATAL -- aborted early (exit $rc); everything after the last PASS/FAIL line never ran" >&2
fi; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT

"$HOST_CC" -O2 -o "$T/mkbindstream" "$HERE/mkbindstream.c"
MKB="$T/mkbindstream"

# rows FILE SYMBOL INSTALL_NAME STREAM -- the weak column of each `imports`
# row that matches, in order, space-separated.
rows() {
    "$DMR" imports "$1" 2>/dev/null | awk -F'\t' -v s="$2" -v l="$3" -v st="$4" '
        NR==1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
        $c["symbol"] == s && $c["install_name"] == l && $c["stream"] == st { printf "%s ", $c["weak"] }'
}
# ords FILE SYMBOL STREAM -- the ordinal column of each `imports` row of
# SYMBOL in STREAM, in order, space-separated.
ords() {
    "$DMR" imports "$1" 2>/dev/null | awk -F'\t' -v s="$2" -v st="$3" '
        NR==1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
        $c["symbol"] == s && $c["stream"] == st { printf "%s ", $c["ordinal"] }'
}
# bytes_differ A B -- OFFSET:NEWBYTE for each byte at which two `mkbindstream
# dump` hex strings differ, or "len" if their lengths do.
bytes_differ() {
    awk -v a="$1" -v b="$2" 'BEGIN {
        if (length(a) != length(b)) { print "len"; exit }
        for (i = 1; i <= length(a); i += 2)
            if (substr(a, i, 2) != substr(b, i, 2)) printf "%d:%s ", (i - 1) / 2, substr(b, i, 2)
    }'
}
ordinal_of() {
    "$DMR" info "$1" | awk -v p="$2" 'index($0, "  ordinal=") == 1 {
        split($0, a, " path="); o = a[1]; sub("  ordinal=", "", o)
        if (a[2] == p) { print o; exit } }'
}
field() { "$MKB" info "$1" | awk -v k="$2" -v n="$3" '$1 == k { print $n }'; }

# run FILE OUT STATEMENT... -- the statements, one per line, on stdin.
run() {
    run_in=$1 run_out=$2; shift 2
    rm -f "$run_out"
    run_rc=0
    printf '%s\n' "$@" | "$DMR" "$run_in" "$run_out" >"$T/run.out" 2>"$T/run.err" || run_rc=$?
    return 0
}

# --- libraries and programs ---------------------------------------------------
cat >"$T/a.c" <<'EOF'
int a_data(void) { return 7; }
int a_fn(void) { return 8; }
int a_fn2(void) { return 9; }
int dup(void) { return 10; }
EOF
cat >"$T/b.c" <<'EOF'
int dup(void) { return 20; }
EOF
LIBA="$T/liba.dylib" LIBB="$T/libb.dylib"
"$CC" -dynamiclib $FF -install_name "$LIBA" -o "$LIBA" "$T/a.c"
"$CC" -dynamiclib $FF -install_name "$LIBB" -o "$LIBB" "$T/b.c"

cat >"$T/reg.c" <<'EOF'
int a_data(void);
int (*p)(void) = a_data;
int main(void) { return p(); }
EOF
cat >"$T/lazy.c" <<'EOF'
int a_fn(void);
int main(void) { return a_fn(); }
EOF
# a_fn's address is loaded through the GOT and it is also called through a stub.
cat >"$T/gal.c" <<'EOF'
int a_fn(void);
int main(void) { int (*volatile q)(void) = a_fn; return q() + a_fn(); }
EOF
cat >"$T/two.c" <<'EOF'
int a_fn(void); int a_fn2(void); int dup(void);
int main(void) { return a_fn() + a_fn2() + dup(); }
EOF
"$CC" $FF -o "$T/reg" "$T/reg.c" "$LIBA"
"$CC" $FF -o "$T/lazy" "$T/lazy.c" "$LIBA"
"$CC" $FF -o "$T/gal" "$T/gal.c" "$LIBA"
"$CC" $FF -o "$T/two" "$T/two.c" "$LIBA" -Xlinker -needed_library -Xlinker "$LIBB"

# ============================================================================
# a non-lazy import
# ============================================================================
[ "$(rows "$T/reg" _a_data "$LIBA" bind)" = "0 " ] \
    && ok "non-lazy: precondition -- one strong bind of _a_data from liba" \
    || bad "non-lazy: precondition" "$("$DMR" imports "$T/reg")"
run "$T/reg" "$T/reg.out" "import weaken _a_data $LIBA"
[ "$run_rc" -eq 0 ] && ok "non-lazy: import weaken succeeds" \
    || bad "non-lazy: weaken" "exit $run_rc: $(cat "$T/run.err")"
[ "$(rows "$T/reg.out" _a_data "$LIBA" bind)" = "1 " ] \
    && ok "non-lazy: ... its bind is now a weak import" \
    || bad "non-lazy: weak" "$("$DMR" imports "$T/reg.out" 2>&1)"
[ "$("$MKB" nlist "$T/reg.out" _a_data)" = "$("$MKB" nlist "$T/reg" _a_data)" ] \
    && ok "non-lazy: ... still from the same ordinal in the symbol table" \
    || bad "non-lazy: nlist ordinal" "was $("$MKB" nlist "$T/reg" _a_data), now $("$MKB" nlist "$T/reg.out" _a_data)"
# N_WEAK_REF is n_desc bit 0x40.
weakref() { [ $((0x$("$MKB" desc "$1" "$2") & 0x40)) -ne 0 ]; }
! weakref "$T/reg" _a_data && weakref "$T/reg.out" _a_data \
    && ok "non-lazy: ... and the undefined _a_data in the symbol table gains N_WEAK_REF" \
    || bad "non-lazy: N_WEAK_REF" "n_desc was $("$MKB" desc "$T/reg" _a_data), now $("$MKB" desc "$T/reg.out" _a_data)"
grep -q "weakened 1 bind of _a_data (bind 1, lazy 0 flagged, 0 copied)" "$T/run.err" \
    && ok "non-lazy: ... and the log says what it weakened" \
    || bad "non-lazy: log" "$(cat "$T/run.err")"

# ============================================================================
# a lazy-only import
# ============================================================================
[ "$(rows "$T/lazy" _a_fn "$LIBA" lazy)" = "0 " ] && [ -z "$(rows "$T/lazy" _a_fn "$LIBA" bind)" ] \
    && ok "lazy-only: precondition -- _a_fn is lazy and has no bind row" \
    || bad "lazy-only: precondition" "$("$DMR" imports "$T/lazy")"
run "$T/lazy" "$T/lazy.out" "import weaken _a_fn $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(rows "$T/lazy.out" _a_fn "$LIBA" bind)" = "1 " ] \
    && ok "lazy-only: _a_fn gains a weak bind row" \
    || bad "lazy-only: bind row" "exit $run_rc: $(cat "$T/run.err"); $("$DMR" imports "$T/lazy.out" 2>&1)"
[ "$(rows "$T/lazy.out" _a_fn "$LIBA" lazy)" = "1 " ] \
    && ok "lazy-only: ... and keeps its lazy row, a weak import too" \
    || bad "lazy-only: lazy row" "$("$DMR" imports "$T/lazy.out" 2>&1)"
# 405f615f666e00 is SET_SYMBOL_TRAILING_FLAGS_IMM with no flags, then "_a_fn".
[ "$("$MKB" dump "$T/lazy.out" lazy)" = "$("$MKB" dump "$T/lazy" lazy | sed 's/405f615f666e00/415f615f666e00/')" ] &&
    [ "$("$MKB" dump "$T/lazy.out" lazy)" != "$("$MKB" dump "$T/lazy" lazy)" ] \
    && ok "lazy-only: ... the lazy stream differs only by WEAK_IMPORT on _a_fn's symbol opcode" \
    || bad "lazy-only: lazy stream" "$("$MKB" dump "$T/lazy" lazy) -> $("$MKB" dump "$T/lazy.out" lazy)"
[ "$("$MKB" nlist "$T/lazy.out" _a_fn)" = "$("$MKB" nlist "$T/lazy" _a_fn)" ] \
    && ok "lazy-only: ... and the symbol table still names liba's ordinal" \
    || bad "lazy-only: nlist" "$("$MKB" nlist "$T/lazy.out" _a_fn)"
weakref "$T/lazy.out" _a_fn \
    && ok "lazy-only: ... with N_WEAK_REF" \
    || bad "lazy-only: N_WEAK_REF" "n_desc $("$MKB" desc "$T/lazy.out" _a_fn)"

# ============================================================================
# got-and-lazy: both slots
# ============================================================================
[ "$(rows "$T/gal" _a_fn "$LIBA" bind)" = "0 " ] && [ "$(rows "$T/gal" _a_fn "$LIBA" lazy)" = "0 " ] \
    && ok "got-and-lazy: precondition -- _a_fn has one bind row and one lazy row" \
    || bad "got-and-lazy: precondition" "$("$DMR" imports "$T/gal")"
run "$T/gal" "$T/gal.out" "import weaken _a_fn $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(rows "$T/gal.out" _a_fn "$LIBA" bind)" = "1 1 " ] \
    && ok "got-and-lazy: both slots are bound weak at launch" \
    || bad "got-and-lazy: binds" "exit $run_rc: $(cat "$T/run.err"); $("$DMR" imports "$T/gal.out" 2>&1)"
[ "$(rows "$T/gal.out" _a_fn "$LIBA" lazy)" = "1 " ] \
    && ok "got-and-lazy: ... and the lazy bind is a weak import too" \
    || bad "got-and-lazy: lazy" "$("$DMR" imports "$T/gal.out" 2>&1)"
run "$T/gal.out" "$T/gal2.out" "import weaken _a_fn $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(rows "$T/gal2.out" _a_fn "$LIBA" bind)" = "1 1 " ] \
    && ok "got-and-lazy: weakening again adds no third bind" \
    || bad "got-and-lazy: twice" "exit $run_rc: $(cat "$T/run.err"); $("$DMR" imports "$T/gal2.out" 2>&1)"

# ============================================================================
# the same name from another library
# ============================================================================
# liba's _dup is also called, so it keeps a lazy bind that gains a bind row.
A=$(ordinal_of "$T/two" "$LIBA")
B=$(ordinal_of "$T/two" "$LIBB")
[ -n "$B" ] || bad "other library: precondition" "two does not link libb: $("$DMR" info "$T/two")"
"$MKB" set "$T/two" "$T/dup" bind "ord:$A" sym:_dup type:1 seg:2:0 do "ord:$B" sym:_dup do done
run "$T/dup" "$T/dup.out" "import weaken _dup $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(rows "$T/dup.out" _dup "$LIBA" bind)" = "1 1 " ] &&
    [ "$(rows "$T/dup.out" _dup "$LIBB" bind)" = "0 " ] \
    && ok "other library: liba's _dup is weakened, libb's is untouched" \
    || bad "other library" "exit $run_rc: $(cat "$T/run.err"); $("$DMR" imports "$T/dup.out" 2>&1)"

# One lazy symbol opcode serving _dup from liba, weakened, and from libb, kept.
"$MKB" set "$T/two" "$T/duplazy" lazy seg:2:0 "ord:$A" sym:_dup do "ord:$B" do done
run "$T/duplazy" "$T/duplazy.out" "import weaken _dup $LIBA"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/duplazy.out" ] && grep -q "shares its symbol opcode" "$T/run.err" \
    && ok "other library, lazy: one symbol opcode serving both is refused, naming why, nothing written" \
    || bad "other library, lazy" "exit $run_rc: $(cat "$T/run.err")"

# ============================================================================
# a stream with no room
# ============================================================================
S=$(ordinal_of "$T/lazy" /usr/lib/libSystem.B.dylib)
"$MKB" set "$T/lazy" "$T/tight" bind "ord:$S" sym:dyld_stub_binder type:1 seg:2:0 do done
run "$T/tight" "$T/tight.out" "import weaken _a_fn $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(rows "$T/tight.out" _a_fn "$LIBA" bind)" = "1 " ] \
    && ok "grow: a bind stream with no room still takes the copied bind" \
    || bad "grow: weaken" "exit $run_rc: $(cat "$T/run.err")"
[ "$(field "$T/tight.out" bind 3)" -gt "$(field "$T/tight" bind 3)" ] \
    && ok "grow: ... the bind stream grew" \
    || bad "grow: sizes" "$("$MKB" info "$T/tight.out")"
grep -q "bind stream grew from [0-9,]* to [0-9,]* bytes; .* __LINKEDIT, which grew from [0-9,]* to [0-9,]* bytes" "$T/run.err" \
    && ok "grow: ... into a grown __LINKEDIT, and stderr says so" \
    || bad "grow: announced" "$(cat "$T/run.err")"

# ============================================================================
# weak binds, non-matches and refusals
# ============================================================================
"$MKB" set "$T/reg" "$T/weak" weak sym:_a_data type:1 seg:2:0 do done
run "$T/weak" "$T/weak.out" "import weaken _a_data $LIBA"
[ "$run_rc" -eq 0 ] && grep -q "WARNING: _a_data appears in the weak-bind table" "$T/run.err" \
    && ok "weak-bind: a weak-bind entry of the symbol is warned about" \
    || bad "weak-bind: warning" "exit $run_rc: $(cat "$T/run.err")"

run "$T/lazy" "$T/none.out" "import weaken _nosuch $LIBA"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/none.out" ] && grep -q "import weaken _nosuch .* matched nothing" "$T/run.err" \
    && ok "matched nothing: refused by default, nothing written" \
    || bad "matched nothing" "exit $run_rc: $(cat "$T/run.err")"
run "$T/lazy" "$T/none.out" allow-unmatched "import weaken _nosuch $LIBA"
[ "$run_rc" -eq 0 ] && grep -q "import weaken _nosuch .* matched nothing" "$T/run.err" \
    && ok "matched nothing: ... and allow-unmatched reports it instead" \
    || bad "matched nothing: allow-unmatched" "exit $run_rc: $(cat "$T/run.err")"

# A slice that does not load LIB matches nothing, as redirect's FROM-LIB does.
run "$T/lazy" "$T/nolib.out" "import weaken _a_fn $LIBB"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/nolib.out" ] && grep -q "import weaken _a_fn $LIBB matched nothing" "$T/run.err" \
    && ok "LIB not loaded: matches nothing, refused by default, nothing written" \
    || bad "LIB not loaded" "exit $run_rc: $(cat "$T/run.err")"
run "$T/lazy" "$T/nolib.out" allow-unmatched "import weaken _a_fn $LIBB"
[ "$run_rc" -eq 0 ] && grep -q "no bind of _a_fn names that library here" "$T/run.err" \
    && ok "LIB not loaded: ... and allow-unmatched lets it through" \
    || bad "LIB not loaded: allow-unmatched" "exit $run_rc: $(cat "$T/run.err")"

run "$T/lazy" "$T/arity.out" "import weaken _a_fn"
[ "$run_rc" -eq 2 ] && grep -q "takes 2 arguments (got 1)" "$T/run.err" \
    && ok "parse: one operand is a parse error (2)" \
    || bad "parse: arity" "exit $run_rc: $(cat "$T/run.err")"

"$HOST_CC" -O2 -I "$HERE/../src" -o "$T/mkchained" "$HERE/mkchained.c"
"$T/mkchained" make "$T/chained"
run "$T/chained" "$T/chained.out" "import weaken _mkchained_sym /a"
[ "$run_rc" -eq 1 ] && grep -q "put \`fixups set classic\` before this statement" "$T/run.err" \
    && ok "chained fixups: refused, naming fixups set classic as the remedy" \
    || bad "chained fixups" "exit $run_rc: $(cat "$T/run.err")"

"$MKB" clearflag "$T/lazy" "$T/flat" 80
run "$T/flat" "$T/flat.out" "import weaken _a_fn $LIBA"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/flat.out" ] && grep -q "flat namespace" "$T/run.err" \
    && ok "flat namespace: refused, nothing written" \
    || bad "flat namespace" "exit $run_rc: $(cat "$T/run.err")"

# ============================================================================
# import flatten
# ============================================================================
run "$T/reg" "$T/freg.out" "import flatten _a_data $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(ords "$T/freg.out" _a_data bind)" = "flat " ] \
    && ok "flatten non-lazy: its bind row reads flat" \
    || bad "flatten non-lazy" "exit $run_rc: $(cat "$T/run.err"); $("$DMR" imports "$T/freg.out" 2>&1)"
[ "$("$MKB" nlist "$T/freg.out" _a_data)" = 254 ] && ! weakref "$T/freg.out" _a_data \
    && ok "flatten non-lazy: ... the symbol table's _a_data is DYNAMIC_LOOKUP_ORDINAL, and not weak" \
    || bad "flatten non-lazy: nlist" "ordinal $("$MKB" nlist "$T/freg.out" _a_data), n_desc $("$MKB" desc "$T/freg.out" _a_data)"
grep -q "flattened 1 bind of _a_data (bind 1, lazy 0) and 1 nlist entry, of ordinal" "$T/run.err" \
    && ok "flatten non-lazy: ... and the log says what it flattened" \
    || bad "flatten non-lazy: log" "$(cat "$T/run.err")"

run "$T/lazy" "$T/flazy.out" "import flatten _a_fn $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(ords "$T/flazy.out" _a_fn lazy)" = "flat " ] && [ -z "$(ords "$T/flazy.out" _a_fn bind)" ] \
    && ok "flatten lazy: its lazy row reads flat, and no bind row is added" \
    || bad "flatten lazy" "exit $run_rc: $(cat "$T/run.err"); $("$DMR" imports "$T/flazy.out" 2>&1)"
d=$(bytes_differ "$("$MKB" dump "$T/lazy" lazy)" "$("$MKB" dump "$T/flazy.out" lazy)")
[ "$(field "$T/flazy.out" lazy 2)" = "$(field "$T/lazy" lazy 2)" ] && [ "$(field "$T/flazy.out" lazy 3)" = "$(field "$T/lazy" lazy 3)" ] &&
    [ "$(echo "$d" | wc -w | tr -d ' ')" = 1 ] && [ "${d#*:}" = "3e " ] \
    && ok "flatten lazy: ... the lazy stream keeps its place and size, and only its ordinal opcode changed, to SET_DYLIB_SPECIAL_IMM flat" \
    || bad "flatten lazy: in place" "differing bytes '$d'; $("$MKB" info "$T/flazy.out")"
[ "$("$MKB" dump "$T/flazy.out" bind)" = "$("$MKB" dump "$T/lazy" bind)" ] && [ "$("$MKB" nlist "$T/flazy.out" _a_fn)" = 254 ] \
    && ok "flatten lazy: ... the bind stream is untouched and the symbol table's _a_fn is DYNAMIC_LOOKUP_ORDINAL" \
    || bad "flatten lazy: bind/nlist" "nlist $("$MKB" nlist "$T/flazy.out" _a_fn)"

run "$T/gal" "$T/fgal.out" "import flatten _a_fn $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(ords "$T/fgal.out" _a_fn bind)" = "flat " ] && [ "$(ords "$T/fgal.out" _a_fn lazy)" = "flat " ] \
    && ok "flatten got-and-lazy: both the bind and the lazy row read flat" \
    || bad "flatten got-and-lazy" "exit $run_rc: $(cat "$T/run.err"); $("$DMR" imports "$T/fgal.out" 2>&1)"

run "$T/dup" "$T/fdup.out" "import flatten _dup $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(ords "$T/fdup.out" _dup bind)" = "flat $B " ] && [ "$(rows "$T/fdup.out" _dup "$LIBB" bind)" = "0 " ] \
    && ok "flatten other library: liba's _dup is flat, libb's still names libb" \
    || bad "flatten other library" "exit $run_rc: $(cat "$T/run.err"); $("$DMR" imports "$T/fdup.out" 2>&1)"

# Twenty appended libraries put the twentieth at ordinal 20, which only a
# two-byte SET_DYLIB_ORDINAL_ULEB names; flat lookup's opcode is one byte.
"$CC" $FF -Wl,-headerpad,0x1000 -o "$T/padlazy" "$T/lazy.c" "$LIBA"
i=1
set --
while [ "$i" -le 20 ]; do set -- "$@" "dylib append $T/libx$i.dylib"; i=$((i + 1)); done
run "$T/padlazy" "$T/lazy20" "$@"
L20=$("$DMR" info "$T/lazy20" | awk 'index($0, "  ordinal=20 path=") == 1 { sub(/.* path=/, ""); print }')
[ "$run_rc" -eq 0 ] && [ -n "$L20" ] \
    || bad "flatten ULEB: precondition" "no ordinal 20: exit $run_rc: $(cat "$T/run.err")"
"$MKB" set "$T/lazy20" "$T/uleb" lazy seg:2:0 ord:20 sym:_a_fn do done
run "$T/uleb" "$T/uleb.out" "import flatten _a_fn $L20"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/uleb.out" ] && grep -q "sets its library ordinal with a 2-byte opcode, and flat lookup takes a 1-byte one" "$T/run.err" \
    && ok "flatten ULEB: a lazy program whose ordinal opcode is a ULEB is refused, naming why, nothing written" \
    || bad "flatten ULEB" "exit $run_rc: $(cat "$T/run.err")"

# _a_fn's program sets no ordinal: dyld's lazy binder reads it as 0, not liba.
"$MKB" set "$T/two" "$T/noord" lazy seg:2:0 "ord:$A" sym:_a_fn2 do done seg:2:8 sym:_a_fn do done
run "$T/noord" "$T/noord.out" "import weaken _a_fn $LIBA"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/noord.out" ] && grep -q "the lazy bind of _a_fn sets no library ordinal of its own" "$T/run.err" \
    && ok "weaken: a lazy program with no ordinal of its own is refused, naming why, nothing written" \
    || bad "weaken: lazy ordinal" "exit $run_rc: $(cat "$T/run.err")"
run "$T/noord" "$T/noord2.out" "import weaken _a_fn2 $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(rows "$T/noord2.out" _a_fn2 "$LIBA" bind)" = "1 " ] \
    && ok "weaken: ... while _a_fn2, whose program sets liba's ordinal, moves" \
    || bad "weaken: lazy ordinal, own" "exit $run_rc: $(cat "$T/run.err")"

"$MKB" set "$T/two" "$T/shared" lazy seg:2:0 "ord:$A" sym:_a_fn do sym:_a_fn2 do done
run "$T/shared" "$T/shared.out" "import flatten _a_fn $LIBA"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/shared.out" ] && grep -q "cannot flatten the lazy bind of _a_fn without also flattening _a_fn2: they share one library-ordinal opcode" "$T/run.err" \
    && ok "flatten shared lazy: an ordinal opcode that also serves _a_fn2 is refused, naming it, nothing written" \
    || bad "flatten shared lazy" "exit $run_rc: $(cat "$T/run.err")"

run "$T/flazy.out" "$T/fagain.out" "import flatten _a_fn $LIBA"
[ "$run_rc" -eq 1 ] && grep -q "import flatten _a_fn $LIBA matched nothing" "$T/run.err" \
    && ok "flatten twice: the second matches nothing, since no bind names liba any more" \
    || bad "flatten twice" "exit $run_rc: $(cat "$T/run.err")"

run "$T/lazy" "$T/fnolib.out" "import flatten _a_fn $LIBB"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/fnolib.out" ] && grep -q "import flatten _a_fn $LIBB matched nothing" "$T/run.err" \
    && ok "flatten LIB not loaded: matches nothing, refused by default, nothing written" \
    || bad "flatten LIB not loaded" "exit $run_rc: $(cat "$T/run.err")"

run "$T/flat" "$T/fflat.out" "import flatten _a_fn $LIBA"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/fflat.out" ] && grep -q "flat namespace" "$T/run.err" \
    && ok "flatten flat namespace: refused, nothing written" \
    || bad "flatten flat namespace" "exit $run_rc: $(cat "$T/run.err")"

run "$T/lazy" "$T/farity.out" "import flatten _a_fn"
[ "$run_rc" -eq 2 ] && grep -q "takes 2 arguments (got 1)" "$T/run.err" \
    && ok "flatten parse: one operand is a parse error (2)" \
    || bad "flatten parse: arity" "exit $run_rc: $(cat "$T/run.err")"

# ============================================================================
# fat: a slice that does not load LIB matches nothing there
# ============================================================================
cat >"$T/onlyb.c" <<'EOF'
int dup(void);
int main(void) { return dup(); }
EOF
"$CC" $FF -o "$T/onlyb" "$T/onlyb.c" "$LIBB"
"$BIN/makefat" "$T/fat" "$T/lazy" 0x1000007 3 12 "$T/onlyb" 0x1000007 8 12
fatrows() {
    "$DMR" imports "$1" 2>/dev/null | awk -F'\t' -v s="$2" -v st="$3" '
        NR==1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
        $c["symbol"] == s && $c["stream"] == st { printf "%s/%s/%s ", $c["arch"], $c["ordinal"], $c["weak"] }'
}
run "$T/fat" "$T/wfat.out" "import weaken _a_fn $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(fatrows "$T/wfat.out" _a_fn bind)" = "x86_64/1/1 " ] &&
    [ "$(fatrows "$T/wfat.out" _dup lazy)" = "$(fatrows "$T/fat" _dup lazy)" ] \
    && ok "fat: weaken applies to the slice that loads liba and leaves the other, exit 0" \
    || bad "fat: weaken" "exit $run_rc: $(cat "$T/run.err"); $("$DMR" imports "$T/wfat.out" 2>&1)"
run "$T/fat" "$T/ffat.out" "import flatten _a_fn $LIBA"
[ "$run_rc" -eq 0 ] && [ "$(fatrows "$T/ffat.out" _a_fn lazy)" = "x86_64/flat/0 " ] &&
    [ "$(fatrows "$T/ffat.out" _dup lazy)" = "$(fatrows "$T/fat" _dup lazy)" ] \
    && ok "fat: flatten applies to the slice that loads liba and leaves the other, exit 0" \
    || bad "fat: flatten" "exit $run_rc: $(cat "$T/run.err"); $("$DMR" imports "$T/ffat.out" 2>&1)"

reached_end=1
echo "import_weaken_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: import_weaken_test.sh'
