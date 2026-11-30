#!/bin/sh
# platform: macOS-only -- Mach-O programs built with the host's clang and ld64, then run
# tests/grown_binary_runs_test.sh -- a header grow must not change what a
# program DOES. Every other grow test checks structure; this one runs the
# grown binary and its input with the same arguments and environment and
# compares stdout, stderr and exit status.
#
#   sh tests/grown_binary_runs_test.sh <bindir>
#
# The subjects: a PIE executable linked here with -headerpad 0; a system
# executable when one qualifies (a 64-bit PIE MH_EXECUTE the grow accepts as
# it is; a slice with chained fixups does not, and is reported as a SKIP);
# two programs that find their own header: one RIP-relatively, whose grow must
# repair that reference, and one through dyld, with nothing to repair; and
# three that keep its address in data: ptr, whose pointer the grow must move,
# inside, which points into the header and must be refused, and self and
# selfimg, which bind to their own __mh_execute_header and need nothing.
# Each gets enough distinct LC_RPATHs to outgrow its header pad, measured from
# `drydock-macho-rewrite info` -- never a pad size this host's linker chose.
# Fixtures are x86_64 with a 10.9 floor, which runs on 10.9.
set -u

BIN="${1:?usage: grown_binary_runs_test.sh <bindir>}"
BIN=$(cd "$BIN" && pwd)
DMR="$BIN/drydock-macho-rewrite"
[ -x "$DMR" ] || { echo "grown_binary_runs_test: $DMR not found or not executable" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/lib/toolchain.sh"
. "$ROOT/tests/lib/exec-arch.sh"
FF="-arch x86_64 -mmacosx-version-min=10.9"

fail=0
ok()   { echo "PASS $1"; }
bad()  { echo "FAIL $1: $2"; fail=$((fail + 1)); }
skip() { echo "SKIP $1: $2"; }

T=$(mktemp -d "${TMPDIR:-/tmp}/grown-binary-runs.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM

cat >"$T/prog.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int from_ctor;
__attribute__((constructor)) static void ctor(void) { from_ctor = 41; }
static int by_name(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
static int (*const pick[2])(const void *, const void *) = { by_name, 0 };
int main(int argc, char **argv) {
    const char *e = getenv("GROW_PROBE");
    qsort(argv + 1, (size_t)argc - 1, sizeof *argv, pick[0]);
    for (int i = 1; i < argc; i++) printf("%s\n", argv[i]);
    fprintf(stderr, "env=%s ctor=%d\n", e ? e : "(unset)", from_ctor + 1);
    return argc + 3;
}
EOF
"$CC" $FF -Wl,-headerpad,0 -o "$T/prog" "$T/prog.c" \
    || { echo "grown_binary_runs_test: could not link the fixture" >&2; exit 1; }

pad_of() { "$DMR" info "$1" | awk '/^header pad: / { print $3; exit }'; }
text_vmaddr() {
    "$DMR" info "$1" | awk '/segname=__TEXT / {
        for (i = 1; i <= NF; i++) if ($i ~ /^vmaddr=/) { sub("vmaddr=", "", $i); print $i; exit } }'
}

# rpaths FILE -- distinct LC_RPATH statements whose commands outgrow FILE's pad.
rpaths() {
    pad=$(pad_of "$1")
    n=$(( ${pad:-0} / 200 + 2 ))
    fill=$(printf '%0180d' 0)
    i=0
    while [ "$i" -lt "$n" ]; do
        printf 'rpath append /nonexistent/grow-probe-%d/%s\n' "$i" "$fill"
        i=$((i + 1))
    done
}

# grow NAME IN OUT -- grow IN into OUT; status in $grc.
grow() {
    { "$DMR" info "$2" | grep -q ' LC_CODE_SIGNATURE ' && printf 'load-command delete codesig\n'
      rpaths "$2"; } >"$T/$1.edits"
    grc=0
    "$DMR" "$2" "$3" <"$T/$1.edits" >"$T/$1.grow.out" 2>"$T/$1.grow.err" || grc=$?
}

# lowered NAME IN OUT -- the grow really happened: the image base went down.
lowered() {
    b0=$(text_vmaddr "$2") b1=$(text_vmaddr "$3")
    [ -n "$b0" ] && [ -n "$b1" ] && [ "$b0" != "$b1" ] \
        && ok "$1: ... and lowered the image base ($b0 -> $b1), so it really grew" \
        || bad "$1: grew" "__TEXT vmaddr '$b0' -> '$b1'"
}

# same NAME IN OUT ARG... -- run both under the same environment; they
# must agree on stdout, stderr and exit status.
same() {
    name=$1 in=$2 out=$3; shift 3
    gate_row x86_64 "$name: the grown binary behaves as the input does" || return 0
    irc=0; orc=0
    env -i PATH=/usr/bin:/bin GROW_PROBE=probe "$in" "$@" \
        >"$T/$name.in.out" 2>"$T/$name.in.err" || irc=$?
    env -i PATH=/usr/bin:/bin GROW_PROBE=probe "$out" "$@" \
        >"$T/$name.out.out" 2>"$T/$name.out.err" || orc=$?
    cmp -s "$T/$name.in.out" "$T/$name.out.out" \
        && ok "$name: the grown binary's stdout is the input's" \
        || bad "$name: stdout" "input '$(cat "$T/$name.in.out")', grown '$(cat "$T/$name.out.out")'"
    cmp -s "$T/$name.in.err" "$T/$name.out.err" \
        && ok "$name: ... its stderr is the input's" \
        || bad "$name: stderr" "input '$(cat "$T/$name.in.err")', grown '$(cat "$T/$name.out.err")'"
    [ "$irc" -eq "$orc" ] \
        && ok "$name: ... and so is its exit status ($irc)" \
        || bad "$name: exit status" "input $irc, grown $orc"
}

# ---- 1. the linked fixture --------------------------------------------------
grow prog "$T/prog" "$T/prog.grown"
[ "$grc" -eq 0 ] && ok "prog: the grow succeeds" \
    || bad "prog: grow" "exit $grc: $(cat "$T/prog.grow.err")"
grep -q "^$T/prog: grew the header pad by " "$T/prog.grow.err" \
    && ok "prog: ... and announces itself" || bad "prog: announced" "$(cat "$T/prog.grow.err")"
lowered prog "$T/prog" "$T/prog.grown"
"$DMR" verify "$T/prog.grown" >/dev/null 2>&1 \
    && ok "prog: ... and the result verifies" || bad "prog: verify" "refused"
same prog "$T/prog" "$T/prog.grown" pear apple "fig tree"
same prog-noargs "$T/prog" "$T/prog.grown"

# ---- 2. a system executable, when one qualifies ------------------------------
# platform: 10.9 ships thin x86_64 PIE executables with classic fixups; a
# modern macOS ships fat ones whose x86_64 slice has chained fixups, which the
# grow refuses -- so there the case is a SKIP, and the fixture above carries it.
# A fat one is thinned to its x86_64 slice first.
sys=/usr/bin/printf
if [ ! -x "$sys" ]; then
    skip "system: $sys" "not present"
else
    sin=$sys
    : >"$T/sys.grow.err"
    if [ "$(od -An -tx1 -N4 "$sys" | tr -d ' \n')" = cafebabe ]; then
        sin=$T/sys.x86_64
        "$LIPO" "$sys" -thin x86_64 -output "$sin" 2>"$T/sys.grow.err" || sin=
    fi
    grc=1
    [ -n "$sin" ] && grow sys "$sin" "$T/sys.grown"
    if [ "$grc" -ne 0 ]; then
        skip "system: $sys" "does not qualify here: $(tr '\n' ' ' <"$T/sys.grow.err")"
    else
        ok "system: $sys grows"
        lowered system "$sin" "$T/sys.grown"
        same system "$sin" "$T/sys.grown" '%s|%5d|%x\n' grown 42 255
    fi
fi

# ---- 3. code that addresses its own header ----------------------------------
# hdr takes its own header's address RIP-relatively, as getsectiondata(
# &_mh_execute_header, ...) does; the inline lea makes that instruction this
# fixture's on every linker, whether or not it relaxes a GOT load. A grow
# moves the header out from under it, so the grow must repair it, say so, and
# leave a binary that runs as the original does. ctl asks dyld for its header
# instead, so its grow has nothing to repair.
cat >"$T/hdr.c" <<'EOF'
#include <stdio.h>
#include <stdint.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
int payload = 42;
int main(void) {
    const struct mach_header_64 *h;
    unsigned long size = 0;
    __asm__("leaq __mh_execute_header(%%rip), %0" : "=r"(h));
    uint8_t *p = getsectiondata(h, "__DATA", "__data", &size);
    printf("header magic %#x, __data %s (%lu bytes)\n", h->magic, p ? "found" : "NOT FOUND", size);
    return p ? 0 : 1;
}
EOF
cat >"$T/ctl.c" <<'EOF'
#include <stdio.h>
#include <stdint.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
int payload = 42;
int main(void) {
    const struct mach_header_64 *h = (const struct mach_header_64 *)_dyld_get_image_header(0);
    unsigned long size = 0;
    uint8_t *p = getsectiondata(h, "__DATA", "__data", &size);
    printf("header magic %#x, __data %s (%lu bytes)\n", h->magic, p ? "found" : "NOT FOUND", size);
    return p ? 0 : 1;
}
EOF
for p in hdr ctl; do
    "$CC" $FF -Wl,-headerpad,0 -o "$T/$p" "$T/$p.c" \
        || { echo "grown_binary_runs_test: could not link $p" >&2; exit 1; }
done

if gate_row x86_64 "hdr: the fixture finds its own __data"; then
    "$T/hdr" >"$T/hdr.run" 2>&1
    grep -q '__data found' "$T/hdr.run" \
        && ok "hdr: the fixture finds its own __data" || bad "hdr: fixture" "$(cat "$T/hdr.run")"
fi
grow hdr "$T/hdr" "$T/hdr.grown"
[ "$grc" -eq 0 ] && [ -e "$T/hdr.grown" ] && ok "hdr: the grow succeeds and writes its output" \
    || bad "hdr: grow" "exit $grc: $(cat "$T/hdr.grow.err")"
lowered hdr "$T/hdr" "$T/hdr.grown"
grep -q "^$T/hdr: grew the header pad by .*; repaired 1 reference to the header\$" "$T/hdr.grow.err" \
    && ok "hdr: ... repairing its one reference to the header, and saying so" \
    || bad "hdr: repaired" "$(cat "$T/hdr.grow.err")"
same hdr "$T/hdr" "$T/hdr.grown"
if gate_row x86_64 "hdr: ... and the grown binary finds its own __data"; then
    grep -q '__data found' "$T/hdr.out.out" \
        && ok "hdr: ... and the grown binary finds its own __data" \
        || bad "hdr: grown output" "$(cat "$T/hdr.out.out")"
fi

sym=$("$NM" "$T/hdr.grown" | awk '$3 == "__mh_execute_header" { print $1; exit }')
base=$(text_vmaddr "$T/hdr.grown")
[ -n "$sym" ] && [ -n "$base" ] && [ $((0x$sym)) -eq $((base)) ] \
    && ok "hdr: ... and its __mh_execute_header symbol names the header ($base)" \
    || bad "hdr: symbol" "__mh_execute_header is '$sym', the header is at '$base'"

grow ctl "$T/ctl" "$T/ctl.grown"
[ "$grc" -eq 0 ] && [ -e "$T/ctl.grown" ] && ok "ctl: the grow succeeds and writes its output" \
    || bad "ctl: grow" "exit $grc: $(cat "$T/ctl.grow.err")"
lowered ctl "$T/ctl" "$T/ctl.grown"
rc=0; grep -q 'repaired' "$T/ctl.grow.err" || rc=$?
[ "$rc" -eq 1 ] && ok "ctl: ... with nothing to repair (hdr's grep, above, finds its repair)" \
    || bad "ctl: repaired" "$(grep 'repaired' "$T/ctl.grow.err")"
same ctl "$T/ctl" "$T/ctl.grown"
if gate_row x86_64 "ctl: ... and the grown binary finds its own __data"; then
    grep -q '__data found' "$T/ctl.out.out" \
        && ok "ctl: ... and the grown binary finds its own __data" \
        || bad "ctl: grown output" "$(cat "$T/ctl.out.out")"
fi

# ---- 4. data that points at its own header ----------------------------------
# ptr keeps its own header's address in data, as crt1's __program_vars does in
# every Java launcher stub on 10.9: a rebased pointer whose value is the base.
# The grow must move it with the header, say so, and leave a binary that runs
# as the original does. inside points 16 bytes into its header, which a grow
# moves away from what follows it, so its grow refuses and writes nothing.
# self takes the same address through -interposable, which ld64.lld makes a
# flat-lookup bind of __mh_execute_header; dyld resolves that through the main
# executable's export trie, which a grow keeps naming the header, so it runs too.
cat >"$T/ptr.c" <<'EOF'
#include <stdio.h>
#include <mach-o/dyld.h>
#include <mach-o/ldsyms.h>
const void *hp = &_mh_execute_header;
int main(void) {
    const void *h = _dyld_get_image_header(0);
    printf("data pointer %s the header\n", hp == h ? "names" : "MISSES");
    return hp == h ? 0 : 1;
}
EOF
cat >"$T/inside.c" <<'EOF'
#include <stdio.h>
#include <mach-o/ldsyms.h>
const char *in = (const char *)&_mh_execute_header + 16;
int main(void) { printf("%p\n", (const void *)in); return 0; }
EOF
{ "$CC" $FF -Wl,-headerpad,0 -o "$T/ptr" "$T/ptr.c" &&
  "$CC" $FF -Wl,-headerpad,0 -o "$T/inside" "$T/inside.c" &&
  "$CC" $FF -Wl,-headerpad,0 -Wl,-interposable -o "$T/self" "$T/ptr.c"; } \
    || { echo "grown_binary_runs_test: could not link ptr, inside or self" >&2; exit 1; }

if gate_row x86_64 "ptr: the fixture's data pointer names its header"; then
    "$T/ptr" >"$T/ptr.run" 2>&1
    grep -q 'data pointer names the header' "$T/ptr.run" \
        && ok "ptr: the fixture's data pointer names its header" || bad "ptr: fixture" "$(cat "$T/ptr.run")"
fi
grow ptr "$T/ptr" "$T/ptr.grown"
[ "$grc" -eq 0 ] && [ -e "$T/ptr.grown" ] && ok "ptr: the grow succeeds and writes its output" \
    || bad "ptr: grow" "exit $grc: $(cat "$T/ptr.grow.err")"
lowered ptr "$T/ptr" "$T/ptr.grown"
grep -q "^$T/ptr: grew the header pad by .*; repaired 1 reference to the header\$" "$T/ptr.grow.err" \
    && ok "ptr: ... moving its one pointer to the header, and saying so" \
    || bad "ptr: repaired" "$(cat "$T/ptr.grow.err")"
same ptr "$T/ptr" "$T/ptr.grown"
if gate_row x86_64 "ptr: ... and the grown binary's data pointer names its header"; then
    grep -q 'data pointer names the header' "$T/ptr.out.out" \
        && ok "ptr: ... and the grown binary's data pointer names its header" \
        || bad "ptr: grown output" "$(cat "$T/ptr.out.out")"
fi

grow inside "$T/inside" "$T/inside.grown"
[ "$grc" -eq 1 ] && [ ! -e "$T/inside.grown" ] \
    && ok "inside: a pointer into the header refuses the grow, and nothing is written" \
    || bad "inside: grow" "exit $grc: $(cat "$T/inside.grow.err")"
grep -q 'between the header at .* and its first content at .*, which a grow moves apart; refusing to grow$' \
    "$T/inside.grow.err" \
    && ok "inside: ... saying why" || bad "inside: why" "$(cat "$T/inside.grow.err")"

# selfimg is self with that bind spelled as ld64 links -interposable, to this
# image (ordinal 0) rather than flat, written by tests/mkbindstream.c from
# self's own bind table.
OBJDUMP=${OBJDUMP:-$(dirname "$NM")/llvm-objdump}
binds() { "$OBJDUMP" --macho --bind "$1"; }
"$HOST_CC" -O2 -o "$T/mkbindstream" "$ROOT/tests/mkbindstream.c" \
    || { echo "grown_binary_runs_test: could not build mkbindstream" >&2; exit 1; }
"$DMR" info "$T/self" | awk '/^  segname=/ { n++ } /segname=__DATA / {
    for (i = 1; i <= NF; i++) if ($i ~ /^vmaddr=/) { sub("vmaddr=", "", $i); print n - 1, $i; exit } }' >"$T/self.data"
read dseg dvm <"$T/self.data"
toks=
binds "$T/self" | awk '$1 == "__DATA" { print $3, $6, $7 }' >"$T/self.binds"
while read -r addr dylib sym; do
    case $dylib in
    flat-namespace) o=0 ;;
    *) o=$("$DMR" info "$T/self" | awk -v n="/$dylib." 'index($0, "  ordinal=") == 1 && index($0, n) {
           split($0, a, " path="); o = a[1]; sub("  ordinal=", "", o); print o; exit }') ;;
    esac
    toks="$toks ord:$o sym:$sym type:1 seg:$dseg:$(printf %x $((addr - dvm))) do"
done <"$T/self.binds"
"$T/mkbindstream" set "$T/self" "$T/selfimg" bind $toks done && chmod 755 "$T/selfimg" \
    || { echo "grown_binary_runs_test: could not write selfimg" >&2; exit 1; }

for s in self:flat-namespace selfimg:this-image; do
    p=${s%%:*} kind=${s#*:}
    binds "$T/$p" | grep -q "$kind *__mh_execute_header\$" \
        && ok "$p: the fixture binds its own __mh_execute_header ($kind)" \
        || bad "$p: fixture" "$(binds "$T/$p")"
    grow $p "$T/$p" "$T/$p.grown"
    [ "$grc" -eq 0 ] && [ -e "$T/$p.grown" ] && ok "$p: the grow succeeds and writes its output" \
        || bad "$p: grow" "exit $grc: $(cat "$T/$p.grow.err")"
    lowered $p "$T/$p" "$T/$p.grown"
    "$DMR" verify "$T/$p.grown" >/dev/null 2>&1 \
        && ok "$p: ... and the result verifies" || bad "$p: verify" "refused"
    same $p "$T/$p" "$T/$p.grown"
    if gate_row x86_64 "$p: ... and the grown binary's bound pointer names its header"; then
        grep -q 'data pointer names the header' "$T/$p.out.out" \
            && ok "$p: ... and the grown binary's bound pointer names its header" \
            || bad "$p: grown output" "$(cat "$T/$p.out.out")"
    fi
done

[ "$fail" -eq 0 ] || { echo "grown_binary_runs_test: $fail failure(s)"; exit 1; }
echo "grown_binary_runs_test: all passed"
passed=1
echo 'PASS: grown_binary_runs_test.sh'
