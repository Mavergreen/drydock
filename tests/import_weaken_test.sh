#!/bin/sh
# platform: macOS-only -- Mach-O fixtures built with the host's clang and ld64
# tests/import_weaken_test.sh -- the `import weaken SYMBOL LIB` statement.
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
grep -q "weakened 1 bind of _a_data (bind 1, lazy 0 copied)" "$T/run.err" \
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
[ "$(rows "$T/lazy.out" _a_fn "$LIBA" lazy)" = "0 " ] \
    && ok "lazy-only: ... and keeps its lazy row" \
    || bad "lazy-only: lazy row" "$("$DMR" imports "$T/lazy.out" 2>&1)"
[ "$("$MKB" dump "$T/lazy.out" lazy)" = "$("$MKB" dump "$T/lazy" lazy)" ] \
    && ok "lazy-only: ... the lazy stream is byte for byte what it was" \
    || bad "lazy-only: lazy stream" "changed"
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
[ "$("$MKB" dump "$T/gal.out" lazy)" = "$("$MKB" dump "$T/gal" lazy)" ] \
    && ok "got-and-lazy: ... and the lazy stream is unchanged" \
    || bad "got-and-lazy: lazy" "changed"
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

run "$T/lazy" "$T/nolib.out" "import weaken _a_fn $LIBB"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/nolib.out" ] && grep -q "is not a library this image loads" "$T/run.err" \
    && ok "LIB not loaded: refused, nothing written" \
    || bad "LIB not loaded" "exit $run_rc: $(cat "$T/run.err")"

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

reached_end=1
echo "import_weaken_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: import_weaken_test.sh'
