#!/bin/sh
# platform: macOS-only -- reads JavaFX natives kept on one maintainer's Mac; skips (77) where they are absent
# tests/jfx_natives_test.sh -- jdk-25's drydock scripts over upstream JavaFX
# 25.0.5.1's Mac natives, which are not committed here. DRYDOCK_JFX_EVIDENCE
# names jdk-25's evidence directory: natives/ holds the originals, scripts/
# the scripts, stand-in/ the dylib they redirect to. Each script, and a
# variant that appends the stand-in rather than replacing Network with it (so
# that it lands past ordinal 15), must run, and its output must pass:
#   - drydock's own `verify`;
#   - mkbindstream's stub-helper check;
#   - llvm-objdump's bind, lazy-bind and weak-bind dumps, or, where its one
#     objection is the index of a second adjacent segment of the same name
#     (tests/same_name_segments_test.sh), those dumps of a copy with that
#     segment renamed;
#   - every import weakened is weak in every row, and every import
#     redirected names its old library in none.
set -u
BIN="${1:?usage: jfx_natives_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
E=${DRYDOCK_JFX_EVIDENCE:-}
[ -n "$E" ] && [ -d "$E/natives" ] && [ -d "$E/scripts" ] && [ -f "$E/stand-in/libbb-standin.dylib" ] || {
    echo "SKIP: jfx_natives_test: set DRYDOCK_JFX_EVIDENCE to jdk-25's JavaFX evidence directory"; exit 77; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$ROOT/tests/lib/toolchain.sh"
OBJDUMP=$(dirname "$NM")/llvm-objdump

T=$(mktemp -d "${TMPDIR:-/tmp}/jfx_natives_test.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM
fails=0
ok()  { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }

"$HOST_CC" -O2 -o "$T/mkbindstream" "$HERE/mkbindstream.c" || exit 1
MKB="$T/mkbindstream"
STANDIN="$E/stand-in/libbb-standin.dylib"

# dumps FILE -- llvm-objdump reads its bind streams; stderr in $T/od.err.
dumps() { "$OBJDUMP" --macho --bind --lazy-bind --weak-bind "$1" >/dev/null 2>"$T/od.err" && [ ! -s "$T/od.err" ]; }
# second_same FILE -- the index of the first segment named as the one before it.
second_same() { "$DMR" info "$1" | awk '$1 ~ /^segname=/ { sub("segname=", "", $1); if ($1 == prev) { print n; exit } prev = $1; n++ }'; }
# rows FILE SYMBOL -- "weak install_name" for each of its imports.
rows() { "$DMR" imports "$1" | awk -F'\t' -v s="$2" 'NR==1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
    $c["symbol"] == s { print $c["weak"], $c["install_name"] }'; }

# check NAME ORIGINAL SCRIPT
check() {
    name=$1 orig=$2 script=$3 out="$T/$1.out"
    if ! "$DMR" "$orig" "$out" <"$script" >"$T/run.out" 2>"$T/run.err"; then
        bad "$name: runs" "$(tail -3 "$T/run.err")"; return
    fi
    ok "$name: the script runs"
    "$DMR" verify "$out" >"$T/verify.out" 2>&1 && ok "$name: drydock verify passes" \
        || bad "$name: verify" "$(tail -3 "$T/verify.out")"
    "$MKB" stubs "$out" >"$T/stubs.out" 2>&1 && ok "$name: every stub-helper entry names its lazy program" \
        || bad "$name: stubs" "$(grep -v '^[0-9]* [^ ]* [0-9]*$' "$T/stubs.out" | head -3)"
    if dumps "$out"; then
        ok "$name: llvm-objdump reads every bind stream"
    else
        i=$(second_same "$out")
        if grep -q "bad segIndex (too large)" "$T/od.err" && [ -n "$i" ] &&
           "$MKB" renameseg "$out" "$T/$name.ren" "$i" __DATB && dumps "$T/$name.ren"; then
            ok "$name: llvm-objdump reads every bind stream once segment $i is not named as the one before it"
        else
            bad "$name: llvm-objdump" "$(cat "$T/od.err")"
        fi
    fi
    while read -r verb what sym a b; do
        [ "$verb" = import ] || continue
        case $what in
            weaken)   [ -n "$(rows "$out" "$sym")" ] && ! rows "$out" "$sym" | grep -q '^0 ' \
                          || bad "$name: weaken $sym" "$(rows "$out" "$sym")" ;;
            redirect) [ -n "$(rows "$out" "$sym")" ] && ! rows "$out" "$sym" | grep -q " $a\$" \
                          || bad "$name: redirect $sym" "$(rows "$out" "$sym")" ;;
        esac
    done <"$script"
    ok "$name: every import it weakened or redirected reads so"
}

for lib in libglass libjavafx_font libprism_mtl; do
    sed "s#[^ ]*/stand-in/libbb-standin.dylib#$STANDIN#g" "$E/scripts/$lib.dd" >"$T/$lib.dd"
    check "$lib" "$E/natives/$lib.dylib" "$T/$lib.dd"
done
for lib in libglass libjavafx_font; do
    sed "s#^dylib replace /System/Library/Frameworks/Network.framework/Versions/A/Network #dylib append #" \
        "$T/$lib.dd" >"$T/$lib-append.dd"
    check "$lib-append" "$E/natives/$lib.dylib" "$T/$lib-append.dd"
    # libglass's stand-in lands at ordinal 17, past 15; libjavafx_font's at 15.
    [ "$lib" = libglass ] || continue
    cat "$T/run.out" "$T/run.err" | grep -q "lazy-bind stream .*stub-helper entr" \
        && ok "$lib-append: ... a lazy program moved past an opcode for an ordinal above 15" \
        || bad "$lib-append: ordinal above 15" "no lazy program moved"
done

echo "jfx_natives_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: jfx_natives_test.sh'
