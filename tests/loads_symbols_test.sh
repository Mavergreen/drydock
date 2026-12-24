#!/bin/sh
# platform: host-agnostic -- Mach-O fixtures built with clang22 and ld64.lld against hand-written floor and exports tables; nothing runs
# tests/loads_symbols_test.sh -- the `symbols` verb: each import of FILE's
# x86_64 slice against the exports table beside the floor table.
#
# Every expectation is an exact TSV row, read by column name.
set -eu
BIN="${1:?usage: loads_symbols_test.sh <bindir>}"
DMR="$BIN/drydock-macho-rewrite"
[ -x "$DMR" ] || { echo "loads_symbols_test: $DMR not found" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/lib/toolchain.sh"
FF="-mmacosx-version-min=10.9"
FX="$ROOT/tests/fixtures/loads"
T=$(mktemp -d "${TMPDIR:-/tmp}/loads_symbols_test.XXXXXX")
T=$(cd "$T" && pwd -P)

fails=0
ok()   { echo "PASS $1"; }
bad()  { echo "FAIL $1: $2"; fails=$((fails + 1)); }
reached_end=0
passed=
trap 'rc=$?; rm -rf "$T"; if [ "$reached_end" -eq 0 ]; then
    echo "loads_symbols_test: FATAL -- aborted early (exit $rc); everything after the last PASS/FAIL line never ran" >&2
fi; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT

# symbols OUT ARG... -- run `symbols`, stdout to OUT; sets sym_rc.
symbols() {
    sym_out=$1; shift
    sym_rc=0
    "$DMR" symbols "$@" >"$sym_out" 2>"$sym_out.err" || sym_rc=$?
}
# expect NAME OUT SYMBOL ARCH INSTALL_NAME WEAK STATUS -- SYMBOL's one row, by column name
expect() {
    want=$(printf '%s\t%s\t%s\t%s\t%s' "$4" "$5" "$3" "$6" "$7")
    got=$(awk -F'\t' -v s="$3" '
        NR == 1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
        $c["symbol"] == s { print $c["arch"] "\t" $c["install_name"] "\t" $c["symbol"] "\t" $c["weak"] "\t" $c["status"] }' "$2")
    [ "$got" = "$want" ] && ok "$1" || bad "$1" "wanted [$want], got [$got]; all: $(cat "$2" "$2.err")"
}
# refused NAME OUT WHY -- exit 3, stdout empty, WHY on stderr
refused() {
    if [ "$sym_rc" -eq 3 ] && [ ! -s "$2" ] && grep -qF -- "$3" "$2.err"; then ok "$1"
    else bad "$1" "exit $sym_rc, stdout [$(cat "$2")], stderr [$(cat "$2.err")], wanted [$3]"; fi
}

# The fixture: libSystem.B (stubbed here) supplies _printf, _clock_gettime,
# a weak import, and dyld_stub_binder; libz through its alias; libvend is
# not a system library; libabsent is a system library the floor lacks.
cd "$T"
cat >sys.c <<'EOF'
int printf(const char *f, ...) { return 0; }
int clock_gettime(int c, void *t) { return 0; }
int mavericks_absent(void) { return 0; }
void binder(void) __asm__("dyld_stub_binder");
void binder(void) {}
EOF
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /usr/lib/libSystem.B.dylib -o libSystem.B.dylib sys.c
printf 'const char *zlibVersion(void) { return 0; }\n' >z.c
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /usr/lib/libz.dylib -o libz.dylib z.c libSystem.B.dylib
printf 'int absent_strong(void) { return 0; }\nint absent_weak(void) { return 0; }\n' >absent.c
"$CC" $FF -nodefaultlibs -dynamiclib -install_name /usr/lib/libabsent.dylib -o libabsent.dylib absent.c libSystem.B.dylib
printf 'int vend(void) { return 1; }\n' >vend.c
"$CC" $FF -dynamiclib -install_name @rpath/libvend.dylib -o libvend.dylib vend.c
cat >s1.c <<'EOF'
int printf(const char *, ...);
int clock_gettime(int, void *);
extern int mavericks_absent(void) __attribute__((weak_import));
const char *zlibVersion(void);
int vend(void);
int absent_strong(void);
extern int absent_weak(void) __attribute__((weak_import));
int main(void) {
    printf("%s", zlibVersion());
    return clock_gettime(0, 0) + (mavericks_absent ? mavericks_absent() : 0) + vend() +
        absent_strong() + (absent_weak ? absent_weak() : 0);
}
EOF
"$CC" $FF -nodefaultlibs -o s1 s1.c libSystem.B.dylib libz.dylib libvend.dylib libabsent.dylib

mkdir tables
cp "$FX/floor.tsv" tables/floor.tsv
gzip -9n <"$FX/exports.tsv" >tables/exports.tsv.gz

# ============================================================================
# the statuses, with the exports table found beside the floor table
# ============================================================================
symbols s1.tsv --floor tables/floor.tsv s1
[ "$sym_rc" -eq 0 ] && ok "exit 0" || bad "exit" "$sym_rc: $(cat s1.tsv.err)"
[ "$(head -1 s1.tsv)" = "$(printf 'arch\tinstall_name\tsymbol\tweak\tstatus')" ] \
    && ok "header row" || bad "header row" "$(head -1 s1.tsv)"
expect symbols_reexport_chain s1.tsv _printf x86_64 /usr/lib/libSystem.B.dylib 0 present
expect "symbols_reexport_chain: dyld_stub_binder from libdyld" s1.tsv dyld_stub_binder x86_64 /usr/lib/libSystem.B.dylib 0 present
expect symbols_missing_strong s1.tsv _clock_gettime x86_64 /usr/lib/libSystem.B.dylib 0 missing
expect symbols_missing_weak s1.tsv _mavericks_absent x86_64 /usr/lib/libSystem.B.dylib 1 weak-missing
expect symbols_not_floor s1.tsv _vend x86_64 @rpath/libvend.dylib 0 not-floor
expect "symbols_alias: libz.dylib is libz.1.dylib" s1.tsv _zlibVersion x86_64 /usr/lib/libz.dylib 0 present
expect "symbols_absent_system: a system library the floor lacks, strong" s1.tsv _absent_strong x86_64 /usr/lib/libabsent.dylib 0 missing
expect "symbols_absent_system: a system library the floor lacks, weak" s1.tsv _absent_weak x86_64 /usr/lib/libabsent.dylib 1 weak-missing
# _mavericks_absent is bound in the bind and the lazy stream: one row.
[ "$(sed 1d s1.tsv | wc -l | tr -d ' ')" = 8 ] && ok "one row per (install_name, symbol)" \
    || bad "row count" "$(cat s1.tsv)"
[ ! -s s1.tsv.err ] && ok "nothing on stderr" || bad "stderr" "$(cat s1.tsv.err)"

# The same table uncompressed, named with --exports, gives the same rows.
symbols s1-plain.tsv --floor tables/floor.tsv --exports "$FX/exports.tsv" s1
[ "$sym_rc" -eq 0 ] && cmp -s s1.tsv s1-plain.tsv && ok "--exports, uncompressed: same rows" \
    || bad "--exports uncompressed" "exit $sym_rc: $(cat s1-plain.tsv s1-plain.tsv.err)"

# A re-export cycle (libsystem_kernel re-exports libSystem through an alias) ends:
# a symbol nothing exports is missing, not a hang. _clock_gettime above searched it.
expect "cycle: a re-export cycle ends" s1.tsv _clock_gettime x86_64 /usr/lib/libSystem.B.dylib 0 missing

# ============================================================================
# the exports table: absent, unreadable or malformed is exit 3
# ============================================================================
mkdir nogz
cp "$FX/floor.tsv" nogz/floor.tsv
symbols e.tsv --floor nogz/floor.tsv s1
refused "no exports.tsv.gz beside the floor: exit 3, naming it" e.tsv "no exports table nogz/exports.tsv.gz"

head -c 200 tables/exports.tsv.gz >trunc.gz
symbols e.tsv --floor tables/floor.tsv --exports trunc.gz s1
refused "a truncated .gz: exit 3" e.tsv "trunc.gz"
cp tables/exports.tsv.gz flip.gz
printf '\377' | dd of=flip.gz bs=1 seek=40 conv=notrunc 2>/dev/null
symbols e.tsv --floor tables/floor.tsv --exports flip.gz s1
refused "a corrupt .gz: exit 3" e.tsv "flip.gz"

# bad NAME WHY AWK -- the fixture table edited by AWK must be refused, saying WHY
bad_table() {
    awk -F'\t' -v OFS='\t' "$3" "$FX/exports.tsv" >m.tsv
    cmp -s m.tsv "$FX/exports.tsv" && { bad "$1" "the edit changed nothing"; return; }
    symbols e.tsv --floor tables/floor.tsv --exports m.tsv s1
    refused "$1" e.tsv "$2"
}
bad_table "header: exit 3" "the first line" 'NR == 1 { $0 = "drydock-exports\t2" } { print }'
bad_table "an image's COUNT is more than its rows" "count" '$2 == "/usr/lib/system/libsystem_c.dylib" && $1 == "image" { $3 = 4 } { print }'
bad_table "an image's COUNT is less than its rows" "count" '$2 == "/usr/lib/system/libsystem_c.dylib" && $1 == "image" { $3 = 2 } { print }'
bad_table "the last image's COUNT is more than its rows" "count" '$2 == "/usr/lib/system/libsystem_kernel.dylib" && $1 == "image" { $3 = 2 } { print }'
bad_table "a COUNT that is not a number" "count" '$1 == "image" && NR == 4 { $3 = "x" } { print }'
bad_table "a COUNT past any size" "count" '$1 == "image" && NR == 4 { $3 = "99999999999999999999999" } { print }'
bad_table "an export row before any image row" "image row" 'NR == 2 { print "export\t/usr/lib/libz.1.dylib\t_a\tregular\t0" } { print }'
bad_table "an export row for another image" "image row" '$3 == "_puts" { $2 = "/usr/lib/libz.1.dylib" } { print }'
bad_table "an export row of four fields" "five fields" '$3 == "_puts" { $0 = $1 OFS $2 OFS $3 OFS $4 } { print }'
bad_table "an export row of six fields" "five fields" '$3 == "_puts" { $6 = "x" } { print }'
bad_table "an empty field" "empty" '$3 == "_puts" { $4 = "" } { print }'
bad_table "an empty line" "unknown" '$3 == "_puts" { print "" } { print }'
bad_table "an unknown row kind" "unknown" '$3 == "_puts" { $1 = "exprot" } { print }'
bad_table "an image row twice" "twice" '{ print } $1 == "image" && $2 == "/usr/lib/libSystem.B.dylib" { print }'
bad_table "a floor image with no image row" "/usr/lib/libz.1.dylib" '$2 == "/usr/lib/libz.1.dylib" { next } { print }'
bad_table "an image row that is not a floor image" "/usr/lib/libnot.dylib" '{ print } NR == 3 { print "image\t/usr/lib/libnot.dylib\t0" }'
printf 'drydock-exports\t1\n\000\n' >m.tsv
symbols e.tsv --floor tables/floor.tsv --exports m.tsv s1
refused "a NUL byte" e.tsv "NUL"
: >m.tsv
symbols e.tsv --floor tables/floor.tsv --exports m.tsv s1
refused "an empty table" e.tsv "empty"
symbols e.tsv --floor tables/floor.tsv --exports "$T/no-such.tsv.gz" s1
refused "an absent --exports: exit 3" e.tsv "$T/no-such.tsv.gz"

# Without a final newline the last row still counts.
printf '%s' "$(cat "$FX/exports.tsv")" >nonl.tsv
symbols nonl.out --floor tables/floor.tsv --exports nonl.tsv s1
[ "$sym_rc" -eq 0 ] && cmp -s s1.tsv nonl.out && ok "no final newline: same rows" \
    || bad "no final newline" "exit $sym_rc: $(cat nonl.out nonl.out.err)"

# ============================================================================
# usage, and FILE
# ============================================================================
symbols u.tsv --floor tables/floor.tsv
[ "$sym_rc" -eq 2 ] && ok "no FILE exits 2" || bad "no FILE" "exit $sym_rc"
symbols u.tsv --floor tables/floor.tsv --exports
[ "$sym_rc" -eq 2 ] && ok "--exports without TABLE exits 2" || bad "--exports alone" "exit $sym_rc"
symbols u.tsv --floor tables/floor.tsv --bogus x s1
[ "$sym_rc" -eq 2 ] && ok "an unknown flag exits 2" || bad "unknown flag" "exit $sym_rc"
printf 'not a Mach-O\n' >notmacho
symbols u.tsv --floor tables/floor.tsv notmacho
[ "$sym_rc" -eq 3 ] && [ ! -s u.tsv ] && ok "FILE not a Mach-O: exit 3" || bad "not a Mach-O" "exit $sym_rc: $(cat u.tsv u.tsv.err)"
"$DMR" --capabilities | grep -qxF "verb symbols flags=--root,--floor,--exports" \
    && ok "capabilities: symbols flags" || bad "capabilities" "$("$DMR" --capabilities | grep '^verb')"

# ============================================================================
# symbols_real_floor: tests/fixture.macho against the committed 10.9.5 tables
# ============================================================================
symbols real.tsv --floor "$ROOT/reference/loads/floor.tsv" "$ROOT/tests/fixture.macho"
want=$(printf 'arch\tinstall_name\tsymbol\tweak\tstatus\nx86_64\t/usr/lib/libSystem.B.dylib\tdyld_stub_binder\t0\tpresent\nx86_64\t/usr/lib/libSystem.B.dylib\t_printf\t0\tpresent')
[ "$sym_rc" -eq 0 ] && [ "$(cat real.tsv)" = "$want" ] && [ ! -s real.tsv.err ] && ok "symbols_real_floor: every row present" \
    || bad "symbols_real_floor" "exit $sym_rc: $(cat real.tsv real.tsv.err)"

reached_end=1
echo "loads_symbols_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: loads_symbols_test.sh'
