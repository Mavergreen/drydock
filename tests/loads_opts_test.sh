#!/bin/sh
# platform: host-agnostic -- Mach-O fixtures built with clang22 and ld64.lld against the committed 10.9.5 tables; nothing runs
# tests/loads_opts_test.sh -- mld_opts: a load graph confined to its input, with the
# executable named or unknown, through tests/loads-opts-driver.
#
# Every expectation is read by column name from the driver's TSV.
set -eu
BIN="${1:?usage: loads_opts_test.sh <bindir> <loads-opts-driver>}"
DRV="${2:?usage: loads_opts_test.sh <bindir> <loads-opts-driver>}"
DMR="$BIN/drydock-macho-rewrite"
[ -x "$DMR" ] || { echo "loads_opts_test: $DMR not found" >&2; exit 1; }
[ -x "$DRV" ] || { echo "loads_opts_test: $DRV not found" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/lib/toolchain.sh"
FF="-mmacosx-version-min=10.9"
FLOOR="$ROOT/reference/loads/floor.tsv"
EXPORTS="$ROOT/reference/loads/exports.tsv.gz"
T=$(mktemp -d "${TMPDIR:-/tmp}/loads_opts_test.XXXXXX")
T=$(cd "$T" && pwd -P)

fails=0
ok()   { echo "PASS $1"; }
bad()  { echo "FAIL $1: $2"; fails=$((fails + 1)); }
reached_end=0
passed=
trap 'rc=$?; rm -rf "$T"; if [ "$reached_end" -eq 0 ]; then
    echo "loads_opts_test: FATAL -- aborted early (exit $rc); everything after the last PASS/FAIL line never ran" >&2
fi; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT

# drv OUT ARG... -- the driver's loads TSV into OUT; sets drv_rc.
drv() {
    drv_out=$1; shift
    drv_rc=0
    "$DRV" --floor "$FLOOR" --exports "$EXPORTS" "$@" >"$drv_out" 2>"$drv_out.err" || drv_rc=$?
}
# row NAME OUT INSTALL_NAME STATUS PATH VIA -- INSTALL_NAME's one loads row (depth > 0), by column name
row() {
    want=$(printf '%s\t%s\t%s' "$4" "$5" "$6")
    got=$(awk -F'\t' -v n="$3" '
        NR == 1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
        $c["install_name"] == n && $c["depth"] > 0 { print $c["status"] "\t" $c["path"] "\t" $c["via"] }' "$2")
    [ "$got" = "$want" ] && ok "$1" || bad "$1" "wanted [$want], got [$got]; all: $(cat "$2" "$2.err")"
}
# symrow NAME OUT SYMBOL STATUS -- SYMBOL's status in a symbols TSV
symrow() {
    got=$(awk -F'\t' -v s="$3" '
        NR == 1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
        $c["symbol"] == s { print $c["status"] }' "$2")
    [ "$got" = "$4" ] && ok "$1" || bad "$1" "wanted [$4], got [$got]; all: $(cat "$2" "$2.err")"
}

# libSystem, stubbed under its real install name so the fixtures link.
cd "$T"
cat >sys.c <<'EOF'
int printf(const char *f, ...) { return 0; }
void binder(void) __asm__("dyld_stub_binder");
void binder(void) {}
EOF
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /usr/lib/libSystem.B.dylib -o libSystem.B.dylib sys.c
dylib() {   # dylib OUT INSTALL_NAME SRC [LINK...]
    out=$1; inst=$2; src=$3; shift 3
    "$CC" $FF -nodefaultlibs -dynamiclib -install_name "$inst" -o "$out" "$src" "$@" libSystem.B.dylib
}

# ============================================================================
# opts_default_unchanged: no options is the verbs' own output, byte for byte
# ============================================================================
cat >p0.c <<'EOF'
int printf(const char *, ...);
int main(void) { return printf("x"); }
EOF
"$CC" $FF -nodefaultlibs -o p0 p0.c libSystem.B.dylib
"$DMR" loads --floor "$FLOOR" p0 >p0.loads 2>&1 || true
drv p0.drv p0
[ "$drv_rc" -eq 0 ] && [ -s p0.loads ] && cmp -s p0.loads p0.drv \
    && ok "opts_default_unchanged: loads" || bad "opts_default_unchanged: loads" "exit $drv_rc: $(cat p0.loads p0.drv p0.drv.err)"
"$DMR" symbols --floor "$FLOOR" p0 >p0.syms 2>&1 || true
drv p0.sdrv --symbols p0
[ "$drv_rc" -eq 0 ] && [ -s p0.syms ] && cmp -s p0.syms p0.sdrv \
    && ok "opts_default_unchanged: symbols" || bad "opts_default_unchanged: symbols" "exit $drv_rc: $(cat p0.syms p0.sdrv p0.sdrv.err)"

# ============================================================================
# opts_confine_outside
# ============================================================================
mkdir -p A/bin B
printf 'int x(void) { return 1; }\n' >x.c
dylib B/libx.dylib @loader_path/../../B/libx.dylib x.c
printf 'int x(void);\nint main(void) { return x(); }\n' >p.c
"$CC" $FF -nodefaultlibs -o A/bin/p p.c B/libx.dylib libSystem.B.dylib
N=@loader_path/../../B/libx.dylib
drv c0.tsv A/bin/p
row "opts_confine_outside: unconfined control finds it" c0.tsv "$N" found "A/bin/../../B/libx.dylib" loader_path
drv c1.tsv --confine A A/bin/p
row "opts_confine_outside: outside A" c1.tsv "$N" outside - loader_path
drv c2.tsv --confine "$T" A/bin/p
row "opts_confine_outside: confine wide enough finds it" c2.tsv "$N" found "A/bin/../../B/libx.dylib" loader_path
ln -s ../B A/via
printf 'int y(void) { return 2; }\n' >y.c
dylib B/liby.dylib @loader_path/../via/liby.dylib y.c
printf 'int y(void);\nint main(void) { return y(); }\n' >q.c
"$CC" $FF -nodefaultlibs -o A/bin/q q.c B/liby.dylib libSystem.B.dylib
drv c3.tsv --confine A A/bin/q
row "opts_confine_outside: a symlink out of the confine does not escape it" c3.tsv @loader_path/../via/liby.dylib outside - loader_path

# ============================================================================
# opts_exec_unknown
# ============================================================================
mkdir -p stash
printf 'int zf(void) { return 3; }\n' >z.c
printf 'int qf(void) { return 4; }\n' >qq.c
dylib stash/libz.dylib @executable_path/libz.dylib z.c
dylib stash/libq.dylib @rpath/libq.dylib qq.c
printf 'int zf(void);\nint qf(void);\nint d(void) { return zf() + qf(); }\n' >d.c
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /opt/d.dylib -o d.dylib d.c -rpath @executable_path/../lib \
    stash/libz.dylib stash/libq.dylib libSystem.B.dylib
drv u0.tsv d.dylib
row "opts_exec_unknown: default is missing for @executable_path" u0.tsv @executable_path/libz.dylib missing - executable_path
drv u1.tsv --exec unknown d.dylib
row "opts_exec_unknown: @executable_path name" u1.tsv @executable_path/libz.dylib unknown-context - executable_path
row "opts_exec_unknown: @rpath over an @executable_path LC_RPATH" u1.tsv @rpath/libq.dylib unknown-context - -
[ "$drv_rc" -eq 0 ] && ok "opts_exec_unknown: exit 0" || bad "opts_exec_unknown exit" "$drv_rc"

# ============================================================================
# opts_exec_file
# ============================================================================
mkdir -p J/bin J/lib/server
printf 'int jvm(void) { return 5; }\n' >jvm.c
dylib J/lib/server/libjvm.dylib @executable_path/../lib/server/libjvm.dylib jvm.c
printf 'int main(void) { return 0; }\n' >java.c
"$CC" $FF -nodefaultlibs -o J/bin/java java.c libSystem.B.dylib
printf 'int jvm(void);\nint jni(void) { return jvm(); }\n' >jni.c
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /opt/jni.dylib -o jni.dylib jni.c J/lib/server/libjvm.dylib libSystem.B.dylib
JN=@executable_path/../lib/server/libjvm.dylib
drv e1.tsv --exec "$T/J/bin/java" --exec-confine J jni.dylib
row "opts_exec_file: found beside the named executable" e1.tsv "$JN" found "$T/J/bin/../lib/server/libjvm.dylib" executable_path
mkdir other
drv e2.tsv --exec "$T/J/bin/java" --exec-confine other jni.dylib
row "opts_exec_file: outside exec-confine is outside" e2.tsv "$JN" outside - executable_path
drv e3.tsv jni.dylib
row "opts_exec_file: default control is missing" e3.tsv "$JN" missing - executable_path

# ============================================================================
# symbols_unknown
# ============================================================================
drv s0.tsv --symbols d.dylib
symrow "symbols_unknown: control, default context" s0.tsv _zf not-floor
drv s1.tsv --symbols --exec unknown d.dylib
symrow "symbols_unknown: a symbol bound through an unknown-context load" s1.tsv _zf unknown
symrow "symbols_unknown: and through an @rpath one" s1.tsv _qf unknown
drv s2.tsv --symbols --confine A A/bin/p
symrow "symbols_unknown: and through an outside load" s2.tsv _x unknown

# ============================================================================
# symbols_reads_once
# ============================================================================
drv r0.tsv --symbols p0
mkfifo f
cat p0 >f &
catpid=$!
drv_rc=0
"$DRV" --floor "$FLOOR" --exports "$EXPORTS" --symbols f >r1.tsv 2>r1.tsv.err &
dpid=$!
( sleep 20; kill -9 "$dpid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
guard=$!
wait "$dpid" || drv_rc=$?
kill "$guard" 2>/dev/null || true
wait "$catpid" 2>/dev/null || true
[ "$drv_rc" -eq 0 ] && [ -s r0.tsv ] && cmp -s r0.tsv r1.tsv \
    && ok "symbols_reads_once: a fifo gives the plain file's rows" \
    || bad "symbols_reads_once" "exit $drv_rc: $(cat r0.tsv r1.tsv r1.tsv.err)"

reached_end=1
echo "loads_opts_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: loads_opts_test.sh'
