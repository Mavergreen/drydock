#!/bin/sh
# platform: macOS-only -- runs a C++ fixture through libcxx22 on 10.9's dyld; skips (77) on any other host
# tests/weak_def_runs_test.sh -- `weak-def announce` and `announce-colliding` fix a mixed-allocator abort.
#
# The program defines operator new/delete itself and links libcxx22's libc++.
# On 10.9 dyld2 coalesces weak definitions only among images that announce
# them, so the library's own operator delete frees what the program's operator
# new allocated, and free() aborts (132). Announcing the program's strong
# definitions is the fix; announcing a subset is not. `weak-defs` names that set.
set -u
BIN="${1:?usage: weak_def_runs_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
[ -x "$DMR" ] || { echo "weak_def_runs_test: $DMR not found" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
L=${LIBCXX22:-/usr/local/mavergreen/libcxx22}
if [ "$(uname -s)" != Darwin ] || [ "$(uname -r | cut -d. -f1)" != 13 ] || [ "${DRYDOCK_HOST_ARM64:-}" = 1 ]; then
    echo "SKIP: dyld2's weak-definition coalescing is 10.9's; this is not 10.9"; exit 77
fi
[ -f "$L/lib/libc++.1.dylib" ] || { echo "SKIP: no libcxx22 ($L/lib/libc++.1.dylib; set LIBCXX22)"; exit 77; }
. "$ROOT/tests/lib/toolchain.sh"

T=$(mktemp -d "${TMPDIR:-/tmp}/weak_def_runs_test.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM

fails=0
ok()  { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }

"$HOST_CC" -O2 -o "$T/mkbindstream" "$HERE/mkbindstream.c" || exit 1
MKB="$T/mkbindstream"

cat >"$T/t.cc" <<'CC'
#include <cstdlib>
#include <cstdio>
#include <new>
#include <thread>
void *operator new(std::size_t n) { char *p = (char *)std::malloc(n + 16); if (!p) throw std::bad_alloc(); return p + 16; }
void operator delete(void *p) noexcept { if (p) std::free((char *)p - 16); }
void operator delete(void *p, std::size_t) noexcept { if (p) std::free((char *)p - 16); }
int main() {
  std::thread t([] {}); t.join();
  std::thread u([] {}); u.join();
  std::puts("ok");
  return 0;
}
CC
"$CXX" -std=c++17 -O1 -c -o "$T/t.o" "$T/t.cc" || exit 1
"$CXX" --no-default-config --target=x86_64-apple-macos10.9 -nostdlib++ -o "$T/t" "$T/t.o" \
    "$L/lib/libc++.1.dylib" "$L/lib/libc++abi.1.dylib" -Wl,-rpath,"$L/lib" -fuse-ld=lld || exit 1

# runs NAME FILE WANTED_RC WANTED_OUT
runs() {
    chmod +x "$2"
    out=$("$2" 2>/dev/null); rc=$?
    [ "$rc" -eq "$3" ] && [ "$out" = "$4" ] && ok "$1" || bad "$1" "exit $rc (wanted $3), output '$out'"
}
announce() { # IN OUT NAME...
    in=$1 out=$2; shift 2
    printf '%s\n' "weak-def announce $*" | "$DMR" "$in" "$out" >/dev/null 2>"$T/err" \
        || { bad "announce $*" "$(cat "$T/err")"; return 1; }
}

runs "as linked, it prints ok" "$T/t" 0 ok

"$MKB" set "$T/t" "$T/stripped" weak done || exit 1
runs "with its weak-bind stream emptied, the allocator mismatch aborts" "$T/stripped" 132 ""

announce "$T/stripped" "$T/all" __ZdlPv __ZdlPvm __Znwm \
    && runs "announcing all three of its strong definitions fixes it" "$T/all" 0 ok

announce "$T/stripped" "$T/one" __ZdlPv \
    && runs "announcing __ZdlPv alone still aborts" "$T/one" 132 ""

"$MKB" clearflag "$T/stripped" "$T/noflag" 8000 || exit 1
announce "$T/noflag" "$T/allflag" __ZdlPv __ZdlPvm __Znwm \
    && runs "without MH_WEAK_DEFINES, announcing sets it and it runs" "$T/allflag" 0 ok

if printf 'weak-def announce-colliding %s\n' "$L/lib/libc++.1.dylib" | "$DMR" "$T/stripped" "$T/colliding" >/dev/null 2>"$T/err"; then
    runs "announce-colliding libc++ alone fixes it" "$T/colliding" 0 ok
else
    bad "announce-colliding" "$(cat "$T/err")"
fi
cmp -s "$T/colliding" "$T/all" \
    && ok "... with the same bytes as naming all three" \
    || bad "announce-colliding bytes" "$(cmp "$T/colliding" "$T/all" 2>&1)"
# The weak-defs report names exactly the set that fixes it, and a statement that announces it; nothing once linked.
FLOOR="$ROOT/reference/loads/floor.tsv"
wd_rc=0
"$DMR" weak-defs --floor "$FLOOR" "$T/stripped" >"$T/wd.out" 2>"$T/wd.err" || wd_rc=$?
wd_syms=$(awk -F'\t' 'NR > 1 && NF == 4 { print $2 }' "$T/wd.out" | sort -u | tr '\n' ' ')
wd_libs=$(awk -F'\t' 'NR > 1 && NF == 4 { print $3 }' "$T/wd.out" | sort -u | tr '\n' ' ')
[ "$wd_rc" -eq 1 ] && [ "$wd_syms" = "__ZdlPv __ZdlPvm __Znwm " ] &&
    [ "$(tail -1 "$T/wd.out")" = "weak-def announce-colliding ${wd_libs% }" ] \
    && ok "weak-defs on the stripped program: rows for __ZdlPv __ZdlPvm __Znwm, and announce-colliding naming their libraries, exit 1" \
    || bad "weak-defs stripped" "exit $wd_rc: $(cat "$T/wd.out" "$T/wd.err")"
if tail -1 "$T/wd.out" | "$DMR" "$T/stripped" "$T/fixed" >/dev/null 2>"$T/err"; then
    runs "the report's statement, run, fixes it" "$T/fixed" 0 ok
else
    bad "the report's statement" "$(cat "$T/err")"
fi
wd_rc=0
"$DMR" weak-defs --floor "$FLOOR" "$T/t" >"$T/wd.out" 2>"$T/wd.err" || wd_rc=$?
[ "$wd_rc" -eq 0 ] && [ "$(awk -F'\t' 'NR > 1 && $4 != "yes"' "$T/wd.out")" = "" ] \
    && grep -q "__Znwm" "$T/wd.out" \
    && ok "weak-defs on the program as linked: everything announced, exit 0" \
    || bad "weak-defs linked" "exit $wd_rc: $(cat "$T/wd.out" "$T/wd.err")"

echo "weak_def_runs_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: weak_def_runs_test.sh'
