#!/bin/sh
# platform: host-agnostic -- kexts from tests/mkkext.c, a CMake-built host helper
# tests/vnodeop_wrap_cli_test.sh -- `vnodeop wrap OP SYMBOL` through the CLI.
#
#   sh tests/vnodeop_wrap_cli_test.sh <bindir>
set -u

BIN="${1:?usage: vnodeop_wrap_cli_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
for t in "$DMR" "$BIN/mkkext" "$BIN/fatcheck"; do
    [ -x "$t" ] || { echo "vnodeop_wrap_cli_test: $t not found or not executable" >&2; exit 1; }
done

T=$(mktemp -d "${TMPDIR:-/tmp}/vnodeop_wrap_cli_test.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM

fail=0
ok()  { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fail=$((fail + 1)); }

# run IN OUT LINE... -- the script on stdin; rc in run_rc, stderr in $T/run.err.
run() {
    run_in=$1 run_out=$2; shift 2
    rm -f "$run_out"
    run_rc=0
    printf '%s\n' "$@" | "$DMR" "$run_in" "$run_out" >"$T/run.out" 2>"$T/run.err" || run_rc=$?
}
said() { grep -qF -- "$1" "$T/run.err"; }
refused() { [ "$run_rc" -eq "${1:-1}" ] && [ ! -e "$run_out" ]; }
why() { echo "rc $run_rc, output $( [ -e "$run_out" ] && echo written || echo absent): $(cat "$T/run.err")"; }
verifies() { "$DMR" verify "$1" >"$T/verify.out" 2>&1 && grep -q ': OK$' "$T/verify.out"; }

for c in ok pad pad-fat; do
    "$BIN/mkkext" "$c" "$T/$c" || { echo "vnodeop_wrap_cli_test: mkkext $c failed" >&2; exit 1; }
done
OP=_vnop_renamex_desc OP2=_vnop_rename_desc
# mkkext: base 0x7000, __text at 0x7400; two tables, so each OP has two entries sharing one original.
REPORT="      vnodeop wrap $OP -> _w: 2 entries; 1 stub at 0x73f0; added undefined symbol #8"
REPORT2="      vnodeop wrap $OP2 -> _w: 2 entries; 1 stub at 0x73e0; reused undefined symbol #8"

# ---- pad: one wrap -------------------------------------------------------------
before=$(cksum <"$T/pad")
run "$T/pad" "$T/pad.out" "vnodeop wrap $OP _w"
[ "$run_rc" -eq 0 ] && [ -f "$T/pad.out" ] && said "$REPORT" && ok "pad: exits 0 with the report line" || bad "pad" "$(why)"
[ "$(cksum <"$T/pad")" = "$before" ] && ok "pad: the input is untouched" || bad "pad" "the input changed"
[ -f "$T/pad.out" ] && [ "$(wc -c <"$T/pad.out")" -gt "$(wc -c <"$T/pad")" ] && ok "pad: OUT grew" || bad "pad" "OUT did not grow"
verifies "$T/pad.out" && ok "pad: verify passes" || bad "pad verify" "$(cat "$T/verify.out")"
said "vnodeop wrap checks each result against its input; nothing else is re-checked" && ! said "none of that is re-checked" \
    && ok "pad: says wrap checked its own result" || bad "pad check line" "$(why)"

# ---- two OPs in one script; the second reuses SYMBOL and extends the section ------
run "$T/pad" "$T/two.out" "vnodeop wrap $OP _w" "vnodeop wrap $OP2 _w"
[ "$run_rc" -eq 0 ] && said "$REPORT" && said "$REPORT2" && ok "two_ops: both report lines" || bad "two_ops" "$(why)"
verifies "$T/two.out" && ok "two_ops: verify passes" || bad "two_ops verify" "$(cat "$T/verify.out")"

# ---- a second pass chains: another SYMBOL wraps the wrapped entries ---------------
run "$T/pad.out" "$T/chain.out" "vnodeop wrap $OP _w2"
[ "$run_rc" -eq 0 ] && said "      vnodeop wrap $OP -> _w2: 2 entries; 1 stub at 0x73e0; added undefined symbol #9" \
    && ok "chain: exits 0 with the report line" || bad "chain" "$(why)"
verifies "$T/chain.out" && ok "chain: verify passes" || bad "chain verify" "$(cat "$T/verify.out")"

# ---- one script wraps one OP twice, with two SYMBOLs: the second chains ------------
run "$T/pad" "$T/twice.out" "vnodeop wrap $OP _w" "vnodeop wrap $OP _w2"
[ "$run_rc" -eq 0 ] && said "$REPORT" && said "      vnodeop wrap $OP -> _w2: 2 entries; 1 stub at 0x73e0; added undefined symbol #9" \
    && cmp -s "$T/twice.out" "$T/chain.out" && ok "twice: the same bytes as two runs" || bad "twice" "$(why)"

# ---- refusals name OP and SYMBOL ---------------------------------------------------
run "$T/pad.out" "$T/x" "vnodeop wrap $OP _w"
refused && said "drydock-macho-rewrite edit: $T/pad.out: vnodeop wrap $OP _w: an $OP entry already reaches _w through a __drydock_wrap stub" \
    && ok "same_symbol: refused, naming both" || bad "same_symbol" "$(why)"
run "$T/ok" "$T/x" "vnodeop wrap $OP _w"
refused && said "vnodeop wrap $OP _w: the header pad before __TEXT's first section cannot hold" \
    && ok "no_room: refused" || bad "no_room" "$(why)"

# ---- unmatched, and allow-unmatched as for replace ---------------------------------
run "$T/pad" "$T/x" "vnodeop wrap _vnop_getattr_desc _w"
refused && said "vnodeop wrap _vnop_getattr_desc _w matched nothing (no symbol is named _vnop_getattr_desc" \
    && ok "unmatched: refused, matched nothing" || bad "unmatched" "$(why)"
run "$T/pad" "$T/x" allow-unmatched "vnodeop wrap _vnop_getattr_desc _w"
[ "$run_rc" -eq 0 ] && said "matched nothing" && cmp -s "$T/pad" "$T/x" \
    && ok "unmatched: allow-unmatched writes its input's bytes" || bad "unmatched allow-unmatched" "$(why)"

# ---- fat: the x86_64 slice grows, the other is kept --------------------------------
run "$T/pad-fat" "$T/fat.out" 'arch x86_64' "vnodeop wrap $OP _w"
if [ "$run_rc" -eq 0 ] && [ -f "$T/fat.out" ]; then
    for f in pad-fat fat.out; do
        "$BIN/fatcheck" dump "$T/$f" 0 "$T/$f.0" && "$BIN/fatcheck" dump "$T/$f" 1 "$T/$f.1" || bad "fatcheck" "$f"
    done
    cmp -s "$T/pad.out" "$T/fat.out.0" && ok "fat: the x86_64 slice is the thin run's output" || bad "fat" "x86_64 slice"
    cmp -s "$T/pad-fat.1" "$T/fat.out.1" && ok "fat: the arm64e slice is unchanged" || bad "fat" "the arm64e slice changed"
else
    bad "fat" "$(why)"
fi

[ "$fail" -eq 0 ] || { echo "vnodeop_wrap_cli_test: $fail failure(s)"; exit 1; }
echo "vnodeop_wrap_cli_test: all passed"
passed=1
echo 'PASS: vnodeop_wrap_cli_test.sh'
