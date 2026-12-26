#!/bin/sh
# platform: macOS-only -- codesign on an Apple Silicon Mac
# tests/apple_silicon_signing_test.sh -- what an Apple Silicon Mac does with
# Drydock's edited outputs, where the kernel enforces code signing for every
# process: the rows behind the per-arch re-signing rule in
# drydock-macho-rewrite(1) and docs/apple-silicon-signing.md.
#
#   sh tests/apple_silicon_signing_test.sh <bindir>   a build dir, or an installed bin/
#
# DRYDOCK_KEEP_SIGNED, a path that does not exist yet, keeps the files signed by
# drydock-codesign (*.ours) and by codesign (*.theirs) there, pass or fail.
#
# A dylib, a program linked against it and a program alone are built here for
# arm64 with a 16 KB header pad, and each case edits a fresh copy with
# `dylib append /usr/lib/libz.1.dylib`:
#
# - arm64: left with its stale signature, the edit is SIGKILLed (137); with
#   the signature removed by `load-command delete codesig`, it is refused,
#   by SIGKILL or by dyld's abort (134); re-signed by `codesign -s - -f`, it
#   runs. Linked dylib and program alike.
# - arm64: the edit, signed by `drydock-codesign sign`, is accepted by
#   `codesign --verify --strict` and runs; with one byte changed after that,
#   `codesign --verify` refuses it. An x86_64 program, and a fat file of both,
#   are signed and judged the same way; the x86_64 code is never run.
#   For each, the log has `codesign -dvvv` of ours beside that of the same
#   file signed by `codesign -s -`, and both CodeDirectories' first bytes.
# - Built without the pad (32 bytes is ld's), an arm64 dylib or program is
#   refused by Drydock itself, saying why, and nothing is written.
#
# The unedited subjects must run, saying whether they were translated,
# before any death is believed; each state's signature is
# checked (stale: present and failing `codesign -v`; stripped: absent;
# re-signed: valid) before its row is run.
#
# A real Mac gives every arm64 process CS_KILL (0x200 in its csops status)
# and refuses an unsigned arm64 program. GitHub's macos-26 runner, a VM,
# does neither. Where the unedited arm64 program lacks CS_KILL, the arm64
# stale rows sign their program `-o kill` before the edit, and the stripped
# program is run and reported, not judged. INFO lines give the status,
# `csrutil status` and kern.bootargs.
#
# It SKIPs, saying why, except on an Apple Silicon Mac (CI's macos-26 runner
# is one) with codesign and a compiler that builds arm64.
set -u

BIN="${1:?usage: apple_silicon_signing_test.sh <bindir>}"
BIN=$(cd "$BIN" && pwd) || exit 1
DMR="$BIN/drydock-macho-rewrite"
DCS="$BIN/drydock-codesign"
for f in "$DMR" "$DCS"; do
    [ -x "$f" ] || { echo "apple_silicon_signing_test: $f not found or not executable" >&2; exit 1; }
done
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/lib/toolchain.sh"
. "$ROOT/tests/lib/exec-arch.sh"
PAD=-Wl,-headerpad,0x4000
APPEND='dylib append /usr/lib/libz.1.dylib'

[ "$(uname -s)" = Darwin ] || { echo "SKIP: not macOS"; exit 77; }
gate_test arm64
command -v codesign >/dev/null 2>&1 || { echo "SKIP: no codesign here"; exit 77; }

T=$(mktemp -d "${TMPDIR:-/tmp}/apple-silicon-signing.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
# keep: the judged files, copied out before $T goes, however the test ends
keep() { [ -z "${DRYDOCK_KEEP_SIGNED:-}" ] || [ ! -d "$T/judged" ] || cp -R "$T/judged" "$DRYDOCK_KEEP_SIGNED"; }
passed=
trap 'rc=$?; keep || rc=1; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM
cd "$T" || exit 1

printf 'int main(void) { return 0; }\n' >probe.c
"$CC_ARM64" -o probe-arm64 probe.c >/dev/null 2>&1 ||
    { echo "SKIP: $CC_ARM64 cannot build arm64"; exit 77; }

"$DMR" --capabilities >/dev/null 2>&1 || {
    echo "apple_silicon_signing_test: $DMR does not run" >&2
    exit 1
}

cat >translated.h <<'EOF'
#include <stdio.h>
#include <unistd.h>
#include <sys/sysctl.h>
int csops(pid_t, unsigned int, void *, size_t);
static void say_translated(void)
{
    int t = 0;
    unsigned int st = 0;
    size_t n = sizeof t;
    if (sysctlbyname("sysctl.proc_translated", &t, &n, NULL, 0) != 0) t = 0;
    printf("translated=%d\n", t);
    if (csops(getpid(), 0, &st, sizeof st) == 0) printf("csops=0x%08x\n", st);
    fflush(stdout);
}
EOF
cat >foo.c <<'EOF'
int foo(void) { return 42; }
EOF
cat >main.c <<'EOF'
#include "translated.h"
extern int foo(void);
int main(void) { say_translated(); printf("foo=%d\n", foo()); return 0; }
EOF
cat >self.c <<'EOF'
#include "translated.h"
int main(void) { say_translated(); printf("ok\n"); return 0; }
EOF

# build DIR [LDFLAGS]: arm64 libfoo.dylib, main (linked to it) and self
build() {
    mkdir -p "$1" &&
    "$CC_ARM64" -O1 ${2:-} -dynamiclib \
        -install_name @executable_path/libfoo.dylib -o "$1/libfoo.dylib" foo.c &&
    "$CC_ARM64" -O1 ${2:-} -o "$1/main" main.c -L"$1" -lfoo &&
    "$CC_ARM64" -O1 ${2:-} -o "$1/self" self.c
}

fail=0 n=0
ok()   { echo "PASS $1"; }
bad()  { echo "FAIL $1: $2"; fail=$((fail + 1)); }

signed() { codesign -dv "$1" 2>&1 | grep -q 'flags='; }
valid()  { codesign -v "$1" >/dev/null 2>&1; }
edit()   { printf '%s\n' "$3" | "$DMR" "$1" "$2" >"$2.dd" 2>&1; }

# state STATE IN OUT: OUT from the signed, unedited IN, its signature checked
state() {
    case $1 in
    base)     cp "$2" "$3" && valid "$3" ;;
    stale)    edit "$2" "$3" "$APPEND" && signed "$3" && { valid "$3" && return 1; return 0; } ;;
    stripped) edit "$2" "$3.e" "$APPEND" && edit "$3.e" "$3" 'load-command delete codesig' &&
              { signed "$3" && return 1; return 0; } ;;
    resigned) edit "$2" "$3" "$APPEND" && codesign -s - -f "$3" >/dev/null 2>&1 && valid "$3" ;;
    ours)     edit "$2" "$3.e" "$APPEND" && "$DCS" sign --identifier org.example.ours "$3.e" "$3" 2>"$3.sign.dd" ;;
    esac
}

# run DIR PROG: rc is its exit status, 128 + the signal that killed it
run() {
    rc=0
    { (cd "$1" && exec "./$2") >"$1/stdout" 2>"$1/stderr"; } 2>/dev/null || rc=$?
}

# is OUTCOME DIR WANT: runs (and prints WANT), killed (137), or refused
# (137 or 134, and does not print WANT)
is() {
    case $1 in
    runs)    [ "$rc" = 0 ] && grep -qx "$3" "$2/stdout" ;;
    killed)  [ "$rc" = 137 ] ;;
    refused) { [ "$rc" = 137 ] || [ "$rc" = 134 ]; } && { grep -qx "$3" "$2/stdout" && return 1; return 0; } ;;
    esac
}

kernel_log() {
    echo "INFO $1: what the kernel logged of code signing in the last 2 minutes:"
    log show --last 2m --style compact --predicate \
        'eventMessage CONTAINS "AMFI" OR eventMessage CONTAINS "CODE SIGNING"' 2>&1 | tail -20
}

# expect NAME DIR PROG OUTCOME
expect() {
    case $3 in main) want=foo=42 ;; *) want=ok ;; esac
    run "$2" "$3"
    if is "$4" "$2" "$want"; then
        ok "$1: $4 (exit $rc)"
    else
        bad "$1" "expected $4, got exit $rc, stdout '$(tr '\n' ' ' <"$2/stdout")', stderr '$(head -c 300 "$2/stderr" | tr '\n' ' ')'"
        kernel_log "$1"
    fi
}

# linked NAME ARCH STATE OUTCOME [HOSTOPTS]: main, as built or signed with
# HOSTOPTS, loading libfoo.dylib in STATE
linked() {
    n=$((n + 1)); d=$T/case/$n; mkdir -p "$d" || exit 1
    cp "$T/build/$2/main" "$d/main"
    if [ -n "${5:-}" ]; then
        codesign -s - -f -o "$5" "$d/main" >/dev/null 2>&1 &&
            codesign -dv "$d/main" 2>&1 | grep -qE "flags=.*$5" ||
            { bad "$1" "could not sign the host -o $5"; return; }
    fi
    state "$3" "$T/base/$2/libfoo.dylib" "$d/libfoo.dylib" ||
        { bad "$1" "could not make a $3 libfoo.dylib: $(cat "$d"/*.dd 2>/dev/null)"; return; }
    expect "$1" "$d" main "$4"
}

# alone NAME ARCH STATE OUTCOME [OPTS]: the program self, signed with OPTS
# if given, then put in STATE
alone() {
    n=$((n + 1)); d=$T/case/$n; mkdir -p "$d" || exit 1
    src=$T/base/$2/self
    if [ -n "${5:-}" ]; then
        cp "$src" "$d/signed" && codesign -s - -f -o "$5" "$d/signed" >/dev/null 2>&1 &&
            codesign -dv "$d/signed" 2>&1 | grep -qE "flags=.*$5" ||
            { bad "$1" "could not sign the program -o $5"; return; }
        src=$d/signed
    fi
    state "$3" "$src" "$d/self" ||
        { bad "$1" "could not make a $3 self: $(cat "$d"/*.dd 2>/dev/null)"; return; }
    expect "$1" "$d" self "$4"
}

# directory FILE: the superblob's index and the first 128 bytes of slot 0's CodeDirectory, of a thin FILE
directory() {
    sig=$("$OTOOL" -l "$1" | awk '/LC_CODE_SIGNATURE/ { f = 1 } f && $1 == "dataoff" { print $2; exit }')
    [ -n "$sig" ] || { echo "no LC_CODE_SIGNATURE"; return; }
    at=$(od -An -tx1 -j $((sig + 16)) -N 4 "$1" | tr -d ' \n')
    echo "superblob at $sig:"
    od -An -v -tx1 -j "$sig" -N 48 "$1" | awk 'NF { $1 = $1; printf "%3d %s\n", 16 * (NR - 1), $0 }'
    echo "CodeDirectory at $sig + $((0x$at)):"
    od -An -v -tx1 -j $((sig + 0x$at)) -N 128 "$1" | awk 'NF { $1 = $1; printf "%3d %s\n", 16 * (NR - 1), $0 }'
}

# beside LEFT RIGHT: two files, side by side
beside() { paste "$1" "$2" | awk -F '\t' '{ printf "  %-88s | %s\n", $1, $2 }'; }

# judged NAME FILE: FILE, unsigned or with a stale signature, signed by drydock-codesign as FILE.ours: codesign accepts
# that, and refuses it with byte 4196, in the header's pad, changed
judged() {
    cp "$2" "$2.theirs" && codesign -s - -f -i org.example.ours "$2.theirs" >"$2.cs" 2>&1 ||
        bad "$1" "codesign -s - cannot sign it: $(cat "$2.cs")"
    "$DCS" sign --identifier org.example.ours "$2" "$2.ours" 2>"$2.dcs" ||
        { bad "$1" "drydock-codesign sign, exit $?: $(cat "$2.dcs")"; return; }
    sed 's/^/INFO /' "$2.dcs"
    for f in ours theirs; do codesign -dvvv "$2.$f" 2>&1 | grep -v ^Executable= >"$2.$f.dv"; done
    echo "INFO $1: codesign -dvvv, drydock-codesign's | codesign -s -'s"
    beside "$2.ours.dv" "$2.theirs.dv"
    if [ "$("$LIPO" -archs "$2" | wc -w)" -eq 1 ]; then     # each slice of the fat file is also a row of its own
        for f in ours theirs; do directory "$2.$f" >"$2.$f.cd"; done
        echo "INFO $1: bytes, drydock-codesign's | codesign -s -'s"
        beside "$2.ours.cd" "$2.theirs.cd"
    fi
    vrc=0; codesign --verify --strict --verbose=4 "$2.ours" >"$2.v" 2>&1 || vrc=$?
    if [ "$vrc" = 0 ]; then ok "$1: codesign --verify --strict accepts it"
    else bad "$1" "codesign --verify --strict, exit $vrc: $(cat "$2.v")"; fi
    # the same file with Apple's signature: refused too, it is the layout that --strict minds, not the signature
    vrc=0; codesign --verify --strict --verbose=4 "$2.theirs" >"$2.v" 2>&1 || vrc=$?
    echo "INFO $1: codesign --verify --strict of codesign -s -'s, exit $vrc: $(tr '\n' ' ' <"$2.v")"
    cp "$2.ours" "$2.flipped" && printf '\377' | dd of="$2.flipped" bs=1 seek="${3:-4196}" conv=notrunc 2>/dev/null
    vrc=0; codesign --verify "$2.flipped" >"$2.v" 2>&1 || vrc=$?
    if cmp -s "$2.ours" "$2.flipped"; then bad "$1, a byte changed" "the byte was 0xff already"
    elif [ "$vrc" != 0 ]; then ok "$1, a byte changed: codesign --verify refuses it, exit $vrc: $(tr '\n' ' ' <"$2.v")"
    else bad "$1, a byte changed" "codesign --verify accepts it"; fi
}

# control ARCH TRANSLATED: the unedited subjects run, translated or not
control() {
    linked "$1 linked, unedited" "$1" base runs
    grep -qx "translated=$2" "$d/stdout" || bad "$1 linked, unedited" "expected translated=$2"
    alone "$1 program, unedited" "$1" base runs
    grep -qx "translated=$2" "$d/stdout" || bad "$1 program, unedited" "expected translated=$2"
}

# Sign the subjects if the linker left them unsigned, so there is a
# signature for an edit to leave stale.
for a in arm64; do
    build "$T/build/$a" "$PAD" || { echo "apple_silicon_signing_test: building the $a subjects failed" >&2; exit 1; }
    mkdir -p "$T/base/$a"
    for f in libfoo.dylib self; do
        cp "$T/build/$a/$f" "$T/base/$a/$f"
        signed "$T/base/$a/$f" || codesign -s - -f "$T/base/$a/$f" >/dev/null 2>&1
    done
done

echo "INFO csrutil status: $(csrutil status 2>&1 | head -1)"
echo "INFO kern.bootargs: '$(sysctl -n kern.bootargs 2>&1)'"
control arm64 0
st=$(sed -n 's/^csops=//p' "$d/stdout")
case $st in
0x????????) ;;
*) bad "arm64 program, unedited" "printed no csops status"; st=0x00000200 ;;
esac
if [ $((st & 0x200)) -ne 0 ]; then
    echo "INFO arm64: an unedited program's csops status is $st, with CS_KILL (0x200)"
    killopt=
else
    echo "INFO arm64: an unedited program's csops status is $st, without CS_KILL (0x200), unlike a real Mac: the stale rows sign their program -o kill"
    killopt=kill
fi
linked "arm64 linked, stale${killopt:+, host -o kill}"   arm64 stale killed $killopt
alone  "arm64 program, stale${killopt:+, -o kill}"       arm64 stale killed $killopt
linked "arm64 linked, stripped"    arm64 stripped refused
if [ -z "$killopt" ]; then
    alone "arm64 program, stripped" arm64 stripped refused
else
    n=$((n + 1)); d=$T/case/$n; mkdir -p "$d" || exit 1
    if state stripped "$T/base/arm64/self" "$d/self"; then
        run "$d" self
        echo "INFO arm64 program, stripped: not judged; it exits $rc here, where a real Mac's AMFI refuses an unsigned arm64 program"
    else
        bad "arm64 program, stripped" "could not make a stripped self: $(cat "$d"/*.dd 2>/dev/null)"
    fi
fi
linked "arm64 linked, re-signed"   arm64 resigned runs
alone  "arm64 program, re-signed"  arm64 resigned runs

j=$T/judged; mkdir -p "$j" || exit 1
for f in self libfoo.dylib; do
    edit "$T/base/arm64/$f" "$j/$f" "$APPEND" || bad "arm64 $f" "cannot edit it: $(cat "$j/$f.dd")"
    judged "arm64 $f, signed by drydock-codesign" "$j/$f"
done
linked "arm64 linked, signed by drydock-codesign"  arm64 ours runs
linked "arm64 linked, signed by drydock-codesign, host -o kill" arm64 ours runs kill
alone  "arm64 program, signed by drydock-codesign" arm64 ours runs
echo "INFO arm64 program, signed by drydock-codesign: $(tr '\n' ' ' <"$d/stdout")"
if "$CC" -O1 "$PAD" -o "$j/x86.in" probe.c && edit "$j/x86.in" "$j/x86" "$APPEND"; then
    judged "x86_64 program, signed by drydock-codesign" "$j/x86"
    if "$LIPO" -create "$j/x86" "$j/self" -output "$j/fat"; then
        # 16384 + 4196 is in the pad of a first slice at 4096 or 16384
        judged "fat program, signed by drydock-codesign" "$j/fat" 20580
        run "$j" fat.ours
        if is runs "$j" ok; then ok "fat program, signed by drydock-codesign: its arm64 slice runs"
        else bad "fat program, signed by drydock-codesign" "exit $rc, stderr '$(cat "$j/stderr")'"; kernel_log "fat program"; fi
    else
        bad "fat program" "lipo cannot make it"
    fi
else
    bad "x86_64 program" "cannot build and edit it: $(cat "$j/x86.dd" 2>/dev/null)"
fi

build "$T/build/arm64-nopad" || { echo "apple_silicon_signing_test: building the unpadded arm64 subjects failed" >&2; exit 1; }
for f in libfoo.dylib:'only an x86_64 dylib or bundle can be grown' self:'which arm64 cannot load'; do
    name="arm64 ${f%%:*} without a header pad"
    n=$((n + 1)); mkdir -p "$T/case/$n" || exit 1
    in=$T/build/arm64-nopad/${f%%:*} out=$T/case/$n/${f%%:*}
    if edit "$in" "$out" "$APPEND"; then
        echo "SKIP $name: the linker left room for the command: $(grep 'header pad' "$out.dd")"
    elif grep -qF -- "${f#*:}" "$out.dd" && [ ! -e "$out" ]; then
        ok "$name: refused, saying '${f#*:}'"
    else
        bad "$name" "expected a refusal saying '${f#*:}' and no output: $(cat "$out.dd")"
    fi
done

[ "$fail" -eq 0 ] || { echo "$fail failed"; exit 1; }
echo "all passed"
passed=1
echo 'PASS: apple_silicon_signing_test.sh'
