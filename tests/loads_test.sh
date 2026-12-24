#!/bin/sh
# platform: host-agnostic -- Mach-O fixtures built with clang22 and ld64.lld; drydock-macho-rewrite reads them, nothing else runs
# tests/loads_test.sh -- the `loads` verb: a program's dylib loads, resolved as
# 10.9's dyld would, with system paths read from a floor table, never the host.
#
# Every expectation is an exact TSV row, read by column name.
set -eu
BIN="${1:?usage: loads_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
[ -x "$DMR" ] || { echo "loads_test: $DMR not found" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/lib/toolchain.sh"
FF="-mmacosx-version-min=10.9"
FLOOR="$ROOT/tests/data/loads/floor-mini.tsv"
T=$(mktemp -d "${TMPDIR:-/tmp}/loads_test.XXXXXX")
T=$(cd "$T" && pwd -P)

fails=0
ok()   { echo "PASS $1"; }
bad()  { echo "FAIL $1: $2"; fails=$((fails + 1)); }
reached_end=0
passed=
trap 'rc=$?; rm -rf "$T"; if [ "$reached_end" -eq 0 ]; then
    echo "loads_test: FATAL -- aborted early (exit $rc); everything after the last PASS/FAIL line never ran" >&2
fi; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT

# loads OUT ARG... -- run `loads`, stdout to OUT; sets loads_rc.
loads() {
    loads_out=$1; shift
    loads_rc=0
    "$DMR" loads "$@" >"$loads_out" 2>"$loads_out.err" || loads_rc=$?
}
# row OUT INSTALL_NAME -- that row's columns, in header order, TAB-separated
# (the header names the columns, so a reorder fails here, not silently).
row() {
    awk -F'\t' -v n="$2" '
        NR == 1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
        $c["install_name"] == n {
            print $c["depth"] "\t" $c["loader"] "\t" $c["kind"] "\t" $c["install_name"] "\t" \
                  $c["path"] "\t" $c["status"] "\t" $c["via"] }' "$1"
}
# expect NAME OUT INSTALL_NAME DEPTH LOADER KIND PATH STATUS VIA
expect() {
    want=$(printf '%s\t%s\t%s\t%s\t%s\t%s\t%s' "$4" "$5" "$6" "$3" "$7" "$8" "$9")
    got=$(row "$2" "$3")
    [ "$got" = "$want" ] && ok "$1" || bad "$1" "wanted [$want], got [$got]; all: $(cat "$2" "$2.err")"
}
# names OUT -- the install_name column, in row order, minus /usr/lib's, space-separated.
names() {
    awk -F'\t' 'NR == 1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
                $c["install_name"] !~ /^\/usr\/lib\// { printf "%s ", $c["install_name"] }' "$1"
}

R="$T/root"
mkdir -p "$R/bin" "$R/lib/x1" "$R/lib/x2" "$T/stubs" "$T/sys/usr/lib"
cd "$T"
lib() { # NAME INSTALL_NAME [LINK ARGS...]
    n=$1 id=$2; shift 2
    printf 'int %s(void) { return 1; }\n' "$(basename "$n" .dylib | sed 's/^lib//')" >"$T/$(basename "$n").c"
    "$CC" $FF -dynamiclib -install_name "$id" -o "$n" "$T/$(basename "$n").c" "$@"
}
caller() { # SOURCE FUNC... -- a C file calling every FUNC
    { for f in "$@"; do [ "$f" = "$1" ] || printf 'int %s(void);\n' "$f"; done
      printf 'int main(void) { return 0'
      for f in "$@"; do [ "$f" = "$1" ] || printf ' + %s()' "$f"; done
      printf '; }\n'; } >"$1"
}

# ============================================================================
# @executable_path, @rpath (through an @loader_path rpath), @loader_path
# ============================================================================
lib "$R/lib/libc.dylib" @loader_path/libc.dylib
printf 'int c(void); int a(void) { return c(); }\n' >"$T/a.c"
"$CC" $FF -dynamiclib -install_name @executable_path/../lib/liba.dylib -o "$R/lib/liba.dylib" "$T/a.c" "$R/lib/libc.dylib"
lib "$R/lib/libb.dylib" @rpath/libb.dylib
caller "$T/e1.c" a b
"$CC" $FF -o "$R/bin/e1" "$T/e1.c" "$R/lib/liba.dylib" "$R/lib/libb.dylib" -Wl,-rpath,@loader_path/../lib
loads "$T/e1.tsv" --floor "$FLOOR" "$R/bin/e1"
[ "$loads_rc" -eq 0 ] && ok "paths: exit 0" || bad "paths: exit" "$loads_rc: $(cat "$T/e1.tsv.err")"
[ "$(head -1 "$T/e1.tsv")" = "$(printf 'depth\tloader\tkind\tinstall_name\tpath\tstatus\tvia')" ] \
    && ok "header row" || bad "header row" "$(head -1 "$T/e1.tsv")"
[ "$(sed -n 2p "$T/e1.tsv")" = "$(printf '0\t-\tentry\t-\t%s\tfound\t-' "$R/bin/e1")" ] \
    && ok "row 0 is FILE itself" || bad "row 0" "$(sed -n 2p "$T/e1.tsv")"
expect "@executable_path" "$T/e1.tsv" @executable_path/../lib/liba.dylib \
    1 "$R/bin/e1" load "$R/bin/../lib/liba.dylib" found executable_path
expect "@rpath through an @loader_path rpath" "$T/e1.tsv" @rpath/libb.dylib \
    1 "$R/bin/e1" load "$R/bin/../lib/libb.dylib" found rpath:@loader_path/../lib
expect "@loader_path, from liba" "$T/e1.tsv" @loader_path/libc.dylib \
    2 "$R/bin/../lib/liba.dylib" load "$R/bin/../lib/libc.dylib" found loader_path
expect "libSystem from the floor" "$T/e1.tsv" /usr/lib/libSystem.B.dylib \
    1 "$R/bin/e1" load /usr/lib/libSystem.B.dylib floor absolute

# ============================================================================
# order: an image's direct dependents, then each one's own, depth first
# ============================================================================
lib "$R/lib/libd.dylib" @rpath/libd.dylib
caller "$T/e2.c" a d
"$CC" $FF -o "$R/bin/e2" "$T/e2.c" "$R/lib/liba.dylib" "$R/lib/libd.dylib" -Wl,-rpath,@loader_path/../lib
loads "$T/e2.tsv" --floor "$FLOOR" "$R/bin/e2"
want="- @executable_path/../lib/liba.dylib @rpath/libd.dylib @loader_path/libc.dylib "
[ "$(names "$T/e2.tsv")" = "$want" ] && ok "order: exe, liba, libd, libc" \
    || bad "order" "wanted [$want], got [$(names "$T/e2.tsv")]"

# ============================================================================
# a weak load that is absent: missing, not an error
# ============================================================================
lib "$R/lib/libgone.dylib" @rpath/libgone.dylib
caller "$T/e3.c" gone
"$CC" $FF -o "$R/bin/e3" "$T/e3.c" -Wl,-weak_library,"$R/lib/libgone.dylib" -Wl,-rpath,@loader_path/../lib
rm "$R/lib/libgone.dylib"
loads "$T/e3.tsv" --floor "$FLOOR" "$R/bin/e3"
[ "$loads_rc" -eq 0 ] && ok "weak missing: exit 0" || bad "weak missing: exit" "$loads_rc: $(cat "$T/e3.tsv.err")"
expect "weak missing: status missing" "$T/e3.tsv" @rpath/libgone.dylib 1 "$R/bin/e3" weak - missing -

# ============================================================================
# re-export and upward: both followed
# ============================================================================
lib "$R/lib/libe.dylib" @loader_path/libe.dylib
printf 'int e(void); int re(void) { return e(); }\n' >"$T/re.c"
"$CC" $FF -dynamiclib -install_name @loader_path/libre.dylib -o "$R/lib/libre.dylib" "$T/re.c" "$R/lib/libe.dylib"
printf 'int re(void); int r(void) { return re(); }\n' >"$T/r.c"
"$CC" $FF -dynamiclib -install_name @rpath/libr.dylib -o "$R/lib/libr.dylib" "$T/r.c" \
    -Wl,-reexport_library,"$R/lib/libre.dylib"
printf 'int c(void); int up(void) { return c(); }\n' >"$T/up.c"
"$CC" $FF -dynamiclib -install_name @rpath/libup.dylib -o "$R/lib/libup.dylib" "$T/up.c" "$R/lib/libc.dylib"
caller "$T/e4.c" re up
# ld64.lld ignores -upward_library; the load is linked plain and retyped.
"$CC" $FF -o "$T/e4.load" "$T/e4.c" "$R/lib/libr.dylib" "$R/lib/libup.dylib" -Wl,-rpath,@loader_path/../lib
printf 'dylib retype @rpath/libup.dylib upward\n' | "$DMR" "$T/e4.load" "$R/bin/e4" 2>"$T/e4.retype.err" \
    || bad "upward fixture" "$(cat "$T/e4.retype.err")"
loads "$T/e4.tsv" --floor "$FLOOR" "$R/bin/e4"
expect "reexport: kind reexport" "$T/e4.tsv" @loader_path/libre.dylib \
    2 "$R/bin/../lib/libr.dylib" reexport "$R/bin/../lib/libre.dylib" found loader_path
expect "reexport: followed" "$T/e4.tsv" @loader_path/libe.dylib \
    3 "$R/bin/../lib/libre.dylib" load "$R/bin/../lib/libe.dylib" found loader_path
expect "upward: kind upward" "$T/e4.tsv" @rpath/libup.dylib \
    1 "$R/bin/e4" upward "$R/bin/../lib/libup.dylib" found rpath:@loader_path/../lib
expect "upward: followed" "$T/e4.tsv" @loader_path/libc.dylib \
    2 "$R/bin/../lib/libup.dylib" load "$R/bin/../lib/libc.dylib" found loader_path

# ============================================================================
# system paths: the floor without --root, the root's copy with it
# ============================================================================
printf 'int libcxx(void) { return 1; }\n' >"$T/cxx.c"
"$CC" $FF -dynamiclib -install_name /usr/lib/libc++.1.dylib -o "$T/stubs/libc++.1.dylib" "$T/cxx.c"
lib "$T/stubs/libnothere.dylib" /usr/lib/libnothere.dylib
caller "$T/e5.c" libcxx nothere
"$CC" $FF -o "$R/bin/e5" "$T/e5.c" "$T/stubs/libc++.1.dylib" "$T/stubs/libnothere.dylib"
loads "$T/e5.tsv" --floor "$FLOOR" "$R/bin/e5"
[ "$loads_rc" -eq 0 ] && ok "system: exit 0" || bad "system: exit" "$loads_rc: $(cat "$T/e5.tsv.err")"
expect "system: libc++ from the floor" "$T/e5.tsv" /usr/lib/libc++.1.dylib \
    1 "$R/bin/e5" load /usr/lib/libc++.1.dylib floor absolute
expect "system: libc++'s libc++abi load, from the floor" "$T/e5.tsv" /usr/lib/libc++abi.dylib \
    2 /usr/lib/libc++.1.dylib load /usr/lib/libc++abi.dylib floor absolute
expect "system: in neither root nor floor" "$T/e5.tsv" /usr/lib/libnothere.dylib \
    1 "$R/bin/e5" load - unresolved absolute
cxx=$(awk -F'\t' 'NR > 1 && $4 == "/usr/lib/libc++.1.dylib" { print NR }' "$T/e5.tsv")
abi=$(awk -F'\t' 'NR > 1 && $4 == "/usr/lib/libc++abi.dylib" { print NR }' "$T/e5.tsv")
[ -n "$cxx" ] && [ -n "$abi" ] && [ "$abi" -gt "$cxx" ] && ok "system: the libc++abi row follows libc++'s" \
    || bad "system: order" "libc++ at row ${cxx:-none}, libc++abi at ${abi:-none}"
cp "$T/stubs/libc++.1.dylib" "$T/sys/usr/lib/libc++.1.dylib"
loads "$T/e5r.tsv" --root "$T/sys" --floor "$FLOOR" "$R/bin/e5"
expect "system: --root's copy" "$T/e5r.tsv" /usr/lib/libc++.1.dylib \
    1 "$R/bin/e5" load "$T/sys/usr/lib/libc++.1.dylib" found absolute
"$CC" $FF -dynamiclib -install_name /usr/lib/libc++.dylib -o "$T/stubs/libc++.dylib" "$T/cxx.c"
caller "$T/e5a.c" libcxx
"$CC" $FF -o "$R/bin/e5a" "$T/e5a.c" "$T/stubs/libc++.dylib"
loads "$T/e5a.tsv" --floor "$FLOOR" "$R/bin/e5a"
expect "system: a floor alias names its target" "$T/e5a.tsv" /usr/lib/libc++.1.dylib \
    1 "$R/bin/e5a" load /usr/lib/libc++.1.dylib floor absolute

# A root so deep that a path under it would pass PATH_MAX: an absent directory makes the path absent, not too long.
DEEP=$T/deep
while [ ${#DEEP} -lt 930 ]; do DEEP=$DEEP/dddddddddddddddddddddddddddddddddddddddddddddddddddddddd; done
DEEP=$DEEP/$(awk -v n=$((1010 - ${#DEEP})) 'BEGIN { while (n-- > 0) printf "e" }')
mkdir -p "$DEEP"
loads "$T/e5d.tsv" --root "$DEEP" --floor "$FLOOR" "$R/bin/e5"
[ "$loads_rc" -eq 0 ] && ok "system: a ${#DEEP}-byte empty --root, exit 0" || bad "system: deep root" "exit $loads_rc: $(cat "$T/e5d.tsv.err")"
expect "system: a deep empty --root falls to the floor" "$T/e5d.tsv" /usr/lib/libc++.1.dylib \
    1 "$R/bin/e5" load /usr/lib/libc++.1.dylib floor absolute

# A symlink under --root resolves under the root, never on the host.
mkdir -p "$T/lnk/usr/lib"
cp "$T/stubs/libc++.1.dylib" "$T/lnk/usr/lib/libc++.1.real.dylib"
ln -s /usr/lib/libc++.1.real.dylib "$T/lnk/usr/lib/libc++.1.dylib"
loads "$T/e5l.tsv" --root "$T/lnk" --floor "$FLOOR" "$R/bin/e5"
expect "symlink: an absolute link under --root is re-rooted" "$T/e5l.tsv" /usr/lib/libc++.1.dylib \
    1 "$R/bin/e5" load "$T/lnk/usr/lib/libc++.1.real.dylib" found absolute
mkdir -p "$T/lnkrel/usr/lib/real"
cp "$T/stubs/libc++.1.dylib" "$T/lnkrel/usr/lib/real/libc++.1.dylib"
ln -s ../lib/./real//libc++.1.dylib "$T/lnkrel/usr/lib/libc++.1.dylib"
loads "$T/e5rel.tsv" --root "$T/lnkrel" --floor "$FLOOR" "$R/bin/e5"
expect "symlink: a relative link under --root resolves beside it" "$T/e5rel.tsv" /usr/lib/libc++.1.dylib \
    1 "$R/bin/e5" load "$T/lnkrel/usr/lib/real/libc++.1.dylib" found absolute
mkdir -p "$T/lnkloop/usr/lib"
ln -s libc++.1.dylib "$T/lnkloop/usr/lib/libc++.1.dylib"
loads "$T/e5loop.tsv" --root "$T/lnkloop" --floor "$FLOOR" "$R/bin/e5"
[ "$loads_rc" -eq 3 ] && grep -q "symbolic links" "$T/e5loop.tsv.err" \
    && ok "symlink: a loop under --root exits 3, naming it" \
    || bad "symlink: loop" "exit $loads_rc: $(cat "$T/e5loop.tsv.err")"
mkdir -p "$T/lnkout/usr/lib"
ln -s ../../../../../../../../../../etc/hosts "$T/lnkout/usr/lib/libc++.1.dylib"
loads "$T/e5out.tsv" --root "$T/lnkout" --floor "$FLOOR" "$R/bin/e5"
[ "$loads_rc" -eq 3 ] && grep -q "outside" "$T/e5out.tsv.err" \
    && ok "symlink: a link that leaves --root exits 3, naming it" \
    || bad "symlink: escape" "exit $loads_rc: $(cat "$T/e5out.tsv.err")"

# A floor lookup reads a doubled slash as one, as the kernel does.
GL=/System/Library/Frameworks/OpenGL.framework/Versions/A/Libraries
lib "$T/stubs/libLLVMContainer.dylib" "$GL//libLLVMContainer.dylib"
caller "$T/e5g.c" LLVMContainer
"$CC" $FF -o "$R/bin/e5g" "$T/e5g.c" "$T/stubs/libLLVMContainer.dylib"
{ cat "$FLOOR"; printf 'image\t%s/libLLVMContainer.dylib\t%s/libLLVMContainer.dylib\tno\n' "$GL" "$GL"; } >"$T/floor-gl.tsv"
loads "$T/e5g.tsv" --floor "$T/floor-gl.tsv" "$R/bin/e5g"
expect "system: a load path with // finds its floor image" "$T/e5g.tsv" "$GL/libLLVMContainer.dylib" \
    1 "$R/bin/e5g" load "$GL/libLLVMContainer.dylib" floor absolute

# ============================================================================
# dedupe: first load wins, by install name
# ============================================================================
lib "$R/lib/x1/libx.dylib" @rpath/libx.dylib
lib "$R/lib/x2/libx.dylib" @rpath/libx.dylib
# A third libx where the exe's own rpath looks: the loader's rpaths come first.
lib "$R/lib/libx.dylib" @rpath/libx.dylib
printf 'int x(void); int a2(void) { return x(); }\n' >"$T/a2.c"
"$CC" $FF -dynamiclib -install_name @rpath/liba2.dylib -o "$R/lib/liba2.dylib" "$T/a2.c" "$R/lib/x1/libx.dylib" \
    -Wl,-rpath,@loader_path/x1
printf 'int x(void); int d2(void) { return x(); }\n' >"$T/d2.c"
"$CC" $FF -dynamiclib -install_name @rpath/libd2.dylib -o "$R/lib/libd2.dylib" "$T/d2.c" "$R/lib/x2/libx.dylib" \
    -Wl,-rpath,@loader_path/x2
caller "$T/e6.c" a2 d2
"$CC" $FF -o "$R/bin/e6" "$T/e6.c" "$R/lib/liba2.dylib" "$R/lib/libd2.dylib" -Wl,-rpath,@loader_path/../lib
loads "$T/e6.tsv" --floor "$FLOOR" "$R/bin/e6"
n=$(row "$T/e6.tsv" @rpath/libx.dylib | wc -l | tr -d ' ')
[ "$n" = 1 ] && ok "dedupe: one libx row" || bad "dedupe: rows" "$n libx rows: $(cat "$T/e6.tsv")"
expect "dedupe: the one liba2's rpath finds" "$T/e6.tsv" @rpath/libx.dylib \
    2 "$R/bin/../lib/liba2.dylib" load "$R/bin/../lib/x1/libx.dylib" found rpath:@loader_path/x1

# ============================================================================
# a dependency with no x86_64 slice
# ============================================================================
lib "$R/lib/libarm.dylib" "$R/lib/libarm.dylib"
caller "$T/e7.c" arm
"$CC" $FF -o "$R/bin/e7" "$T/e7.c" "$R/lib/libarm.dylib"
if printf 'int arm(void) { return 1; }\n' >"$T/arm.c" &&
   "$CC_ARM64" -dynamiclib -install_name "$R/lib/libarm.dylib" -o "$T/libarm64.dylib" "$T/arm.c" 2>/dev/null; then
    cp "$T/libarm64.dylib" "$R/lib/libarm.dylib"
    echo "no-slice: arm64 dylib built by $CC_ARM64"
else
    # No arm64 target in this clang22: the x86_64 dylib's header is made
    # arm64's (cputype CPU_TYPE_ARM64, cpusubtype ALL).
    printf '\014\000\000\001\000\000\000\000' | dd of="$R/lib/libarm.dylib" bs=1 seek=4 conv=notrunc 2>/dev/null
    echo "no-slice: $CC_ARM64 cannot build arm64; the x86_64 dylib's cputype is rewritten to arm64"
fi
loads "$T/e7.tsv" --floor "$FLOOR" "$R/bin/e7"
[ "$loads_rc" -eq 0 ] && ok "no-slice: exit 0" || bad "no-slice: exit" "$loads_rc: $(cat "$T/e7.tsv.err")"
expect "no-slice" "$T/e7.tsv" "$R/lib/libarm.dylib" 1 "$R/bin/e7" load "$R/lib/libarm.dylib" no-slice absolute

# ============================================================================
# cxx-runtimes: at most one libc++abi with machinery per process root
# ============================================================================
# cxx OUT ARG... -- run `cxx-runtimes`, stdout to OUT; sets cxx_rc.
cxx() {
    cxx_out=$1; shift
    cxx_rc=0
    "$DMR" cxx-runtimes "$@" >"$cxx_out" 2>"$cxx_out.err" || cxx_rc=$?
}
# crow OUT ENTRY INSTALL_NAME -- root_kind, role, path, machinery and loaded_by of
# each row for that root and image, one per line, by column name.
crow() {
    awk -F'\t' -v e="$2" -v n="$3" '
        NR == 1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
        $c["entry"] == e && $c["install_name"] == n {
            print $c["root_kind"] "\t" $c["role"] "\t" $c["path"] "\t" $c["machinery"] "\t" $c["loaded_by"] }' "$1"
}
# cexpect NAME OUT ENTRY INSTALL_NAME ROOT_KIND ROLE PATH MACHINERY LOADED_BY
cexpect() {
    want=$(printf '%s\t%s\t%s\t%s\t%s' "$5" "$6" "$7" "$8" "$9")
    got=$(crow "$2" "$3" "$4")
    [ "$got" = "$want" ] && ok "$1" || bad "$1" "wanted [$want], got [$got]; all: $(cat "$2" "$2.err")"
}
X="$T/cxx"
mkdir -p "$X/lib" "$X/bin" "$X/stubs"
printf 'int abi(void) { return 1; }\n' >"$T/abi.c"
"$CC" $FF -dynamiclib -install_name /usr/lib/libc++abi.dylib -o "$X/stubs/libc++abi.dylib" "$T/abi.c"
printf 'int fnd(void) { return 1; }\n' >"$T/fnd.c"
"$CC" $FF -dynamiclib -install_name /System/Library/Frameworks/Foundation.framework/Versions/C/Foundation \
    -o "$X/stubs/Foundation" "$T/fnd.c"
printf 'int objc(void) { return 1; }\n' >"$T/objc.c"
"$CC" $FF -dynamiclib -install_name /usr/lib/libobjc.A.dylib -o "$X/stubs/libobjc.A.dylib" "$T/objc.c"
# The shim: a libc++abi with no machinery of its own, re-exporting the floor's
# (ld64.lld drops a re-export nothing calls into).
printf 'int abi(void); int shim(void) { return abi(); }\n' >"$T/shim.c"
"$CC" $FF -dynamiclib -install_name @rpath/libc++abi.1.dylib -o "$X/lib/libc++abi.1.dylib" "$T/shim.c" \
    -Wl,-reexport_library,"$X/stubs/libc++abi.dylib"
printf 'int shim(void); int ourcxx(void) { return shim(); }\n' >"$T/ourcxx.c"
"$CC" $FF -dynamiclib -install_name @rpath/libc++.1.dylib -o "$X/lib/libc++.1.dylib" "$T/ourcxx.c" \
    "$X/lib/libc++abi.1.dylib"
"$OTOOL" -l "$X/lib/libc++abi.1.dylib" | grep -A2 LC_REEXPORT_DYLIB | grep -q 'name /usr/lib/libc++abi.dylib ' \
    && ok "cxx-runtimes: the shim re-exports /usr/lib/libc++abi.dylib (precondition)" \
    || bad "cxx-runtimes: precondition" "the shim does not re-export it: $("$OTOOL" -L "$X/lib/libc++abi.1.dylib")"
printf 'void *__cxa_throw(void) { return 0; }\n' >"$T/thrower.c"
"$CC" $FF -dynamiclib -install_name @rpath/libthrower.dylib -o "$X/lib/libthrower.dylib" "$T/thrower.c"
"$NM" -gU "$X/lib/libthrower.dylib" | grep -q ' ___cxa_throw$' \
    && ok "cxx-runtimes: libthrower defines ___cxa_throw (precondition)" \
    || bad "cxx-runtimes: precondition" "libthrower lacks ___cxa_throw: $("$NM" -gU "$X/lib/libthrower.dylib")"
caller "$T/c1.c" ourcxx fnd
"$CC" $FF -o "$X/bin/c1" "$T/c1.c" "$X/lib/libc++.1.dylib" "$X/stubs/Foundation" -Wl,-rpath,@loader_path/../lib
cxx "$T/c1.tsv" --floor "$FLOOR" "$X/bin/c1"
[ "$cxx_rc" -eq 0 ] && ok "cxx-runtimes: one libc++abi with machinery exits 0" \
    || bad "cxx-runtimes: one abi" "exit $cxx_rc: $(cat "$T/c1.tsv" "$T/c1.tsv.err")"
[ "$(head -1 "$T/c1.tsv")" = "$(printf 'entry\troot_kind\trole\tinstall_name\tpath\tmachinery\tloaded_by')" ] \
    && ok "cxx-runtimes: header row" || bad "cxx-runtimes: header" "$(head -1 "$T/c1.tsv")"
cexpect "cxx-runtimes: the product's libc++" "$T/c1.tsv" "$X/bin/c1" @rpath/libc++.1.dylib \
    executable libc++ "$X/bin/../lib/libc++.1.dylib" no "$X/bin/c1"
cexpect "cxx-runtimes: the floor's libc++, through Foundation and libobjc" "$T/c1.tsv" "$X/bin/c1" \
    /usr/lib/libc++.1.dylib executable libc++ /usr/lib/libc++.1.dylib no /usr/lib/libobjc.A.dylib
cexpect "cxx-runtimes: the shim is re-export-only" "$T/c1.tsv" "$X/bin/c1" @rpath/libc++abi.1.dylib \
    executable libc++abi "$X/bin/../lib/libc++abi.1.dylib" re-export-only "$X/bin/../lib/libc++.1.dylib"
cexpect "cxx-runtimes: the floor's libc++abi has machinery" "$T/c1.tsv" "$X/bin/c1" /usr/lib/libc++abi.dylib \
    executable libc++abi /usr/lib/libc++abi.dylib yes "$X/bin/../lib/libc++abi.1.dylib"
n=$(awk 'END { print NR - 1 }' "$T/c1.tsv")
[ "$n" = 4 ] && ok "cxx-runtimes: four rows, none for libobjc, Foundation or libSystem" \
    || bad "cxx-runtimes: row count" "$n rows: $(cat "$T/c1.tsv")"

caller "$T/c2.c" ourcxx fnd __cxa_throw
"$CC" $FF -o "$X/bin/c2" "$T/c2.c" "$X/lib/libc++.1.dylib" "$X/lib/libthrower.dylib" "$X/stubs/Foundation" \
    -Wl,-rpath,@loader_path/../lib
cxx "$T/c2.tsv" --floor "$FLOOR" "$X/bin/c2"
[ "$cxx_rc" -eq 1 ] && ok "cxx-runtimes: a second dylib with machinery exits 1" \
    || bad "cxx-runtimes: two abis" "exit $cxx_rc: $(cat "$T/c2.tsv" "$T/c2.tsv.err")"
cexpect "cxx-runtimes: a dylib with machinery is a libc++abi, whatever its name" "$T/c2.tsv" "$X/bin/c2" \
    @rpath/libthrower.dylib executable libc++abi "$X/bin/../lib/libthrower.dylib" yes "$X/bin/c2"
grep -q "$X/bin/c2" "$T/c2.tsv.err" && ok "cxx-runtimes: exit 1 names the root on stderr" \
    || bad "cxx-runtimes: exit 1 message" "$(cat "$T/c2.tsv.err")"

# static-abi: the C++ ABI runtime linked into the program itself.
printf 'int objc(void); void *__cxa_throw(void) { return 0; } int main(void) { return objc(); }\n' >"$T/c3.c"
"$CC" $FF -o "$X/bin/c3" "$T/c3.c" "$X/stubs/libobjc.A.dylib"
cxx "$T/c3.tsv" --floor "$FLOOR" "$X/bin/c3"
[ "$cxx_rc" -eq 1 ] && ok "cxx-runtimes: static-abi, a program with its own machinery beside libobjc's, exits 1" \
    || bad "cxx-runtimes: static-abi" "exit $cxx_rc: $(cat "$T/c3.tsv" "$T/c3.tsv.err")"
cexpect "cxx-runtimes: static-abi, the program's own row" "$T/c3.tsv" "$X/bin/c3" - \
    executable libc++abi "$X/bin/c3" yes -

# A floor image is a libc++abi by its name only: libsystem_c's ___cxa_atexit is not a C++ runtime.
{ cat "$FLOOR"
  printf 'dep\t/usr/lib/libSystem.B.dylib\treexport\t/usr/lib/system/libsystem_c.dylib\n'
  printf 'dep\t/usr/lib/libSystem.B.dylib\treexport\t/usr/lib/system/libunwind.dylib\n'
  printf 'image\t/usr/lib/system/libsystem_c.dylib\t/usr/lib/system/libsystem_c.dylib\tyes\n'
  printf 'image\t/usr/lib/system/libunwind.dylib\t/usr/lib/system/libunwind.dylib\tyes\n'; } >"$T/floor-libc.tsv"
caller "$T/c4.c" fnd
"$CC" $FF -o "$X/bin/c4" "$T/c4.c" "$X/stubs/Foundation"
loads "$T/c4.loads" --floor "$T/floor-libc.tsv" "$X/bin/c4"
expect "cxx-runtimes: the test floor's libsystem_c is reached (precondition)" "$T/c4.loads" \
    /usr/lib/system/libsystem_c.dylib 2 /usr/lib/libSystem.B.dylib reexport /usr/lib/system/libsystem_c.dylib floor absolute
cxx "$T/c4.tsv" --floor "$T/floor-libc.tsv" "$X/bin/c4"
[ "$cxx_rc" -eq 0 ] && ok "cxx-runtimes: a C program loading Foundation exits 0 though libsystem_c has machinery" \
    || bad "cxx-runtimes: floor machinery" "exit $cxx_rc: $(cat "$T/c4.tsv" "$T/c4.tsv.err")"
[ -z "$(crow "$T/c4.tsv" "$X/bin/c4" /usr/lib/system/libsystem_c.dylib)" ] \
    && ok "cxx-runtimes: libsystem_c has no row" || bad "cxx-runtimes: libsystem_c row" "$(cat "$T/c4.tsv")"
# So is a system image read from --root: a staged libsystem_c is no second runtime.
printf 'int atexit_stub(void) { return 0; } int __cxa_atexit(void) { return 0; }\n' >"$T/sysc.c"
mkdir -p "$X/sysroot/usr/lib/system"
"$CC" $FF -dynamiclib -install_name /usr/lib/system/libsystem_c.dylib -o "$X/sysroot/usr/lib/system/libsystem_c.dylib" "$T/sysc.c"
"$NM" -gU "$X/sysroot/usr/lib/system/libsystem_c.dylib" | grep -q ' ___cxa_atexit$' \
    && ok "cxx-runtimes: the staged libsystem_c defines ___cxa_atexit (precondition)" \
    || bad "cxx-runtimes: precondition" "no ___cxa_atexit: $("$NM" -gU "$X/sysroot/usr/lib/system/libsystem_c.dylib")"
caller "$T/c9.c" libcxx atexit_stub
"$CC" $FF -o "$X/bin/c9" "$T/c9.c" "$T/stubs/libc++.1.dylib" "$X/sysroot/usr/lib/system/libsystem_c.dylib"
cxx "$T/c9.tsv" --root "$X/sysroot" --floor "$FLOOR" "$X/bin/c9"
[ "$cxx_rc" -eq 0 ] && [ -z "$(crow "$T/c9.tsv" "$X/bin/c9" /usr/lib/system/libsystem_c.dylib)" ] \
    && ok "cxx-runtimes: a system libsystem_c with machinery, read from --root, has no row and exits 0" \
    || bad "cxx-runtimes: --root system machinery" "exit $cxx_rc: $(cat "$T/c9.tsv" "$T/c9.tsv.err")"

# A product dylib is not a system image because its id says so.
printf 'int vend(void) { return 1; } void *__cxa_throw(void) { return 0; }\n' >"$T/vend.c"
"$CC" $FF -dynamiclib -install_name @rpath/libvend.dylib -o "$X/stubs/libvend.dylib" "$T/vend.c"
"$CC" $FF -dynamiclib -install_name /usr/lib/libvend.dylib -o "$X/lib/libvend.dylib" "$T/vend.c"
caller "$T/c10.c" libcxx vend
"$CC" $FF -o "$X/bin/c10" "$T/c10.c" "$T/stubs/libc++.1.dylib" "$X/stubs/libvend.dylib" -Wl,-rpath,@loader_path/../lib
"$OTOOL" -L "$X/bin/c10" | grep -q '@rpath/libvend.dylib' && ok "cxx-runtimes: the product loads @rpath/libvend.dylib (precondition)" \
    || bad "cxx-runtimes: precondition" "$("$OTOOL" -L "$X/bin/c10")"
cxx "$T/c10.tsv" --floor "$FLOOR" "$X/bin/c10"
[ "$cxx_rc" -eq 1 ] && [ -n "$(awk -F'\t' 'NR > 1 && $0 ~ /libvend/ && $0 ~ /libc\+\+abi/' "$T/c10.tsv")" ] \
    && ok "cxx-runtimes: a product dylib claiming a /usr/lib id still counts, and exits 1" \
    || bad "cxx-runtimes: id is not location" "exit $cxx_rc: $(cat "$T/c10.tsv" "$T/c10.tsv.err")"

# DIR: an app's executable, a .plugin bundle, and a dylib nothing loads.
A="$T/prod/App.app/Contents"
mkdir -p "$A/MacOS" "$A/Frameworks" "$A/PlugIns/P.plugin/Contents/MacOS"
printf 'int libcxx(void); int used(void) { return libcxx(); }\n' >"$T/used.c"
"$CC" $FF -dynamiclib -install_name @rpath/libused.dylib -o "$A/Frameworks/libused.dylib" "$T/used.c" \
    "$T/stubs/libc++.1.dylib"
printf 'int libcxx(void); int unused(void) { return libcxx(); }\n' >"$T/unused.c"
"$CC" $FF -dynamiclib -install_name @rpath/libunused.dylib -o "$A/Frameworks/libunused.dylib" "$T/unused.c" \
    "$T/stubs/libc++.1.dylib"
caller "$T/app.c" used
"$CC" $FF -o "$A/MacOS/App" "$T/app.c" "$A/Frameworks/libused.dylib" -Wl,-rpath,@executable_path/../Frameworks
printf 'int libcxx(void); int plug(void) { return libcxx(); }\n' >"$T/plug.c"
"$CC" $FF -bundle -o "$A/PlugIns/P.plugin/Contents/MacOS/P" "$T/plug.c" "$T/stubs/libc++.1.dylib"
printf 'not a Mach-O\n' >"$A/Info.plist"
ln -s ../MacOS/App "$A/Frameworks/AppLink"
cxx "$T/dir.tsv" --floor "$FLOOR" "$T/prod"
[ "$cxx_rc" -eq 0 ] && ok "cxx-runtimes DIR: exit 0" || bad "cxx-runtimes DIR: exit" "$cxx_rc: $(cat "$T/dir.tsv" "$T/dir.tsv.err")"
cexpect "cxx-runtimes DIR: the app's executable" "$T/dir.tsv" "$A/MacOS/App" /usr/lib/libc++.1.dylib \
    executable libc++ /usr/lib/libc++.1.dylib no "$A/MacOS/../Frameworks/libused.dylib"
cexpect "cxx-runtimes DIR: the .plugin bundle" "$T/dir.tsv" "$A/PlugIns/P.plugin/Contents/MacOS/P" \
    /usr/lib/libc++.1.dylib bundle libc++ /usr/lib/libc++.1.dylib no "$A/PlugIns/P.plugin/Contents/MacOS/P"
cexpect "cxx-runtimes DIR: a dylib nothing loads" "$T/dir.tsv" "$A/Frameworks/libunused.dylib" \
    /usr/lib/libc++.1.dylib orphan-dylib libc++ /usr/lib/libc++.1.dylib no "$A/Frameworks/libunused.dylib"
[ -z "$(crow "$T/dir.tsv" "$A/Frameworks/libused.dylib" /usr/lib/libc++.1.dylib)" ] \
    && ok "cxx-runtimes DIR: a dylib the executable loads is not an orphan-dylib" \
    || bad "cxx-runtimes DIR: libused" "$(cat "$T/dir.tsv")"
[ -z "$(awk -F'\t' -v l="$A/Frameworks/AppLink" '$1 == l' "$T/dir.tsv")" ] \
    && ok "cxx-runtimes DIR: a symlink is not followed" || bad "cxx-runtimes DIR: symlink" "$(cat "$T/dir.tsv")"
# Files that begin 0xCAFEBABE but are not Mach-O: a Java class (its "nfat_arch"
# is its version, 52), and one whose one arch lies outside the file.
J="$T/prodj"
mkdir -p "$J/classes"
cp "$X/bin/c4" "$J/c4"
printf '\312\376\272\276\000\000\000\064\000\017\012\000\002\000\003' >"$J/classes/Main.class"
printf '\312\376\272\276\000\000\000\001\001\000\000\007\000\000\000\003\000\000\020\000\000\000\020\000\000\000\000\014' >"$J/classes/outside.bin"
# 52 "arches" inside the file, the first an x86_64 one too small to hold a header.
{ printf '\312\376\272\276\000\000\000\064\001\000\000\007\000\000\000\003\000\000\000\000\000\000\000\020\000\000\000\000'
  head -c 1100 /dev/zero; } >"$J/classes/Big.class"
cxx "$T/dirj.tsv" --floor "$FLOOR" "$J"
[ "$cxx_rc" -eq 0 ] && [ -n "$(crow "$T/dirj.tsv" "$J/c4" /usr/lib/libc++abi.dylib)" ] \
    && ok "cxx-runtimes DIR: Java classes and a fat header pointing outside the file are not Mach-O, and are skipped" \
    || bad "cxx-runtimes DIR: class file" "exit $cxx_rc: $(cat "$T/dirj.tsv" "$T/dirj.tsv.err")"
cxx "$T/classfile.tsv" --floor "$FLOOR" "$J/classes/Main.class"
[ "$cxx_rc" -eq 3 ] && ok "cxx-runtimes: a Java class named as FILE still exits 3" \
    || bad "cxx-runtimes: class FILE" "exit $cxx_rc: $(cat "$T/classfile.tsv.err")"
P="$A/PlugIns/P.plugin/Contents/MacOS/P"
cxx "$T/plug.tsv" --floor "$FLOOR" "$P"
cexpect "cxx-runtimes: a FILE that is a bundle is a bundle root" "$T/plug.tsv" "$P" /usr/lib/libc++.1.dylib \
    bundle libc++ /usr/lib/libc++.1.dylib no "$P"

# Loads that do not resolve.
lib "$R/lib/libgone2.dylib" @rpath/libgone2.dylib
caller "$T/c5.c" gone2
"$CC" $FF -o "$X/bin/c5" "$T/c5.c" "$R/lib/libgone2.dylib" -Wl,-rpath,@loader_path/../lib
rm "$R/lib/libgone2.dylib"
cxx "$T/c5.tsv" --floor "$FLOOR" "$X/bin/c5"
[ "$cxx_rc" -eq 3 ] && ok "cxx-runtimes: a non-system @rpath load that resolves nowhere exits 3" \
    || bad "cxx-runtimes: unresolved" "exit $cxx_rc: $(cat "$T/c5.tsv" "$T/c5.tsv.err")"
grep -q '@rpath/libgone2.dylib' "$T/c5.tsv.err" && ok "cxx-runtimes: the unresolved load is named" \
    || bad "cxx-runtimes: unresolved message" "$(cat "$T/c5.tsv.err")"
cxx "$T/c6.tsv" --floor "$FLOOR" "$R/bin/e3"
[ "$cxx_rc" -eq 0 ] && ok "cxx-runtimes: a weak load that resolves nowhere exits 0" \
    || bad "cxx-runtimes: weak missing" "exit $cxx_rc: $(cat "$T/c6.tsv" "$T/c6.tsv.err")"
cxx "$T/c7.tsv" --floor "$FLOOR" "$R/bin/e7"
[ "$cxx_rc" -eq 3 ] && ok "cxx-runtimes: a non-weak load with no x86_64 slice exits 3" \
    || bad "cxx-runtimes: no-slice" "exit $cxx_rc: $(cat "$T/c7.tsv" "$T/c7.tsv.err")"
lib "$X/stubs/libarm.dylib" "$R/lib/libarm.dylib"
"$CC" $FF -o "$X/bin/c8" "$T/e7.c" -Wl,-weak_library,"$X/stubs/libarm.dylib"
cxx "$T/c8.tsv" --floor "$FLOOR" "$X/bin/c8"
[ "$cxx_rc" -eq 0 ] && grep -q "$R/lib/libarm.dylib" "$T/c8.tsv.err" \
    && ok "cxx-runtimes: a weak load with no x86_64 slice is reported and exits 0" \
    || bad "cxx-runtimes: weak no-slice" "exit $cxx_rc: $(cat "$T/c8.tsv" "$T/c8.tsv.err")"
cxx "$T/cnone.tsv"
[ "$cxx_rc" -eq 2 ] && ok "cxx-runtimes with no FILE exits 2" || bad "cxx-runtimes: no FILE" "exit $cxx_rc"
cxx "$T/ctrunc.tsv" --floor "$FLOOR" "$T/nonexistent"
[ "$cxx_rc" -eq 3 ] && ok "cxx-runtimes: an unreadable FILE exits 3" || bad "cxx-runtimes: unreadable" "exit $cxx_rc"

# ============================================================================
# refusals and usage
# ============================================================================
head -c 100 "$R/bin/e1" >"$T/trunc"
loads "$T/trunc.tsv" --floor "$FLOOR" "$T/trunc"
[ "$loads_rc" -eq 3 ] && ok "a truncated FILE exits 3" || bad "truncated" "exit $loads_rc"
sed '1s/1$/2/' "$FLOOR" >"$T/floor2.tsv"
loads "$T/f2.tsv" --floor "$T/floor2.tsv" "$R/bin/e1"
[ "$loads_rc" -eq 3 ] && ok "a floor whose first line is 'drydock-floor 2' exits 3" \
    || bad "malformed floor" "exit $loads_rc"
loads "$T/none.tsv"
[ "$loads_rc" -eq 2 ] && ok "loads with no FILE exits 2" || bad "no FILE" "exit $loads_rc"

# ============================================================================
# drift: the machinery ERE is shipyard's, verbatim
# ============================================================================
mach="${SHIPYARD_SCRIPTS:-/usr/local/mavergreen/shipyard/share/cmake/MavericksShipyard/scripts}/cxxabi-machinery.txt"
ours=$(sed -n '/^#define MLD_MACHINERY_ERE /{s/^[^"]*"//; s/"[^"]*$//; p;}' "$ROOT/src/loads.c")
if [ ! -f "$mach" ]; then
    echo "SKIP drift: no $mach"
elif [ -n "$ours" ] && [ "$ours" = "$(cat "$mach")" ]; then
    ok "drift: MLD_MACHINERY_ERE is shipyard's cxxabi-machinery.txt"
else
    bad "drift" "src/loads.c has [$ours], shipyard has [$(cat "$mach")]"
fi

reached_end=1
echo "loads_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: loads_test.sh'
