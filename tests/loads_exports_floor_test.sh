#!/bin/sh
# platform: host-agnostic -- verify-exports reads the committed table; the capture half runs only on 10.9.5 13F1911 x86_64 (elsewhere the verify half alone passes)
# tests/loads_exports_floor_test.sh -- reference/loads/exports.tsv.gz, every symbol the floor's
# images export, and scripts/loads-floor.sh capture-exports / verify-exports, which made and check it.
set -eu
BIN="${1:?usage: loads_exports_floor_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
[ -x "$DMR" ] || { echo "loads_exports_floor_test: $DMR not found" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
FLOOR="$ROOT/reference/loads/floor.tsv"
EXPORTS="$ROOT/reference/loads/exports.tsv.gz"
LF="$ROOT/scripts/loads-floor.sh"
tab=$(printf '\t')
# The table's SHA-256. A recapture changes the file (its date line), so update this only together
# with one; a hand edit of the table fails here.
PIN=e7e1512aacf6b08ce5190aa5dcef377db461568c03866b8aeaac073fb5f4066b
T=$(mktemp -d "${TMPDIR:-/tmp}/loads_exports_floor_test.XXXXXX")
T=$(cd "$T" && pwd -P)

fails=0
ok()   { echo "PASS $1"; }
bad()  { echo "FAIL $1: $2"; fails=$((fails + 1)); }
reached_end=0
passed=
trap 'rc=$?; rm -rf "$T"; if [ "$reached_end" -eq 0 ]; then
    echo "loads_exports_floor_test: FATAL -- aborted early (exit $rc); everything after the last PASS/FAIL line never ran" >&2
fi; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT

run() {
    run_out=$1; shift
    run_rc=0
    "$@" >"$run_out" 2>"$run_out.err" || run_rc=$?
}

[ -f "$EXPORTS" ] || bad "the table exists" "no $EXPORTS"

# ---- the committed table ----
run "$T/v" sh "$LF" verify-exports --tool "$DMR" --floor "$FLOOR" "$EXPORTS"
[ "$run_rc" -eq 0 ] && ok "verify-exports accepts the committed table" \
    || bad "verify-exports" "exit $run_rc: $(cat "$T/v.err")"

got=$(shasum -a 256 <"$EXPORTS" 2>/dev/null | cut -d' ' -f1)
[ "$got" = "$PIN" ] && ok "the table is the pinned one" || bad "pin" "sha256 is $got, not $PIN"

gunzip -c "$EXPORTS" >"$T/all.tsv" 2>"$T/gz.err" || bad "gunzip" "$(cat "$T/gz.err")"
[ "$(head -1 "$T/all.tsv")" = "$(printf 'drydock-exports\t1')" ] && ok "header line" \
    || bad "header line" "$(head -1 "$T/all.tsv" | od -c | head -2)"

awk -F'\t' 'FILENAME == ARGV[1] { if ($1 == "image") img[$2] = 1; next }
    $1 == "export" && !($2 in img) { print $2; n++ }
    END { exit n > 0 }' "$FLOOR" "$T/all.tsv" >"$T/stray" \
    && ok "every PATH is an image in floor.tsv" || bad "paths" "not in floor.tsv: $(head -3 "$T/stray")"

awk -F'\t' -v c="/usr/lib/system/libsystem_c.dylib" '
    $1 == "export" && $2 == c && $3 == "_printf" { p++ }
    $1 == "export" && $2 == c && $3 == "_clock_gettime" { g++ }
    END { exit !(p == 1 && g == 0) }' "$T/all.tsv" \
    && ok "libsystem_c exports _printf and not _clock_gettime" \
    || bad "libsystem_c" "_printf or _clock_gettime wrong"

# ---- verify-exports refuses each way a table can be wrong ----
# NAME WHY BODY-COMMAND: BODY writes the bad (gunzipped) table to stdout; WHY is part of the refusal.
refuses() {
    name=$1 why=$2; shift 2
    "$@" | gzip -9n >"$T/bad.gz"
    run "$T/r" sh "$LF" verify-exports --tool "$DMR" --floor "$FLOOR" "$T/bad.gz"
    [ "$run_rc" -eq 1 ] && grep -qF -- "$why" "$T/r.err" && ok "verify-exports refuses $name" \
        || bad "refuses $name" "exit $run_rc, stderr: $(head -3 "$T/r.err")"
}
SAFARI=/System/Library/PrivateFrameworks/Safari.framework/Versions/A/Safari
LIBC=/usr/lib/system/libsystem_c.dylib
first_img=$(awk -F'\t' '$1 == "image" { print $2; exit }' "$FLOOR")
noheader() { tail -n +2 "$T/all.tsv"; }
# an image row whose path is not the floor's next image
stray() { sed "s#^image${tab}${first_img}${tab}#image${tab}/usr/lib/not-in-floor.dylib${tab}#" "$T/all.tsv"; }
# a floor image with no image row (its export rows go too)
nomarker() { awk -F'\t' -v p="$first_img" '$2 != p' "$T/all.tsv"; }
# an image row with an empty count
emptymarker() { awk -F'\t' -v OFS='\t' -v p="$first_img" '$1 == "image" && $2 == p { $3 = "" } { print }' "$T/all.tsv"; }
# a count that is one too many
badcount() { awk -F'\t' -v OFS='\t' -v p="$first_img" '$1 == "image" && $2 == p { $3 = $3 + 1 } { print }' "$T/all.tsv"; }
# an image's rows moved away from its image row
split() { { cat "$T/all.tsv"; grep -F "export${tab}${LIBC}${tab}_printf${tab}" "$T/all.tsv"; }; }
dupe() { awk -F'\t' -v OFS='\t' -v p="$LIBC" '{ print } $1 == "export" && $2 == p && $3 == "_printf" { print; n++ } $1 == "image" && $2 == p { c = 1 }' "$T/all.tsv" |
         awk -F'\t' -v OFS='\t' -v p="$LIBC" '$1 == "image" && $2 == p { $3 = $3 + 1 } { print }'; }
unsorted() { awk -F'\t' -v p="$LIBC" '$1 == "export" && $2 == p && !done { if (held == "") { held = $0; next } print; print held; done = 1; next } { print }' "$T/all.tsv"; }
noprintf() { awk -F'\t' -v OFS='\t' -v p="$LIBC" '$1 == "export" && $2 == p && $3 == "_printf" { next } $1 == "image" && $2 == p { $3 = $3 - 1 } { print }' "$T/all.tsv"; }
hasclock() { awk -F'\t' -v OFS='\t' -v p="$LIBC" '{ print } $1 == "export" && $2 == p && $3 == "_clock_fake" { }' "$T/all.tsv" |
             awk -F'\t' -v OFS='\t' -v p="$LIBC" '$1 == "image" && $2 == p { $3 = $3 + 1; print; print "export", p, "_clock_gettime", "regular", "0"; next } { print }'; }
nothin() { awk -F'\t' -v OFS='\t' -v p="$SAFARI" '$1 == "export" && $2 == p && $3 == "_SafariMain" { next } $1 == "image" && $2 == p { $3 = $3 - 1 } { print }' "$T/all.tsv"; }
shortrow() { awk -F'\t' -v OFS='\t' -v p="$LIBC" '$1 == "image" && $2 == p { $3 = $3 + 1; print; print "export", p, "_x", "regular"; next } { print }' "$T/all.tsv"; }
emptyfield() { awk -F'\t' -v OFS='\t' -v p="$LIBC" '$1 == "image" && $2 == p { $3 = $3 + 1; print; print "export", p, "", "regular", "0"; next } { print }' "$T/all.tsv"; }
refuses "a table with no header" "first line is not" noheader
refuses "an image row for a path that is not the floor's next image" "is not the floor's image" stray
refuses "a floor image with no image row" "is not the floor's image" nomarker
refuses "an image row with an empty count" "is not PATH COUNT" emptymarker
refuses "a count its rows do not match" "its image row says" badcount
refuses "a duplicate row" "a row twice" dupe
refuses "rows out of order" "out of order" unsorted
refuses "export rows that do not follow their image row" "does not follow its image row" split
refuses "a libsystem_c without _printf" "does not export _printf" noprintf
refuses "a libsystem_c with _clock_gettime" "which 10.9 lacks" hasclock
refuses "a thin image without its exports" "does not export _SafariMain" nothin
refuses "a short row" "not an export row of five fields" shortrow
refuses "an empty field" "an empty field" emptyfield
printf 'not gzip\n' >"$T/plain"
run "$T/r" sh "$LF" verify-exports --tool "$DMR" --floor "$FLOOR" "$T/plain"
[ "$run_rc" -eq 1 ] && ok "verify-exports refuses a file that is not gzip" || bad "not gzip" "exit $run_rc"
# a second gzip member after a good one: gunzip reads both, verify-exports must not
{ cat "$EXPORTS"; printf '# more\n' | gzip -9n; } >"$T/two.gz"
run "$T/r" sh "$LF" verify-exports --tool "$DMR" --floor "$FLOOR" "$T/two.gz"
[ "$run_rc" -eq 1 ] && grep -qF 'not one gzip member' "$T/r.err" && ok "verify-exports refuses two gzip members" \
    || bad "two members" "exit $run_rc: $(head -2 "$T/r.err")"

# the markers: one per floor image, so an image that exports nothing is a row of count 0, not a gap
awk -F'\t' '$1 == "image" { n++ } END { exit n < 1 }' "$FLOOR" && [ "$(grep -c "^image${tab}" "$T/all.tsv")" -eq "$(grep -c "^image${tab}" "$FLOOR")" ] \
    && ok "one image row per floor image" || bad "image rows" "the counts differ"
awk -F'\t' '$1 == "image" && $3 == 0 { z++ } END { exit z < 1 }' "$T/all.tsv" && ok "an image that exports nothing has an image row of count 0" \
    || bad "count 0" "no image row of count 0"
awk -F'\t' -v p="$SAFARI" '$1 == "export" && $2 == p && $3 == "_SafariMain"' "$T/all.tsv" | grep -q . \
    && ok "a thin image's exports are in the table" || bad "thin image" "no _SafariMain row"

# ============================================================================
# the capture (10.9.5 13F1911 x86_64 only)
# ============================================================================
# platform: guarded macOS-only call -- sw_vers runs only when uname -s says Darwin
floor_host="$(uname -s) $(uname -m) $([ "$(uname -s)" != Darwin ] || echo "$(sw_vers -productVersion) $(sw_vers -buildVersion)")"
if [ "$floor_host" != "Darwin x86_64 10.9.5 13F1911" ]; then
    reached_end=1
    [ "$fails" -eq 0 ] || exit 1
    echo "SKIP loads_exports_floor_test capture half: needs 10.9.5 13F1911 x86_64"
    passed=1
    echo 'PASS: loads_exports_floor_test.sh (verify half)'
    exit 0
fi

# Four images (libsystem_c, and Safari, a thin one) recaptured: their rows are the committed table's rows.
ONLY="/usr/lib/system/libsystem_c.dylib /usr/lib/libc++abi.dylib /usr/lib/libSystem.B.dylib /System/Library/PrivateFrameworks/Safari.framework/Versions/A/Safari"
LOADS_FLOOR_ONLY=$ONLY run "$T/c1" sh "$LF" capture-exports --output "$T/c1.gz" --tool "$DMR" --floor "$FLOOR"
if [ "$run_rc" -eq 0 ] && gunzip -c "$T/c1.gz" >"$T/c1.tsv"; then
    ok "capture-exports captures four images"
    for p in $ONLY; do
        awk -F'\t' -v p="$p" '$2 == p' "$T/all.tsv" >"$T/want"
        awk -F'\t' -v p="$p" '$2 == p' "$T/c1.tsv" >"$T/have"
        [ -s "$T/want" ] && cmp -s "$T/want" "$T/have" && ok "capture-exports gives $p the committed rows" \
            || bad "rows of $p" "differ from the committed table (or none)"
    done
    [ "$(grep -c "^export${tab}" "$T/c1.tsv")" -eq "$(awk -F'\t' -v a="$ONLY" 'BEGIN { n = split(a, x, " "); for (i = 1; i <= n; i++) w[x[i]] = 1 } $1 == "export" && ($2 in w) { k++ } END { print k + 0 }' "$T/all.tsv")" ] \
        && ok "capture-exports captures only the named images" || bad "only" "row count differs"
    # Provenance: floor.tsv's own # lines, then the exports capture's.
    grep '^#' "$FLOOR" >"$T/fp"
    grep '^# ' "$T/c1.tsv" | grep -F -x -f "$T/fp" | cmp -s - "$T/fp" \
        && ok "the provenance repeats floor.tsv's" || bad "provenance" "floor.tsv's # lines are not all there"
    grep -q '^# exports captured: [0-9-]*$' "$T/c1.tsv" && ok "the exports capture date is recorded" || bad "date line" "none"
else
    bad "capture-exports" "exit $run_rc: $(head -5 "$T/c1.err")"
fi
# Same inputs twice: the same bytes.
LOADS_FLOOR_ONLY=$ONLY run "$T/c2" sh "$LF" capture-exports --output "$T/c2.gz" --tool "$DMR" --floor "$FLOOR"
[ "$run_rc" -eq 0 ] && cmp -s "$T/c1.gz" "$T/c2.gz" && ok "capture-exports is deterministic" \
    || bad "determinism" "exit $run_rc, or the bytes differ"
# The host must be the floor's: a floor whose libc++abi has another install name, or an image this host lacks, is refused.
awk -F'\t' -v OFS='\t' '$1 == "image" && $2 == "/usr/lib/libc++abi.dylib" { $3 = "/usr/lib/libc++abi-other.dylib" } { print }' "$FLOOR" >"$T/floor.id"
LOADS_FLOOR_ONLY=/usr/lib/libc++abi.dylib run "$T/h1" sh "$LF" capture-exports --output "$T/h1.gz" --tool "$DMR" --floor "$T/floor.id"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/h1.gz" ] && grep -qF "differs from the floor" "$T/h1.err" && grep -qF libc++abi "$T/h1.err" \
    && ok "capture-exports refuses a host whose image has another install name" || bad "host check, id" "exit $run_rc: $(head -3 "$T/h1.err")"
{ cat "$FLOOR"; printf 'image\t/usr/lib/not-on-this-host.dylib\t/usr/lib/not-on-this-host.dylib\tno\n'; } >"$T/floor.gone"
LOADS_FLOOR_ONLY=/usr/lib/not-on-this-host.dylib run "$T/h2" sh "$LF" capture-exports --output "$T/h2.gz" --tool "$DMR" --floor "$T/floor.gone"
[ "$run_rc" -eq 1 ] && [ ! -e "$T/h2.gz" ] && grep -qF "not-on-this-host" "$T/h2.err" \
    && ok "capture-exports refuses an image this host lacks" || bad "host check, absent" "exit $run_rc: $(head -3 "$T/h2.err")"
run "$T/c3" sh "$LF" capture-exports --output "$T/c1.gz" --tool "$DMR" --floor "$FLOOR"
[ "$run_rc" -eq 1 ] && ok "capture-exports refuses an existing destination" || bad "existing destination" "exit $run_rc"
run "$T/c4" sh "$LF" capture-exports --tool "$DMR"
[ "$run_rc" -eq 2 ] && ok "capture-exports without --output is a usage error" || bad "usage" "exit $run_rc"

reached_end=1
echo "loads_exports_floor_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: loads_exports_floor_test.sh'
