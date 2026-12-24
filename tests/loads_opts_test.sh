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

# A link out of the confine is outside whether or not its target exists on the host.
ln -s ../Nowhere A/dang
printf 'int d(void) { return 6; }\n' >dd.c
dylib B/libd.dylib @loader_path/../dang/libd.dylib dd.c
printf 'int d(void);\nint main(void) { return d(); }\n' >pd.c
"$CC" $FF -nodefaultlibs -o A/bin/pd pd.c B/libd.dylib libSystem.B.dylib
drv c4.tsv --confine A A/bin/pd
row "opts_confine_outside: a dangling link out of the confine is outside" c4.tsv @loader_path/../dang/libd.dylib outside - loader_path
mkdir Nowhere
cp B/libd.dylib Nowhere/libd.dylib
drv c5.tsv --confine A A/bin/pd
row "opts_confine_outside: and the same once its target exists" c5.tsv @loader_path/../dang/libd.dylib outside - loader_path
rm -rf Nowhere
ln -s bin/none A/dang2
dylib B/libd2.dylib @loader_path/../dang2/libd2.dylib dd.c
printf 'int d(void);\nint main(void) { return d(); }\n' >pd2.c
"$CC" $FF -nodefaultlibs -o A/bin/pd2 pd2.c B/libd2.dylib libSystem.B.dylib
drv c6.tsv --confine A A/bin/pd2
row "opts_confine_outside: a dangling link that stays inside is missing" c6.tsv @loader_path/../dang2/libd2.dylib missing - loader_path

mkdir -p stash
# '..' after a link is the link target's parent: the file read is the file judged.
mkdir -p W/I/s/t
ln -s ../.. W/I/s/t/lnk
ln -s ../ W/I/s/t/lnk2
printf 'int zz(void) { return 9; }\n' >zz.c
printf 'int zz(void);\nint x(void) { return zz(); }\n' >qx.c
dylib W/libz2.dylib @loader_path/../libz2.dylib zz.c
dylib W/I/libq.dylib @loader_path/s/t/lnk/libq.dylib qx.c W/libz2.dylib
printf 'int x(void);\nint main(void) { return x(); }\n' >pq.c
"$CC" $FF -nodefaultlibs -o W/I/p pq.c W/I/libq.dylib libSystem.B.dylib
drv k0.tsv W/I/p
row "opts_confine_outside: a link then '..' control, unconfined, reads the outside file" k0.tsv @loader_path/../libz2.dylib found "W/I/s/t/lnk/../libz2.dylib" loader_path
drv k1.tsv --confine W/I W/I/p
row "opts_confine_outside: a link then '..' that lands outside is outside, its target present" k1.tsv @loader_path/../libz2.dylib outside - loader_path
dylib W/I/libz3.dylib @loader_path/../libz3.dylib zz.c
dylib W/I/s/x2.dylib @loader_path/s/t/lnk2/x2.dylib qx.c W/I/libz3.dylib
printf 'int x(void);\nint main(void) { return x(); }\n' >pq2.c
"$CC" $FF -nodefaultlibs -o W/I/p2 pq2.c W/I/s/x2.dylib libSystem.B.dylib
drv k2.tsv --confine W/I W/I/p2
row "opts_confine_outside: a link then '..' that stays inside is found" k2.tsv @loader_path/../libz3.dylib found "W/I/s/t/lnk2/../libz3.dylib" loader_path
ln -s "$T/W" Wl   # the confine spelled through a link, as a symlinked TMPDIR is
drv k3.tsv --confine "$T/Wl/I" "$T/Wl/I/p2"
row "opts_confine_outside: a confine spelled through a link still finds inside" k3.tsv @loader_path/../libz3.dylib found "$T/Wl/I/s/t/lnk2/../libz3.dylib" loader_path
# A link out of the confine ends the walk: a host link beyond it that leads back in changes nothing.
mkdir -p W/O W/I/real
printf 'int x(void) { return 1; }\n' >rx.c
dylib W/I/real/libx.dylib @loader_path/l/d/libx.dylib rx.c
printf 'int x(void);\nint main(void) { return x(); }\n' >p3.c
"$CC" $FF -nodefaultlibs -o W/I/p3 p3.c W/I/real/libx.dylib libSystem.B.dylib
ln -s "$T/W/O" W/I/l
drv n0.tsv --confine W/I W/I/p3
row "opts_confine_outside: an absolute link out of the confine is outside" n0.tsv @loader_path/l/d/libx.dylib outside - loader_path
ln -s "$T/W/I/real" W/O/d
drv n1.tsv --confine W/I W/I/p3
row "opts_confine_outside: and the same with a host link beyond it leading back in" n1.tsv @loader_path/l/d/libx.dylib outside - loader_path
drv n2.tsv W/I/p3
row "opts_confine_outside: unconfined control reads through both links" n2.tsv @loader_path/l/d/libx.dylib found "W/I/l/d/libx.dylib" loader_path

# An absolute path off the system, no root: a host read, so confined; free of a confine it is missing.
dylib stash/libabs.dylib /opt/drydock-test-absent/libabs.dylib x.c
printf 'int x(void);\nint main(void) { return x(); }\n' >pa.c
"$CC" $FF -nodefaultlibs -o A/bin/pa pa.c stash/libabs.dylib libSystem.B.dylib
drv a0.tsv A/bin/pa
row "opts_confine_outside: an absolute non-system path, no confine, is missing" a0.tsv /opt/drydock-test-absent/libabs.dylib missing - absolute
drv a1.tsv --confine A A/bin/pa
row "opts_confine_outside: an absolute non-system path under a confine is outside" a1.tsv /opt/drydock-test-absent/libabs.dylib outside - absolute

# An @rpath whose only candidate leaves the confine is outside.
dylib B/libr.dylib @rpath/libr.dylib x.c
printf 'int x(void);\nint main(void) { return x(); }\n' >pr.c
"$CC" $FF -nodefaultlibs -o A/bin/pr pr.c B/libr.dylib -rpath @loader_path/../../B libSystem.B.dylib
drv r2.tsv A/bin/pr
row "opts_confine_outside: an @rpath control finds it" r2.tsv @rpath/libr.dylib found "A/bin/../../B/libr.dylib" "rpath:@loader_path/../../B"
drv r3.tsv --confine A A/bin/pr
row "opts_confine_outside: an @rpath whose only candidate leaves the confine is outside" r3.tsv @rpath/libr.dylib outside - -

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
grep -qF "outside its confine" e2.tsv.err && ok "opts_exec_file: an executable outside its confine is noted on stderr" \
    || bad "opts_exec_file: the note" "$(cat e2.tsv.err)"
drv e3.tsv jni.dylib
row "opts_exec_file: default control is missing" e3.tsv "$JN" missing - executable_path

# the executable's LC_RPATHs end the @rpath search, as dyld's do for a dlopen'd image (measured on 10.9.5:
# a bundle's @rpath load resolves through the main executable's LC_RPATH)
dylib J/lib/server/libjvm2.dylib @rpath/libjvm2.dylib jvm.c
"$CC" $FF -nodefaultlibs -o J/bin/java2 java.c -rpath @executable_path/../lib/server libSystem.B.dylib
printf 'int jvm(void);\nint jni2(void) { return jvm(); }\n' >jni2.c
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /opt/jni2.dylib -o jni2.dylib jni2.c J/lib/server/libjvm2.dylib libSystem.B.dylib
drv x1.tsv --exec "$T/J/bin/java2" --exec-confine J jni2.dylib
row "opts_exec_file: @rpath resolves through the executable's LC_RPATH" x1.tsv @rpath/libjvm2.dylib found "$T/J/bin/../lib/server/libjvm2.dylib" "rpath:@executable_path/../lib/server"
drv x2.tsv --exec unknown jni2.dylib
row "opts_exec_file: without the executable it is unknown-context" x2.tsv @rpath/libjvm2.dylib unknown-context - -
drv x3.tsv jni2.dylib
row "opts_exec_file: control, the default is missing" x3.tsv @rpath/libjvm2.dylib missing - -

# the executable's @loader_path LC_RPATH is read within exec_confine, not the loader's confine
dylib J/lib/server/libjvm3.dylib @rpath/libjvm3.dylib jvm.c
"$CC" $FF -nodefaultlibs -o J/bin/java3 java.c -rpath @loader_path/../lib/server libSystem.B.dylib
printf 'int jvm(void);\nint jni3(void) { return jvm(); }\n' >jni3.c
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /opt/jni3.dylib -o jni3.dylib jni3.c J/lib/server/libjvm3.dylib libSystem.B.dylib
drv x4.tsv --confine other --exec "$T/J/bin/java3" --exec-confine J jni3.dylib
row "opts_exec_file: the executable's @loader_path LC_RPATH is read within exec_confine" x4.tsv @rpath/libjvm3.dylib found "$T/J/bin/../lib/server/libjvm3.dylib" "rpath:@loader_path/../lib/server"

# no-slice must not beat unknown: the executable could have the library
mkdir -p nsl
printf 'int mf(void) { return 8; }\n' >mf.c
dylib stash/libm.dylib @rpath/libm.dylib mf.c
cp stash/libm.dylib nsl/libm.dylib   # made arm64's by its header (cputype CPU_TYPE_ARM64, cpusubtype ALL), as loads_test does
printf '\014\000\000\001\000\000\000\000' | dd of=nsl/libm.dylib bs=1 seek=4 conv=notrunc 2>/dev/null
printf 'int mf(void);\nint dm(void) { return mf(); }\n' >dm.c
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /opt/dm.dylib -o dm.dylib dm.c -rpath @loader_path/nsl \
    -rpath @executable_path/../lib stash/libm.dylib libSystem.B.dylib
drv m0.tsv dm.dylib
row "opts_exec_unknown: control, a no-slice candidate is no-slice" m0.tsv @rpath/libm.dylib no-slice "nsl/libm.dylib" "rpath:@loader_path/nsl"
drv m1.tsv --exec unknown dm.dylib
row "opts_exec_unknown: a no-slice candidate before an @executable_path one is unknown-context" m1.tsv @rpath/libm.dylib unknown-context - -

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
# opts_lookup: the input read by name through mld_opts.lookup, never from the host
# ============================================================================
# The images sit at host paths no name below spells; only the map ties a name to a file.
mkdir -p L E
printf 'int la(void) { return 1; }\n' >la.c
printf 'int lb(void) { return 2; }\n' >lb.c
printf 'int lr(void) { return 3; }\n' >lr.c
dylib stash/libb.dylib @loader_path/libb.dylib lb.c
printf 'int lb(void);\nint la(void) { return lb(); }\n' >la2.c
dylib L/m1 @loader_path/../lib/liba.dylib la2.c stash/libb.dylib
dylib L/m2 @loader_path/libb.dylib lb.c
for n in up cyc nos gone; do dylib "stash/lib$n.dylib" "@loader_path/../lib/$n.dylib" lr.c; done
dylib stash/librc.dylib @rpath/librc.dylib lr.c
dylib stash/librs.dylib @rpath/librs.dylib lr.c
dylib stash/libab.dylib /opt/drydock-test-absent/libab.dylib lr.c
cat >lx.c <<'EOF2'
int la(void); int lr(void);
int main(void) { return la() + lr(); }
EOF2
"$CC" $FF -nodefaultlibs -o L/m0 lx.c L/m1 stash/libup.dylib stash/libcyc.dylib stash/libnos.dylib stash/libgone.dylib \
    stash/librc.dylib stash/librs.dylib stash/libab.dylib -rpath @loader_path/../ra -rpath @loader_path/../rb libSystem.B.dylib
cat >map.tsv <<EOF2
/v/bin/x	found	$T/L/m0
/v/bin/../lib/liba.dylib	found	$T/L/m1
/v/bin/../lib/libb.dylib	found	$T/L/m2
/v/bin/../lib/up.dylib	outside	/v/lib/up
/v/bin/../lib/cyc.dylib	cycle	/v/lib/cyc
/v/bin/../lib/nos.dylib	noslice	-
/v/bin/../ra/librc.dylib	cycle	/v/ra
/v/bin/../rb/librc.dylib	outside	-
/v/bin/../rb/librs.dylib	found	$T/stash/librs.dylib
/opt/drydock-test-absent/libab.dylib	found	$T/L/m2
EOF2
drv l0.tsv --lookup map.tsv --root E /v/bin/x
[ "$drv_rc" -eq 0 ] && awk -F'\t' 'NR == 2' l0.tsv | grep -qxF "$(printf '0\t-\tentry\t-\t/v/bin/x\tfound\t-')" \
    && ok "opts_lookup: FILE itself is read through the lookup, its row path the name" || bad "opts_lookup: FILE" "exit $drv_rc: $(cat l0.tsv l0.tsv.err)"
row "opts_lookup: found, the row path the name asked" l0.tsv @loader_path/../lib/liba.dylib found /v/bin/../lib/liba.dylib loader_path
row "opts_lookup: beside a found image, by its name" l0.tsv @loader_path/libb.dylib found /v/bin/../lib/libb.dylib loader_path
row "opts_lookup: outside, the path where it stopped" l0.tsv @loader_path/../lib/up.dylib outside /v/lib/up loader_path
row "opts_lookup: cycle, the path of the link" l0.tsv @loader_path/../lib/cyc.dylib cycle /v/lib/cyc loader_path
row "opts_lookup: noslice" l0.tsv @loader_path/../lib/nos.dylib no-slice /v/bin/../lib/nos.dylib loader_path
row "opts_lookup: a name the lookup lacks is missing" l0.tsv @loader_path/../lib/gone.dylib missing - loader_path
row "opts_lookup: an @rpath with a cycle and an outside candidate is cycle, the cycle's path" l0.tsv @rpath/librc.dylib cycle /v/ra -
row "opts_lookup: an @rpath found through its second candidate" l0.tsv @rpath/librs.dylib found /v/bin/../rb/librs.dylib "rpath:@loader_path/../rb"
row "opts_lookup: an absolute name is read under root, never through the lookup" l0.tsv /opt/drydock-test-absent/libab.dylib missing - absolute
grep -q '^lookup /opt/' l0.tsv.err && bad "opts_lookup: absolute name asked of the lookup" "$(cat l0.tsv.err)" \
    || ok "opts_lookup: the lookup is never asked an absolute name"
drv l1.tsv --lookup map.tsv /v/bin/x
row "opts_lookup: without root, an absolute name off the system is outside" l1.tsv /opt/drydock-test-absent/libab.dylib outside - absolute
drv l2.tsv --lookup map.tsv --root E /v/bin/nonesuch
[ "$drv_rc" -eq 3 ] && grep -qF '/v/bin/nonesuch: cannot open or read' l2.tsv.err \
    && ok "opts_lookup: a FILE the lookup lacks is unreadable" || bad "opts_lookup: FILE missing" "exit $drv_rc: $(cat l2.tsv l2.tsv.err)"
drv l3.tsv --symbols --lookup map.tsv --root E /v/bin/x
symrow "opts_lookup: symbols through an outside load are unknown" l3.tsv _lr unknown
symrow "opts_lookup: symbols through a found load are not-floor" l3.tsv _la not-floor
# The executable's tree is the host's, read within exec_confine, never through the lookup: what is beside it too.
mkdir -p J/lib/s4
printf 'int d4(void) { return 4; }\n' >d4.c
dylib J/lib/s4/libd4.dylib @loader_path/libd4.dylib d4.c
printf 'int d4(void);\nint jvm(void) { return d4(); }\n' >jvm4.c
dylib J/lib/s4/libjvm4.dylib @executable_path/../lib/s4/libjvm4.dylib jvm4.c J/lib/s4/libd4.dylib
printf 'int jvm(void);\nint jni4(void) { return jvm(); }\n' >jni4.c
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /opt/jni4.dylib -o L/m4 jni4.c J/lib/s4/libjvm4.dylib libSystem.B.dylib
printf '/v/jni4.dylib\tfound\t%s\n' "$T/L/m4" >map4.tsv
drv l4.tsv --lookup map4.tsv --root E --exec "$T/J/bin/java" --exec-confine J /v/jni4.dylib
row "opts_lookup: --exec's tree is read from the host" l4.tsv @executable_path/../lib/s4/libjvm4.dylib found "$T/J/bin/../lib/s4/libjvm4.dylib" executable_path
row "opts_lookup: and what is beside an image found there" l4.tsv @loader_path/libd4.dylib found "$T/J/bin/../lib/s4/libd4.dylib" loader_path
grep -q "^lookup $T" l4.tsv.err && bad "opts_lookup: a host path asked of the lookup" "$(cat l4.tsv.err)" \
    || ok "opts_lookup: no host path is asked of the lookup"
# The executable a name of the input: read through the lookup, and what is beside it is the input's.
printf 'int lr(void);\nint lj(void) { return lr(); }\n' >lj.c
dylib stash/libex.dylib @executable_path/../lib/ex.dylib lr.c
dylib stash/libxr.dylib @rpath/libxr.dylib lr.c
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /opt/lj.dylib -o L/m6 lj.c stash/libex.dylib stash/libxr.dylib libSystem.B.dylib
"$CC" $FF -nodefaultlibs -o L/m7 java.c -rpath @loader_path/../xr libSystem.B.dylib
cat >map6.tsv <<EOF2
/v/lib/lj.dylib	found	$T/L/m6
/v/bin/java	found	$T/L/m7
/v/bin/../lib/ex.dylib	found	$T/stash/libex.dylib
/v/bin/../xr/libxr.dylib	found	$T/stash/libxr.dylib
EOF2
drv l6.tsv --lookup map6.tsv --root E --exec-name /v/bin/java /v/lib/lj.dylib
row "opts_lookup: an executable of the input, @executable_path beside it by name" l6.tsv @executable_path/../lib/ex.dylib found /v/bin/../lib/ex.dylib executable_path
row "opts_lookup: and its @loader_path LC_RPATH by name" l6.tsv @rpath/libxr.dylib found /v/bin/../xr/libxr.dylib "rpath:@loader_path/../xr"
# cxx-runtimes of one root named through the lookup
printf 'int cx(void) { return 5; }\n' >cx.c
dylib stash/libcxx.dylib /usr/lib/libc++.1.dylib cx.c
printf 'int cx(void);\nint main(void) { return cx(); }\n' >cxm.c
"$CC" $FF -nodefaultlibs -o L/m5 cxm.c stash/libcxx.dylib libSystem.B.dylib
printf '/v/app/x\tfound\t%s\n' "$T/L/m5" >map5.tsv
drv l5.tsv --cxx --lookup map5.tsv --root E /v/app/x
[ "$drv_rc" -eq 0 ] && grep -qxF "$(printf '/v/app/x\texecutable\tlibc++\t/usr/lib/libc++.1.dylib\t/usr/lib/libc++.1.dylib\tno\t/v/app/x')" l5.tsv \
    && ok "opts_lookup: cxx-runtimes of a root named through the lookup" || bad "opts_lookup: cxx" "exit $drv_rc: $(cat l5.tsv l5.tsv.err)"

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
kill "$catpid" 2>/dev/null || true
wait "$catpid" 2>/dev/null || true
[ "$drv_rc" -eq 0 ] && [ -s r0.tsv ] && cmp -s r0.tsv r1.tsv \
    && ok "symbols_reads_once: a fifo gives the plain file's rows" \
    || bad "symbols_reads_once" "exit $drv_rc: $(cat r0.tsv r1.tsv r1.tsv.err)"

# ============================================================================
# a device is refused, not read to its end
# ============================================================================
for dev in /dev/zero /dev/null; do
for mode in "" --symbols; do
    zrc=0
    ( ulimit -v 2000000 2>/dev/null || true
      exec "$DRV" --floor "$FLOOR" --exports "$EXPORTS" $mode $dev ) >z.out 2>z.err &
    zpid=$!
    ( sleep 3; kill -9 "$zpid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
    zguard=$!
    wait "$zpid" || zrc=$?
    kill "$zguard" 2>/dev/null || true
    [ "$zrc" -eq 3 ] && grep -qF "cannot open or read" z.err \
        && ok "device_refused${mode:+: $mode}: $dev is refused" \
        || bad "device_refused${mode:+: $mode}: $dev" "exit $zrc: $(cat z.err)"
done
done

reached_end=1
echo "loads_opts_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: loads_opts_test.sh'
