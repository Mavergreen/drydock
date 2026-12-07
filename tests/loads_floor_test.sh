#!/bin/sh
# platform: host-agnostic -- verify reads the committed table; the capture half runs only on 10.9.5 13F1911 x86_64 (elsewhere the verify half alone passes)
# tests/loads_floor_test.sh -- reference/loads/floor.tsv, the floor table
# `loads` reads, and scripts/loads-floor.sh, which captured it.
set -eu
BIN="${1:?usage: loads_floor_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
[ -x "$DMR" ] || { echo "loads_floor_test: $DMR not found" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
FLOOR="$ROOT/reference/loads/floor.tsv"
LF="$ROOT/scripts/loads-floor.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/loads_floor_test.XXXXXX")
T=$(cd "$T" && pwd -P)

fails=0
ok()   { echo "PASS $1"; }
bad()  { echo "FAIL $1: $2"; fails=$((fails + 1)); }
reached_end=0
passed=
trap 'rc=$?; rm -rf "$T"; if [ "$reached_end" -eq 0 ]; then
    echo "loads_floor_test: FATAL -- aborted early (exit $rc); everything after the last PASS/FAIL line never ran" >&2
fi; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT

# run OUT CMD... -- stdout to OUT, stderr to OUT.err; sets run_rc.
run() {
    run_out=$1; shift
    run_rc=0
    "$@" >"$run_out" 2>"$run_out.err" || run_rc=$?
}

# ============================================================================
# the committed table (any host)
# ============================================================================
run "$T/verify" sh "$LF" verify --tool "$DMR" "$FLOOR"
[ "$run_rc" -eq 0 ] && ok "verify: the committed table" || bad "verify" "exit $run_rc: $(cat "$T/verify.err")"
n=$(awk -F'\t' '$1 == "image"' "$FLOOR" | wc -l | tr -d ' ')
[ "$n" -gt 800 ] && ok "the table has $n images" || bad "image count" "$n image rows, not more than 800 (stock 10.9.5 on the mavericks-vm guest has 834)"
awk -F'\t' '$1 == "os"' "$FLOOR" | grep -qx "$(printf 'os\t10.9.5\t13F1911\tx86_64')" \
    && ok "the table is 10.9.5 13F1911 x86_64's" || bad "os row" "$(grep '^os' "$FLOOR" || :)"
grep -q '^# every image verified: codesign anchor apple$' "$FLOOR" \
    && ok "the table records its signature check" || bad "provenance" "no '# every image verified' line"

# verify must be able to fail: each fact the checker depends on, broken in turn.
awk -F'\t' -v OFS='\t' '$1 == "image" && $2 == "/usr/lib/libc++abi.dylib" { $4 = "no" } { print }' "$FLOOR" >"$T/no-abi.tsv"
run "$T/v1" sh "$LF" verify --tool "$DMR" "$T/no-abi.tsv"
[ "$run_rc" -ne 0 ] && ok "verify refuses libc++abi without machinery" || bad "verify (abi machinery)" "exit 0"
awk -F'\t' -v OFS='\t' '$1 == "image" && $2 == "/usr/lib/libc++.1.dylib" { $4 = "yes" } { print }' "$FLOOR" >"$T/cxx-mach.tsv"
run "$T/v2" sh "$LF" verify --tool "$DMR" "$T/cxx-mach.tsv"
[ "$run_rc" -ne 0 ] && ok "verify refuses libc++ with machinery" || bad "verify (libc++ machinery)" "exit 0"
awk -F'\t' '!($1 == "dep" && $2 == "/usr/lib/libc++.1.dylib" && $4 == "/usr/lib/libc++abi.dylib")' "$FLOOR" >"$T/no-edge.tsv"
run "$T/v3" sh "$LF" verify --tool "$DMR" "$T/no-edge.tsv"
[ "$run_rc" -ne 0 ] && ok "verify refuses libc++ without its libc++abi load" || bad "verify (edge)" "exit 0"
awk -F'\t' -v OFS='\t' '$1 == "dep" && $2 == "/usr/lib/libc++.1.dylib" && $4 == "/usr/lib/libc++abi.dylib" { $3 = "reexport" } { print }' "$FLOOR" >"$T/reexport-edge.tsv"
run "$T/v5" sh "$LF" verify --tool "$DMR" "$T/reexport-edge.tsv"
[ "$run_rc" -ne 0 ] && ok "verify refuses a libc++abi edge that is not LC_LOAD_DYLIB, as 10.9.5's is" || bad "verify (edge kind)" "exit 0"
{ cat "$FLOOR"; printf 'bogus\trow\n'; } >"$T/bad-row.tsv"
run "$T/v4" sh "$LF" verify --tool "$DMR" "$T/bad-row.tsv"
[ "$run_rc" -ne 0 ] && ok "verify refuses a table loads cannot parse" || bad "verify (parse)" "exit 0"

# An override without its reason is refused before anything is read.
run "$T/c1" sh "$LF" capture --output "$T/never.tsv" --tool "$DMR" \
    --override /System/Library/Frameworks/Security.framework/Versions/A/Security="$T/whatever"
[ "$run_rc" -eq 2 ] && grep -q -- '--override-reason' "$T/c1.err" && [ ! -e "$T/never.tsv" ] \
    && ok "capture refuses an override without --override-reason" \
    || bad "override without reason" "exit $run_rc: $(cat "$T/c1.err")"
run "$T/c2" sh "$LF" capture --output "$T/never.tsv" --tool "$DMR" --override-reason because
[ "$run_rc" -eq 2 ] && [ ! -e "$T/never.tsv" ] \
    && ok "capture refuses --override-reason without an override" \
    || bad "reason without override" "exit $run_rc: $(cat "$T/c2.err")"
run "$T/c6" sh "$LF" capture --output "$T/never.tsv" --tool "$DMR" --exclude /usr/lib/libpmenergy.dylib
[ "$run_rc" -eq 2 ] && grep -q -- '--exclude-reason' "$T/c6.err" && [ ! -e "$T/never.tsv" ] \
    && ok "capture refuses an --exclude without --exclude-reason" \
    || bad "exclude without reason" "exit $run_rc: $(cat "$T/c6.err")"
run "$T/c7" sh "$LF" capture --output "$T/never.tsv" --tool "$DMR" --exclude /usr/lib/a.dylib --exclude /usr/lib/b.dylib --exclude-reason why
[ "$run_rc" -eq 2 ] && [ ! -e "$T/never.tsv" ] \
    && ok "capture refuses an --exclude whose reason another took" \
    || bad "exclude reason pairing" "exit $run_rc: $(cat "$T/c7.err")"

# ============================================================================
# the capture (10.9.5 13F1911 x86_64 only)
# ============================================================================
# platform: guarded macOS-only call -- sw_vers runs only when uname -s says Darwin
floor_host="$(uname -s) $(uname -m) $([ "$(uname -s)" != Darwin ] || echo "$(sw_vers -productVersion) $(sw_vers -buildVersion)")"
if [ "$floor_host" != "Darwin x86_64 10.9.5 13F1911" ]; then
    reached_end=1
    [ "$fails" -eq 0 ] || exit 1
    echo "SKIP loads_floor_test capture half: needs 10.9.5 13F1911 x86_64"
    passed=1
    echo 'PASS: loads_floor_test.sh (verify half)'
    exit 0
fi

ONLY="/usr/lib/libc++.1.dylib /usr/lib/libc++abi.dylib /usr/lib/libobjc.A.dylib"
LOADS_FLOOR_ONLY=$ONLY run "$T/c3" sh "$LF" capture --output "$T/floor.tsv" --tool "$DMR"
[ "$run_rc" -eq 0 ] && ok "capture: three images" || bad "capture" "exit $run_rc: $(cat "$T/c3.err")"
# rows OUT TABLE -- TABLE's rows for the three images: theirs and the aliases to them, in table order.
rows() {
    awk -F'\t' -v only="$ONLY" 'BEGIN { n = split(only, a, " "); for (i = 1; i <= n; i++) want[a[i]] = 1 }
        $1 == "os" || ($1 ~ /^(image|dep|rpath)$/ && ($2 in want)) || ($1 == "alias" && ($3 in want))' "$2" >"$1"
}
rows "$T/want" "$FLOOR"
rows "$T/got" "$T/floor.tsv" 2>/dev/null || : >"$T/got"
if [ -s "$T/want" ] && cmp -s "$T/want" "$T/got"; then
    ok "the capture's rows equal the committed table's, in order"
else
    bad "capture rows" "$(diff "$T/want" "$T/got" || :)"
fi
grep -q '^#' "$T/floor.tsv" 2>/dev/null && [ "$(head -1 "$T/floor.tsv")" = "$(printf 'drydock-floor\t1')" ] \
    && ok "the capture starts with drydock-floor 1 and records its provenance" \
    || bad "capture header" "$(head -5 "$T/floor.tsv" 2>&1)"

# The signature check: a copy of an Apple dylib passes, and the same copy with one code byte changed is refused.
mkdir "$T/fake"
cp /usr/lib/libc++abi.dylib "$T/fake/libc++abi.dylib"
LOADS_FLOOR_ONLY="$T/fake/libc++abi.dylib" run "$T/c4" sh "$LF" capture --output "$T/copy.tsv" --tool "$DMR"
[ "$run_rc" -eq 0 ] && grep -q "^image	$T/fake/libc++abi.dylib	" "$T/copy.tsv" \
    && ok "capture accepts an unmodified Apple-signed copy" || bad "signed copy" "exit $run_rc: $(cat "$T/c4.err")"
mkdir "$T/drop"
cp /usr/lib/libc++.1.dylib "$T/drop/libc++.1.dylib"
LOADS_FLOOR_ONLY="$T/fake/libc++abi.dylib $T/drop/libc++.1.dylib" run "$T/c8" sh "$LF" capture --output "$T/excl.tsv" \
    --tool "$DMR" --exclude "$T/drop/" --exclude-reason "a test's reason"
[ "$run_rc" -eq 0 ] && grep -q "^image	$T/fake/libc++abi.dylib	" "$T/excl.tsv" && ! grep -v "^#" "$T/excl.tsv" | grep -q "$T/drop" \
    && grep -qxF "# exclude: $T/drop/: a test's reason" "$T/excl.tsv" && grep -q '^# interim: ' "$T/excl.tsv" \
    && ok "an excluded image gets no rows; the exclusion and the interim mark are recorded" \
    || bad "exclude" "exit $run_rc: $(cat "$T/c8.err" "$T/excl.tsv" 2>&1)"
LOADS_FLOOR_ONLY="$T/fake/libc++abi.dylib" run "$T/c9" sh "$LF" capture --output "$T/excl2.tsv" \
    --tool "$DMR" --exclude "$T/nothing/" --exclude-reason stale
[ "$run_rc" -ne 0 ] && grep -qF "$T/nothing/" "$T/c9.err" && [ ! -e "$T/excl2.tsv" ] \
    && ok "capture refuses an --exclude that covers nothing" || bad "stale exclude" "exit $run_rc: $(cat "$T/c9.err")"
off=$(od -A n -t u1 -j 16 -N 4 "$T/fake/libc++abi.dylib" | awk '{ for (i = 1; i <= NF; i++) v = v * 256 + $i } END { print v }')
at=$((off + 8192))
b=$(od -A n -t u1 -j "$at" -N 1 "$T/fake/libc++abi.dylib" | tr -d ' ')
printf "$(printf '\\%03o' $(((b + 1) % 256)))" | dd of="$T/fake/libc++abi.dylib" bs=1 seek="$at" conv=notrunc 2>/dev/null
cmp -s /usr/lib/libc++abi.dylib "$T/fake/libc++abi.dylib" && bad "corrupt fixture" "the copy did not change"
LOADS_FLOOR_ONLY="$T/fake/libc++abi.dylib" run "$T/c5" sh "$LF" capture --output "$T/corrupt.tsv" --tool "$DMR"
[ "$run_rc" -ne 0 ] && grep -qF "$T/fake/libc++abi.dylib" "$T/c5.err" && [ ! -e "$T/corrupt.tsv" ] \
    && ok "capture refuses an image that fails the signature check, by name" \
    || bad "unsigned image" "exit $run_rc: $(cat "$T/c5.err")"

reached_end=1
echo "loads_floor_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: loads_floor_test.sh'
