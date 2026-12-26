#!/bin/sh
# platform: host-agnostic -- builds the fixtures with clang22, lld and its dsymutil, and parses the .dSYM; own-receipt
#           loads the pinned clang22's libclang, on a Mac and on Linux
# spec: src/objc/dwarf-info.h -- a .dSYM's compile units with their source's MD5, flags and line rows, and the row that
#       governs an address; what can't be read gives a unit no files, and what is in doubt is ambiguous.
# spec: src/objc/own-source.h, src/objc/main.c --own-source-receipt -- a unit is bound to a receipt when its one source file has a
#       receipt text's MD5 and its recorded command line compiles that text as own-receipt read it; the report names every
#       other unit, and with none bound the exit is 4.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC_UNITS_DRIVER:?names the built objc-units-driver (CTest sets it)}"
: "${DRYDOCK_OBJC_INLINE_DRIVER:?names the built objc-inline-driver (CTest sets it)}"
: "${DRYDOCK_OBJC_OWN_DRIVER:?names the built own-source-driver (CTest sets it)}"
D=$DRYDOCK_OBJC_UNITS_DRIVER
FX="$HERE/fixtures/own-source/units"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-own-source-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; [ ! -s "$T/err" ] || tail -5 "$T/err"; fails=$((fails + 1)); }
stop() { echo "FAIL: $*"; [ ! -s "$T/err" ] || tail -5 "$T/err"; exit 1; }
md5of() { if command -v md5sum >/dev/null 2>&1; then md5sum "$1" | cut -c1-32; else md5 -q "$1"; fi; }
TAB=$(printf '\t')

# driver OUTPUT ARG...: the driver under 60 seconds and a limit of memory, where the host enforces one, with what it
# frees overwritten; exit in $rc. platform: a sanitized driver reserves far more address space than the limit.
driver() {
  driver_out=$1; shift
  rc=0
  ( [ -n "${DRYDOCK_OBJC_UNITS_SANITIZED:-}" ] || ulimit -v 4000000 2>/dev/null || :
    MallocScribble=1 MALLOC_PERTURB_=85 exec perl -e 'alarm shift; exec @ARGV or die "$ARGV[0]: $!\n"' 60 "$D" "$@" ) >"$driver_out" 2>"$T/err" || rc=$?
}
# is CASE EXPECTED ACTUAL
is() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: '$3', want '$2'"; fi; }
# field N INDEX FILE: a field of the unit line at INDEX, its arch the first
field() { awk -F'\t' -v n="$1" -v i="$2" '$1 == "unit" && $3 == i { print $n; exit }' "$3"; }

# ---- what clang22, lld and dsymutil write ----------------------------------------------------------------------------

# obj DIR SOURCE FLAGS...: DIR/u.o of DIR/u.m, a copy of SOURCE, or its preprocessed text where SOURCE is -E:FILE
obj() {
  obj_dir=$T/$1 obj_src=$2; shift 2
  mkdir -p "$obj_dir"
  case $obj_src in
    -E:*) env -i PATH=/usr/bin:/bin "$CC" -E -P "$FX/${obj_src#-E:}" -o "$obj_dir/u.m" ;;
    *) cp "$FX/$obj_src" "$FX/twice.h" "$obj_dir/" && mv "$obj_dir/$obj_src" "$obj_dir/u.m" ;;
  esac && ( cd "$obj_dir" && env -i PATH=/usr/bin:/bin "$CC" -Os "$@" -c u.m -o u.o ) 2>"$T/err" || stop "$obj_dir does not compile"
}
# dsym NAME LDFLAGS OBJ...: $T/NAME, linked, and its .dSYM
dsym() {
  dsym_out=$T/$1 dsym_flags=$2; shift 2
  env -i PATH=/usr/bin:/bin "$CC" "$@" $dsym_flags -lobjc -o "$dsym_out" 2>"$T/err" &&
    "$DSYMUTIL" "$dsym_out" -o "$dsym_out.dSYM" 2>"$T/err" || stop "$dsym_out does not link"
}
G5='-gdwarf-5 -grecord-command-line'
obj one -E:folds.m $G5
obj two -E:calls.m $G5
obj header calls.m $G5
obj four -E:calls.m -gdwarf-4
dsym both '-Wl,-dead_strip -Wl,--icf=all' "$T/one/u.o" "$T/two/u.o"
dsym plain '' "$T/one/u.o" "$T/header/u.o"
dsym old '' "$T/one/u.o" "$T/four/u.o"
for b in both plain old; do driver "$T/$b.got" "$T/$b.dSYM"; [ "$rc" = 0 ] || stop "$b: driver exit $rc"; done

is one_file_one_md5 "5 1 $(md5of "$T/one/u.m")" "$(field 5 0 "$T/both.got") $(field 6 0 "$T/both.got") $(field 7 0 "$T/both.got")"
is two_units_same_name "2 u.m $(md5of "$T/one/u.m") u.m $(md5of "$T/two/u.m")" \
  "$(grep -c '^unit' "$T/both.got") $(field 4 0 "$T/both.got") $(field 7 0 "$T/both.got") $(field 4 1 "$T/both.got") $(field 7 1 "$T/both.got")"
is dwarf4_has_no_md5 '4 1 -' "$(field 5 1 "$T/old.got") $(field 6 1 "$T/old.got") $(field 7 1 "$T/old.got")"
is header_file_counts "2 $(md5of "$T/header/u.m")" "$(field 6 1 "$T/plain.got") $(field 7 1 "$T/plain.got")"
is language_is_objective_c 0x10 "$(field 8 0 "$T/both.got")"
case $(field 9 0 "$T/both.got") in
  *' -Os -gdwarf-5 -grecord-command-line -c u.m -o u.o '*) pass flags_survive_dsymutil ;;
  *) fail "flags_survive_dsymutil: '$(field 9 0 "$T/both.got")'" ;;
esac
is no_flags_is_null - "$(field 9 1 "$T/old.got")"

# spec: a unit's offsets hold its own DIEs, so an inline map's node tells its unit
"$DWARFDUMP" --debug-info "$T/both.dSYM" | awk '/^0x[0-9a-f]+: Compile Unit:/ { sub(/:$/, "", $1); sub(/\)$/, "", $NF); print $1, $NF }' >"$T/want"
awk -F'\t' '$1 == "unit" { print $10, $11 }' "$T/both.got" | while read -r lo hi; do printf '0x%08x 0x%08x\n' "$lo" "$hi"; done >"$T/rows"
if [ "$(wc -l <"$T/want")" -eq 2 ] && diff "$T/want" "$T/rows" >"$T/err"; then pass units_hold_their_dies; else fail units_hold_their_dies; fi

# spec: every row llvm-dwarfdump reads, but for one at its sequence's end, which covers no address
facts() {
  "$DWARFDUMP" --debug-line "$1" | awk -v arch="$2" '
    /^debug_line\[/ { i = n++; m = 0 }
    /^0x[0-9a-f]+ / {
      a = $1; sub(/^0x0*/, "", a); a = "0x" (a == "" ? "0" : a)
      if (/end_sequence/) {
        for (k = 0; k < m; k++) if (at[k] != a) print "row\t" arch "\t" i "\t" at[k] "\t" pos[k]
        print "row\t" arch "\t" i "\t" a "\t" $2 "\t" $3 "\tend"; m = 0
      } else { at[m] = a; pos[m++] = $2 "\t" $3 }
    }'
}
for b in both plain old; do
  facts "$T/$b.dSYM" x86_64 >"$T/want"
  grep '^row' "$T/$b.got" >"$T/rows" || :
  if [ -s "$T/want" ] && diff "$T/want" "$T/rows" >"$T/err"; then pass "rows_are_dwarfdumps_$b"; else fail "rows_are_dwarfdumps_$b"; fi
done

# spec: from a row to the next, that row governs; before the first and from the last one's end on, none does
grep '^row' "$T/both.got" | awk -F'\t' '
  function num(s,   v, i) { v = 0; for (i = 3; i <= length(s); i++) v = v * 16 + index("0123456789abcdef", substr(s, i, 1)) - 1; return v }
  function hx(v,   s, d) { s = ""; do { d = v % 16; s = substr("0123456789abcdef", d + 1, 1) s; v = (v - d) / 16 } while (v > 0); return "0x" s }
  { a[NR] = num($4); r[NR] = $3 "\t" $5 "\t" $6; end[NR] = NF > 6 }
  END {
    print hx(a[1] - 1) "\tnone"
    for (i = 1; i < NR; i++) if (!end[i] && a[i] != a[i + 1]) { print hx(a[i]) "\t" r[i]; print hx(a[i + 1] - 1) "\t" r[i] }
    print hx(a[NR]) "\tnone"
  }' >"$T/want"
driver "$T/out" "$T/both.dSYM" $(cut -f1 "$T/want")
cut -f3- "$T/out" >"$T/lines"
if [ "$rc" = 0 ] && [ "$(wc -l <"$T/want")" -gt 20 ] && diff "$T/want" "$T/lines" >"$T/err"; then pass line_governs_to_the_next_row
else fail "line_governs_to_the_next_row: exit $rc"; fi

# the unit's row on a line holding TEXT
row_of() { awk -F'\t' -v l="$(grep -n -- "$2" "$T/one/u.m" | cut -d: -f1)" '$1 == "row" && $3 == 0 && $5 == l' "$1"; }
if [ -n "$(row_of "$T/plain.got" '\* 3')" ] && [ -z "$(row_of "$T/both.got" '\* 3')" ] && [ -n "$(row_of "$T/both.got" 'y \* 2')" ]
then pass dead_stripped_function_has_no_row; else fail dead_stripped_function_has_no_row; fi

# spec: every function symbol, one address for each, in order; the image header's symbol isn't one
syms() { "$NM" -n "$1" | awk '$2 ~ /^[Tt]$/ && $3 != "__mh_execute_header" { sub(/^0*/, "", $1); print "function\tx86_64\t0x" $1 }'; }
for b in both plain; do
  syms "$T/$b.dSYM/Contents/Resources/DWARF/$b" >"$T/want"; grep '^function' "$T/$b.got" >"$T/rows" || :
  if [ -s "$T/want" ] && diff "$T/want" "$T/rows" >"$T/err"; then pass "functions_are_the_symbols_$b"; else fail "functions_are_the_symbols_$b"; fi
done
is folded_functions_share_an_address '1 0' \
  "$(grep '^function' "$T/both.got" | uniq -d | wc -l | tr -d ' ') $(grep '^function' "$T/plain.got" | uniq -d | wc -l | tr -d ' ')"

# spec: a static function folded into a global one is seen by its symbol, and where -x drops the local symbols the slice
#       says that it has none. A unit with a send has one without any static function, as its selector reference is local.
obj statics statics.m $G5
obj sends sends.m $G5
for x in '' ,-x; do
  dsym "folded$x" "-dynamiclib -Wl,-dead_strip,--icf=all$x" "$T/statics/u.o"
  dsym "lone$x" "-dynamiclib -Wl,-dead_strip$x" "$T/sends/u.o"
done
# locals NAME: "EXIT HAS_LOCALS FUNCTIONS FOLDED BOUND"
locals() {
  driver "$T/out" "$T/$1.dSYM"
  echo "$rc $(awk -F'\t' '$1 == "locals" { print $3 }' "$T/out") $(grep -c '^function' "$T/out")" \
    "$(grep '^function' "$T/out" | uniq -d | wc -l | tr -d ' ') $(field 6 0 "$T/out")"
}
is folded_static_has_a_symbol '0 1 6 1 1' "$(locals folded)"
is dropped_locals_are_told '0 0 3 0 1' "$(locals folded,-x)"
is a_send_alone_has_a_local '0 1 1 0 1' "$(locals lone)"
is a_send_alone_without_locals '0 0 1 0 1' "$(locals lone,-x)"

# spec: each slice has its own units.
# platform: the arm64 slice is an x86_64 DWARF file under arm64's cputype, as 10.9's clang22 has no AArch64 backend.
if [ -x "${DRYDOCK_MAKEFAT:-}" ]; then cp "$DRYDOCK_MAKEFAT" "$T/makefat"
else "$HOST_CC" -O2 -o "$T/makefat" "$ROOT/tests/makefat.c" || stop 'building makefat'; fi
"$T/makefat" "$T/fat" "$T/both.dSYM/Contents/Resources/DWARF/both" 0x1000007 3 12 \
  "$T/plain.dSYM/Contents/Resources/DWARF/plain" 0x100000c 0 14 >/dev/null || stop 'makefat'
driver "$T/out" "$T/fat"
{ cat "$T/both.got"; sed "s/^\([a-z]*\)${TAB}x86_64/\1${TAB}arm64/" "$T/plain.got"; } >"$T/want"
if [ "$rc" = 0 ] && [ -s "$T/want" ] && diff "$T/want" "$T/out" >"$T/err"; then pass fat_slices_separate; else fail "fat_slices_separate: exit $rc"; fi

# ---- a real .dSYM's sections, cut ------------------------------------------------------------------------------------

x=$T/both.dSYM/Contents/Resources/DWARF/both
mkdir -p "$T/cut" "$T/raw"
"$OTOOL" -l "$x" | awk '$1 == "sectname" { s = $2 } $1 == "size" { z = $2 } $1 == "offset" && s ~ /^__debug_/ { print s, z, $2 }' >"$T/sects"
for w in info:__debug_info abbrev:__debug_abbrev str:__debug_str str_offsets:__debug_str_offs addr:__debug_addr \
         rnglists:__debug_rnglists line:__debug_line line_str:__debug_line_str; do
  set -- $(awk -v s="${w#*:}" '$1 == s { print $2, $3 }' "$T/sects")
  [ $# = 2 ] || continue
  tail -c +$(($2 + 1)) "$x" | head -c $(($1)) >"$T/raw/${w%%:*}"
done
cp "$T/raw"/* "$T/cut/"
driver "$T/whole" --sections "$T/raw"
grep '^[ur][no][iw]' "$T/both.got" | sed "s/^\([a-z]*\)${TAB}x86_64/\1${TAB}-/" >"$T/want"
grep '^[ur][no][iw]' "$T/whole" | diff "$T/want" - >"$T/err" ||
  stop 'the sections read otherwise than their .dSYM'

# spec: cut at every 64th byte, the tables that end before the cut read whole, and the other units have no files or rows
second=$(awk '/^debug_line\[/ && ++n == 2 { gsub(/debug_line\[|\]/, ""); print }' <<E
$("$DWARFDUMP" --debug-line "$T/both.dSYM")
E
)
second=$((second)) size=$(wc -c <"$T/raw/line" | tr -d ' ') at=0 cuts=0 bad=
[ "$second" -gt 64 ] && [ "$size" -gt $((second + 64)) ] || stop "two line tables, the second at $second of $size"
while [ "$at" -lt "$size" ]; do
  head -c "$at" "$T/raw/line" >"$T/cut/line"
  driver "$T/out" --sections "$T/cut"
  got="$rc $(field 6 0 "$T/out") $(grep -c "^row${TAB}-${TAB}0" "$T/out") $(field 6 1 "$T/out") $(grep -c "^row${TAB}-${TAB}1" "$T/out")" || :
  if [ "$at" -lt "$second" ]; then want='0 0 0 0 0'
  else want="0 1 $(grep -c "^row${TAB}-${TAB}0" "$T/whole" || :) 0 0"; fi
  [ "$got" = "$want" ] || bad="$bad cut at $at: '$got', want '$want';"
  at=$((at + 64)) cuts=$((cuts + 1))
done
[ -z "$bad" ] && [ "$cuts" -gt 2 ] && pass "truncated_line_section ($cuts cuts)" || fail "truncated_line_section:$bad"
cp "$T/raw/line" "$T/cut/line"; head -c 3 "$T/raw/line_str" >"$T/cut/line_str"
driver "$T/out" --sections "$T/cut"
is truncated_line_strings '0 0 0' "$rc $(field 6 0 "$T/out") $(field 6 1 "$T/out")"

# spec: what follows the section in the file is not read as its last table's rest
at=$(perl -0777 -ne 'print index $_, "__debug_line\0\0\0\0__DWARF"' "$x")
perl -0777 -pe "substr(\$_, $at + 40, 8) = pack q(Q<), $size - 1" "$x" >"$T/shorter"
driver "$T/out" "$T/shorter"
is table_past_its_section '0 1 0' "$rc $(field 6 0 "$T/out") $(field 6 1 "$T/out")"

# spec: a line section that lies outside its slice refuses the .dSYM, but only where units are asked for
cp "$x" "$T/outside"
printf '\377\377\377\177' | dd of="$T/outside" bs=1 seek=$((at + 48)) conv=notrunc 2>/dev/null
driver "$T/out" "$T/outside"
[ "$rc" = 4 ] && grep '__DWARF,__debug_line lies outside its slice' "$T/err" >/dev/null && pass outside_line_section_refused ||
  fail "outside_line_section_refused: exit $rc"
"$DRYDOCK_OBJC_INLINE_DRIVER" "$T/outside" >"$T/out" 2>"$T/err" && [ -s "$T/out" ] && pass units_only_when_asked ||
  fail units_only_when_asked
# spec: so does a symbol table that does. perl: the LC_SYMTAB's nsyms, 12 bytes in
perl -0777 -pe '$o = 32; $o += unpack "x$o x4 V", $_ while unpack("x$o V", $_) != 2; substr($_, $o + 12, 4) = pack "V", 0x7fffffff' \
  "$x" >"$T/symbols"
driver "$T/out" "$T/symbols"
[ "$rc" = 4 ] && grep 'symbol table lies outside its slice' "$T/err" >/dev/null && pass outside_symbol_table_refused ||
  fail "outside_symbol_table_refused: exit $rc"

# spec: a stab or an undefined symbol is no function. perl: the n_type of the first two symbols
perl -0777 -pe '$o = 32; $o += unpack "x$o x4 V", $_ while unpack("x$o V", $_) != 2; $s = unpack "x$o x8 V", $_;
  substr($_, $s + 4, 1) = "\x2e"; substr($_, $s + 20, 1) = "\x01"' "$x" >"$T/symbols"
driver "$T/out" "$T/symbols"
is stab_or_undefined_is_no_function '0 5 3' "$rc $(grep -c '^function' "$T/both.got") $(grep -c '^function' "$T/out")"

# ---- hand-written tables ---------------------------------------------------------------------------------------------

# hand CASE SPEC: $T/CASE's sections, by dwarf5.pl
hand() { mkdir -p "$T/$1"; perl "$FX/dwarf5.pl" "$T/$1" "$2" || stop "$1: dwarf5.pl"; }
# files CASE SPEC WANT: "VERSION NFILES MD5 ROWS" of each unit, its MD5 cut to two digits
files() {
  hand "$1" "$2"
  driver "$T/out" --sections "$T/$1"
  is "$1" "0$3" "$rc$(awk -F'\t' '$1 == "unit" { n = $3; h[n] = $5 " " $6 " " substr($7, 1, 2) } $1 == "row" { r[$3]++ }
    END { for (i = 0; i <= n; i++) printf " %s %d;", h[i], r[i] }' "$T/out")"
}
# governs CASE SPEC WANT ADDR...: "INDEX:LINE", "none" or "ambiguous" for each ADDR
governs() {
  hand "$1" "$2"
  governs_case=$1 governs_want=$3; shift 3
  driver "$T/out" --sections "$T/$governs_case" "$@"
  is "$governs_case" "0$governs_want" "$rc$(awk -F'\t' '{ printf " %s", (NF > 4 ? $4 ":" $5 : $4) }' "$T/out")"
}
S='seq(0x1000, [0, 5, 1], 16)'
files plain_table "unit(q(a), table([q(A)], $S))" ' 5 1 41 2;'
files same_md5_is_one_file "unit(q(a), table([q(A), q(B), q(A), q(B)], $S))" ' 5 2 41 2;'
files each_file_without_md5_counts "unit(q(a), table([undef, undef, undef], $S))" ' 5 3 - 2;'
files no_line_table 'unit(q(a), undef)' ' 0 0 - 0;'
files no_files 'unit(q(a), table([]))' ' 5 0 - 0;'
files table_past_the_section "table([q(A)], $S); unit(q(a), 0xfffffff0); unit(q(b), length \$line); unit(q(c), 0)" ' 0 0 - 0; 0 0 - 0; 5 1 41 2;'
files bad_table_spares_the_next "unit(q(a), raw(qq(\\x09\\0) x 20)); unit(q(b), table([q(B)], $S))" ' 9 0 - 0; 5 1 42 2;'
files a_shared_table_is_nobodys "my \$t = table([q(A)], $S); unit(q(a), \$t); unit(q(b), \$t); unit(q(c), table([q(C)], $S))" ' 0 0 - 0; 0 0 - 0; 5 1 43 2;'
files overlapping_tables_are_nobodys "my \$t = table([q(A)], $S); unit(q(b), index(\$line, qq(\\0) x 4)); unit(q(a), \$t); unit(q(c), table([q(C)], $S))" ' 0 0 - 0; 0 0 - 0; 5 1 43 2;'
files tables_inside_another_are_nobodys "\$line = pack(q(V), 0); unit(q(b), table([q(B)], $S)); unit(q(c), table([q(C)], $S));
  substr(\$line, 0, 4) = pack(q(V), length(\$line) - 4); unit(q(a), 0)" ' 0 0 - 0; 0 0 - 0; 0 0 - 0;'
files md5_of_another_form "my \$t = table([q(A)], $S); substr(\$line, index(\$line, qq(\\x05\\x1e)) + 1, 1) = qq(\\x08); \$line =~ s/A{16}/\\0/;
  substr(\$line, 0, 4) = pack(q(V), length(\$line) - 4); substr(\$line, 8, 4) = pack(q(V), unpack(q(x8 V), \$line) - 15); unit(q(a), \$t)" ' 5 1 - 2;'
files formed_by_hand "unit(q(a), formed(qq(\\x02\\x01\\x08\\x02\\x0b\\x01f\\0\\0), $S))" ' 5 1 - 2;'
files two_paths_in_a_format "unit(q(a), formed(qq(\\x03\\x01\\x08\\x01\\x08\\x02\\x0b\\x01f\\0g\\0\\0), $S))" ' 5 0 - 0;'
files two_directories_in_a_format "unit(q(a), formed(qq(\\x03\\x01\\x08\\x02\\x0b\\x02\\x0b\\x01f\\0\\0\\0), $S))" ' 5 0 - 0;'
files two_md5s_in_a_format "unit(q(a), formed(qq(\\x03\\x01\\x08\\x05\\x1e\\x05\\x1e\\x01f\\0) . q(A) x 16 . q(B) x 16, $S))" ' 5 0 - 0;'
files two_sizes_in_a_format "unit(q(a), formed(qq(\\x03\\x01\\x08\\x04\\x0b\\x04\\x0b\\x01f\\0\\0\\0), $S))" ' 5 1 - 2;'
files header_past_its_files "unit(q(a), formed(qq(\\x02\\x01\\x08\\x02\\x0b\\x01f\\0\\0\\x0a), $S))" ' 5 0 - 0;'
files files_past_their_header "my \$t = table([q(A)], qq(\\x0a), $S); substr(\$line, 8, 4) = pack(q(V), unpack(q(x8 V), \$line) - 1); substr(\$line, 12 + unpack(q(x8 V), \$line), 1) = qq(\\x0a);
  unit(q(a), \$t)" ' 5 0 - 0;'
files partial_unit_is_no_unit "cu(qq(\\x04p\\0\\0\\0\\0\\0)); unit(q(a), table([q(A)], $S))" ' 5 1 41 2;'
files address_going_back "unit(q(a), table([q(A)], seq(0x1000, [0, 5, 1], [8, 6, 1], [-4, 7, 1], 16)))" ' 5 0 - 0;'
files open_sequence "unit(q(a), table([q(A)], $S, seq(0x2000, [0, 5, 1], undef)))" ' 5 0 - 0;'
files line_past_32_bits "unit(q(a), table([q(A)], seq(0x1000, [0, 0x100000005, 1], 16)))" ' 5 0 - 0;'
files column_past_32_bits "unit(q(a), table([q(A)], seq(0x1000, [0, 5, 0x100000001], 16)))" ' 5 0 - 0;'
files negative_line "unit(q(a), table([q(A)], seq(0x1000, [0, -5, 1], 16)))" ' 5 0 - 0;'

governs last_row_at_an_address "unit(q(a), table([q(A)], seq(0x1000, [0, 5, 1], [4, 6, 1], [0, 7, 1], 16)))" ' 0:5 0:7 0:7' 1003 1004 100f
governs end_written_after_the_next_start "unit(q(a), table([q(A)], seq(0x1010, [0, 9, 1], 16), seq(0x1000, [0, 5, 1], 16)))" \
  ' 0:5 0:9 none' 100f 1010 1020
governs row_at_its_end_governs_nothing "unit(q(a), table([q(A)], seq(0x1010, [0, 9, 1], 16), seq(0x1000, [0, 5, 1], [16, 6, 1], 16)))" \
  ' 0:5 0:9' 100f 1010
governs empty_sequence_governs_nothing "unit(q(a), table([q(A)], seq(0x1000, [0, 5, 1], 16), seq(0x1008, [0, 9, 1], 0)))" \
  ' 0:5 0:5 0:5' 1007 1008 100f
governs gap_between_sequences "unit(q(a), table([q(A)], seq(0x1000, [0, 5, 1], 16), seq(0x1020, [0, 9, 1], 16)))" ' none none 0:9' 1010 101f 1020
governs two_units_at_one_address "unit(q(a), table([q(A)], $S)); unit(q(b), table([q(B)], seq(0x1008, [0, 9, 1], 16)))" \
  ' 0:5 ambiguous ambiguous 1:9' 1007 1008 100f 1010
governs two_sequences_at_one_address "unit(q(a), table([q(A)], $S, seq(0x1008, [0, 9, 1], 16)))" ' 0:5 ambiguous ambiguous' 1007 1008 100f
governs a_refused_unit_says_nothing "my \$t = table([q(A)], $S); unit(q(a), \$t); unit(q(c), \$t); unit(q(b), table([q(B)], seq(0x1000, [0, 9, 1], 16)))" ' 2:9' 1000
governs after_a_sequence_inside_another "unit(q(a), table([q(A)], seq(0x1000, [0, 5, 1], 64), seq(0x1010, [0, 9, 1], 16)))" \
  ' 0:5 ambiguous ambiguous' 100f 1018 1030
governs three_units_then_one "unit(q(a), table([q(A)], seq(0x1000, [0, 5, 1], 48))); unit(q(b), table([q(B)], $S)); unit(q(c), table([q(C)], $S))" \
  ' ambiguous 0:5' 1000 1010

# spec: one long name in every entry, or in every unit, is read once: read again each time, either runs past the driver's 60 seconds
long='$x = q(n) x 8000000 . qq(\0)'
files a_long_name_in_every_file "my $long; \$line_str = \$x; my \$f = qq(\\0) x 5;
  my \$h = qq(\\x01\\x01\\x01\\xfb\\x0e\\x01) . qq(\\x01\\x01\\x1f) . uleb(90000) . qq(\\0) x 360000 . qq(\\x02\\x01\\x1f\\x02\\x0b) . uleb(90000) . \$f x 90000;
  unit(q(a), raw(pack(q(v), 5) . qq(\\x08\\0) . pack(q(V), length \$h) . \$h))" ' 5 90000 - 0;'
hand a_long_name_in_every_unit "my $long; \$str = \$x; cu(qq(\\x03) . pack(q(VV), 0, 0)) for 1 .. 150000"
driver "$T/out" --sections "$T/a_long_name_in_every_unit" 1000
is a_long_name_in_every_unit '0 none' "$rc $(cut -f4 "$T/out")"

# ---- the receipt -----------------------------------------------------------------------------------------------------

# own OUTPUT ARG...: the receipt driver, as driver() runs the units'
own() { D=$DRYDOCK_OBJC_OWN_DRIVER; driver "$@"; D=$DRYDOCK_OBJC_UNITS_DRIVER; }
X64=$(printf '%064d' 0) X32=$(printf '%032d' 0)
own "$T/tool" --tool
HEAD="# objc-own-source-receipt 1|libclang${TAB}clang version 22|sdk${TAB}$X64|$(cat "$T/tool")|"
UNITS="unit${TAB}a.m${TAB}$X64${TAB}$X32${TAB}noarc|unit${TAB}b.m${TAB}$X64${TAB}$X32${TAB}arc|"
# raw TEXT: $T/r, TEXT with each | a newline and each ; a tab
raw() { printf %s "$1" | tr '|;' '\n\t' >"$T/r"; }
# ended: the end line that $T/r needs, added to it
ended() { printf 'end\t%d\n' "$(wc -l <"$T/r")" >>"$T/r"; }
written() { raw "$1"; ended; }
# receives CASE ROWS WANT ARG...: what the driver prints for a receipt of units a.m (noarc) and b.m (arc) with ROWS
receives() {
  receives_case=$1 receives_want=$3
  written "$HEAD$UNITS$2"; shift 3
  own "$T/out" "$T/r" "$@"
  is "$receives_case" "0 $receives_want" "$rc $(tr '\n' '|' <"$T/out")"
}
# damaged CASE TEXT PATTERN: TEXT and its end line are refused as malformed, saying PATTERN; cut_short, TEXT alone
damaged() { written "$2"; malformed "$1" "$3"; }
cut_short() { raw "$2"; malformed "$1" "$3"; }
malformed() {
  own "$T/out" "$T/r"
  if [ "$rc" = 4 ] && grep "^malformed-own-source-receipt: .*$2" "$T/err" >/dev/null; then pass "$1"; else fail "$1: exit $rc, want 4 and '$2'"; fi
}
SEND='send;a.m;5:9;message;-;hash;NSObject;typed;NSObject *|'
receives receipt_without_sends '' 'unit a.m noarc|unit b.m arc|'
receives repeated_rows_are_kept "$SEND$SEND" "2|${ROW:=send a.m 5:9 message - hash NSObject typed NSObject *|}$ROW" a.m 5 9
receives rows_at_exactly_one_place "${SEND}send;a.m;5:10;message;-;me;A;typed;A *|send;a.m;6:9;message;-;me;B;typed;B *|send;b.m;5:9;message;-;me;C;typed;C *|" \
  "1|${ROW}0|0|0|1|send b.m 5:9 message - me C typed C *|" a.m 5 9 a.m 5 8 a.m 4 9 a.m 7 1 b.m 5 9
receives rows_in_any_order_are_found "send;b.m;5:9;message;-;me;C;typed;C *|send;a.m;10:2;message;-;me;B;typed;B *|send;a.m;9:2;message;-;me;A;typed;A *|$SEND" \
  "1|${ROW}1|send a.m 9:2 message - me A typed A *|1|send a.m 10:2 message - me B typed B *|1|send b.m 5:9 message - me C typed C *|" \
  a.m 5 9 a.m 9 2 a.m 10 2 b.m 5 9
receives every_state_and_kind "send;a.m;5:9;runtime;?;?;-;blocked;no readable selector|send;a.m;5:9;message;+;new;A;typed;A|send;a.m;5:9;message;-;x;P,Q;protocol;id<P, Q>|" \
  '3|send a.m 5:9 runtime ? ? - blocked no readable selector|send a.m 5:9 message + new A typed A|send a.m 5:9 message - x P,Q protocol id<P, Q>|' a.m 5 9
receives no_rows_at_line_0_or_column_0 'send;a.m;0:0;message;-;x;A;typed;A *|send;a.m;0:9;message;-;x;A;typed;A *|send;a.m;5:0;message;-;x;A;typed;A *|' \
  '0|0|0|' a.m 0 0 a.m 0 9 a.m 5 0
receives a_method_required_and_optional 'protocol;a.m;P;-;x;optional|protocol;a.m;P;-;x;required|protocol;a.m;P;-;Q;inherits|protocol;b.m;P;+;y;required|' \
  'unit a.m noarc|unit b.m arc|protocol a.m P - x optional|protocol a.m P - x required|protocol a.m P   Q inherits|protocol b.m P + y required|'

cut_short empty_receipt '' 'not newline-terminated text'
damaged header_alone "$HEAD" 'no units'
cut_short half_a_header "${HEAD%%tool*}" 'no complete header'
damaged another_schema "# objc-own-source-receipt 2|$UNITS" 'header'
damaged a_provider_receipt '# objc-source-receipt 1|' 'header'
cut_short unterminated_line "$HEAD${UNITS%|}" 'not newline-terminated text'
damaged empty_line "$HEAD$UNITS|" 'an unknown row'
damaged unit_after_a_send "$HEAD$UNITS${SEND}unit;c.m;$X64;$X32;arc|" 'out of place'
damaged repeated_label "$HEAD$UNITS$(printf %s "$UNITS" | cut -d'|' -f1)|" 'two units'
damaged one_md5_of_two_texts "$HEAD${UNITS}unit;c.m;$(echo "$X64" | tr 0 1);$X32;arc|" 'one MD5'
damaged md5_of_31_digits "$HEAD${UNITS}unit;c.m;$X64;${X32%0};arc|" 'unit row'
damaged upper_case_md5 "$HEAD${UNITS}unit;c.m;$X64;${X32%0}A;arc|" 'unit row'
damaged neither_arc_nor_noarc "$HEAD${UNITS}unit;c.m;$X64;$X32;maybe|" 'unit row'
damaged unit_with_a_path "$HEAD${UNITS}unit;d/c.m;$X64;$X32;arc|" 'unit row'
damaged send_of_no_unit "$HEAD${UNITS}send;c.m;5:9;message;-;x;A;typed;A *|" 'no unit'
cut_short no_end_line "$HEAD$UNITS$SEND" 'no end line'
cut_short unterminated_end_line "$HEAD$UNITS${SEND}end;7" 'not newline-terminated text'
for n in 6 8 '' 07 +7 '7;' ' 7'; do cut_short "end_line_of_another_count ('$n')" "$HEAD$UNITS${SEND}end;$n|" 'end line'; done
cut_short end_line_without_a_count "$HEAD$UNITS${SEND}end|" 'end line'
cut_short doubled_end_line "$HEAD$UNITS${SEND}end;7|end;7|" 'after the end line'
cut_short two_right_end_lines "$HEAD$UNITS${SEND}end;7|end;8|" 'after the end line'
cut_short row_after_the_end_line "$HEAD$UNITS${SEND}end;7|$SEND" 'after the end line'
cut_short rows_between_two_end_lines "$HEAD$UNITS${SEND}end;7|${SEND}end;9|" 'after the end line'
cut_short empty_line_after_the_end_line "$HEAD$UNITS${SEND}end;7||" 'after the end line'
# cut_anywhere CASE FILE: each of its first lines alone, without the last one or more, is refused
cut_anywhere() {
  whole=$(wc -l <"$2" | tr -d ' ') n=0 bad=
  own "$T/out" "$2"; [ "$rc" = 0 ] || bad="whole: exit $rc"
  while [ "$n" -lt "$whole" ]; do
    awk -v n="$n" 'NR <= n' "$2" >"$T/r"
    own "$T/out" "$T/r"
    [ "$rc" = 4 ] && grep '^malformed-own-source-receipt: ' "$T/err" >/dev/null || bad="$bad $n lines: exit $rc;"
    n=$((n + 1))
  done
  [ -z "$bad" ] && [ "$whole" -gt 6 ] && pass "$1 ($whole)" || fail "$1: $bad"
}
written "$HEAD${UNITS}protocol;a.m;P;-;x;required|protocol;a.m;P;-;Q;inherits|$SEND$SEND"
cp "$T/r" "$T/kinds"
cut_anywhere cut_at_every_line "$T/kinds"

n=0
for row in 'send;a.m;5;message;-;x;A;typed;A *' 'send;a.m;5:;message;-;x;A;typed;A *' 'send;a.m;:9;message;-;x;A;typed;A *' \
  'send;a.m;05:9;message;-;x;A;typed;A *' 'send;a.m;+5:9;message;-;x;A;typed;A *' 'send;a.m;5:9 ;message;-;x;A;typed;A *' \
  'send;a.m;4294967301:9;message;-;x;A;typed;A *' 'send;a.m;5:18446744073709551625;message;-;x;A;typed;A *' \
  'send;a.m;5:100001;message;-;x;A;typed;A *' 'send;a.m;5:9;letter;-;x;A;typed;A *' 'send;a.m;5:9;message;?;x;A;typed;A *' \
  'send;a.m;5:9;message;*;x;A;typed;A *' 'send;a.m;5:9;message;-;?;A;typed;A *' 'send;a.m;5:9;message;-;;A;typed;A *' \
  'send;a.m;5:9;message;-;x y;A;typed;A *' 'send;a.m;5:9;message;-;x;-;typed;A *' 'send;a.m;5:9;message;-;x;A,B;typed;A *' \
  'send;a.m;5:9;message;-;x;A;typed;' 'send;a.m;5:9;message;-;x;A;typed' 'send;a.m;5:9;message;-;x;A;typed;A *;' \
  'send;a.m;5:9;message;-;x;P,;protocol;id<P>' 'send;a.m;5:9;message;-;x;-;blocked;why' 'send;a.m;5:9;message;?;x;A;blocked;why' \
  'send;a.m;5:9;message;-;x;A;exact;A *'; do
  written "$HEAD$UNITS$row|"
  own "$T/out" "$T/r"
  [ "$rc" = 4 ] && grep '^malformed-own-source-receipt: .*:7: a malformed send row' "$T/err" >/dev/null || fail "malformed_send_rows: exit $rc for '$row'"
  n=$((n + 1))
done
is malformed_send_rows 24 "$n"
n=0
for row in 'protocol;a.m;P;-;x' 'protocol;a.m;P;-;x;maybe' 'protocol;a.m;P;+;Q;inherits' 'protocol;a.m;P;?;x;required' \
  'protocol;a.m;;-;x;required' 'protocol;a.m;P;-;;required' 'protocol;a.m;P;-;?;required' 'protocol;a.m;P;-;a:;inherits'; do
  written "$HEAD$UNITS$row|"
  own "$T/out" "$T/r"
  [ "$rc" = 4 ] && grep '^malformed-own-source-receipt: .*:7: a malformed protocol row' "$T/err" >/dev/null || fail "malformed_protocol_rows: exit $rc for '$row'"
  n=$((n + 1))
done
is malformed_protocol_rows 8 "$n"
raw "$HEAD$UNITS"; printf 'send\0\n' >>"$T/r"; ended
own "$T/out" "$T/r"
[ "$rc" = 4 ] && grep '^malformed-own-source-receipt: .*not newline-terminated text' "$T/err" >/dev/null && pass nul_in_a_receipt || fail "nul_in_a_receipt: exit $rc"
raw "$HEAD$UNITS"; printf 'send\ta.m\t5:9\tmessage\t-\tx\t\377\ttyped\tA *\n' >>"$T/r"; ended
own "$T/out" "$T/r"
[ "$rc" = 4 ] && grep '^malformed-own-source-receipt: .*not UTF-8' "$T/err" >/dev/null && pass receipt_not_utf8 || fail "receipt_not_utf8: exit $rc"

# spec: 400 units and 400000 rows, all at one place or in reverse, load and answer within the driver's 60 seconds
perl -e 'my ($head, $x64, $all) = @ARGV; $head =~ tr/|/\n/; print $head;
  printf "unit\tu%03d.m\t%s\t%032x\tarc\n", $_, $x64, $_ for 0 .. 399;
  for my $i (0 .. 399999) { my $n = 399999 - $i;
    printf "send\tu%03d.m\t%d:9\tmessage\t-\thash\tNSObject\ttyped\tNSObject *\n", $all ? 0 : $n % 400, $all ? 5 : int($n / 400) + 1 }
  print "end\t400404\n"' \
  "$HEAD" "$X64" '' >"$T/big"
own "$T/out" "$T/big" u000.m 1 9 u399.m 1000 9
is many_rows '0 1 1' "$rc $(grep -v send "$T/out" | tr '\n' ' ' | sed 's/ $//')"
sed "s/^send${TAB}[^${TAB}]*${TAB}[0-9]*:/send${TAB}u000.m${TAB}5:/" "$T/big" >"$T/r"
own "$T/out" "$T/r" u000.m 5 9
is many_rows_at_one_place '0 400000' "$rc $(head -1 "$T/out")"

# ---- the command line ------------------------------------------------------------------------------------------------

# flags CASE WANT LINE
flags() { own "$T/out" --flags "$3"; is "$1" "$2" "$(cat "$T/out")"; }
flags no_arc_flag noarc '/c/clang -c a.m'
flags last_arc_flag_is_arc arc '/c/clang -fno-objc-arc -c a.m -fobjc-arc'
flags last_arc_flag_is_noarc noarc '/c/clang -fobjc-arc -c a.m -fno-objc-arc'
flags spaces_and_backslashes_are_escaped noarc '/c\ d/clang -I x\ -DX=1 -I a\\ -c my\ a.m'
flags an_escaped_word_is_named 'no: compiled with -DX=a b\q' '/c/clang -DX=a\ b\\q -c a.m'
flags a_tab_splits_nothing "no: compiled with -Q\\x09-c" "/c/clang -Q${TAB}-c a.m"
flags a_byte_that_is_no_utf8 'no: compiled with -Q\xff\xc3\xa9' "/c/clang -Q$(printf '\377\303\251') -c a.m"
flags a_name_in_utf8_is_kept "no: compiled with -Q$(printf '\303\251')" "/c/clang -Q$(printf '\303\251') -c a.m"
flags line_ending_in_a_backslash 'no: its recorded command line can'"'"'t be split into words' '/c/clang -c a.m \'
flags unknown_escape 'no: its recorded command line can'"'"'t be split into words' '/c/clang -c a\.m'
flags empty_line 'no: its recorded command line names no compiler' ''
flags no_input 'no: its recorded command line names no input file' '/c/clang -c'
flags two_inputs 'no: its recorded command line names two input files, a.m and b.m' '/c/clang -c a.m b.m'
flags value_missing 'no: its recorded command line ends at -o' '/c/clang -c a.m -o'
flags standard_input 'no: compiled with -' '/c/clang -c -x objective-c -'
flags include_directory_is_no_flag noarc '/c/clang -c a.m -I -DX=1 -isystem -DY'
flags empty_value noarc '/c/clang -c a.m -I '
flags a_long_word_is_cut "no: compiled with -Q$(printf '%0197d' 0)..." "/c/clang -c a.m -Q$(printf '%0500d' 0)"
# as clang22 (its cfg, and its -### with each flag below) records them
flags every_allowed_flag arc '/c/clang-22 --target=x86_64-apple-macos -isysroot /s -mmacos-version-min=10.9 -isystem /i --mavergreen-own-libcxx -Wl,-headerpad_max_install_names -fno-cxx-modules -mlinker-version=2.46 -m64 -c -w -pipe -Os -O2 -O -g -gdwarf-5 -gline-tables-only -grecord-command-line -Wall -W -Wno-x -Wno-write-strings -std=gnu99 -std=gnu9x -std=gnu11 -std=gnu1x -std=gnu17 -std=gnu18 -mmacosx-version-min=10.9 -F. -fno-objc-arc -fblocks -fPIC -fno-common -fvisibility=hidden -fstack-protector -fstack-protector-strong -fno-omit-frame-pointer -ffile-prefix-map=a=b -fdebug-prefix-map=a=b -flto -flto=thin -fuse-ld=lld --ld-path=/l/ld64.lld -Ix -I x --target=x86_64-apple-macosx10.9 --target=x86_64-apple-macos10.15.1 --target=x86_64-apple-darwin13 -arch x86_64 -iframework f -idirafter d -resource-dir r -x objective-c -mllvm -enable-tail-merge=0 -mllvm -sink-common-insts=0 -fobjc-arc a.m -o a.o'
n=0
for f in '-D X' -DX '-U X' -UX '-include x' '--include x' --include=x '-imacros x' '-include-pch x' -Wp,-DX=1 -Wa,-x '-Xclang -w' '-Xpreprocessor -DX' \
  -fmodules -fobjc-gc -funsigned-char -fno-blocks -ObjC -ansi -trigraphs -undef -nostdinc @flags --config=x -mllvm=-enable-tail-merge=0 \
  -mllvm-version-min=1 '-mllvm -inline-threshold=9' '-x objective-c++' '-x objective-c-cpp-output' '-x c' '-x none' -ob.o -sectcreate '--ld-path /l' -fPIC2 -cc1 -- \
  -gno-inline-line-tables -gno-column-info -g0 -g2 -gdwarf-4 -gdwarf-55 -gmodules -gz -gline-tables-only=x -grecord-command-line=x \
  -Wwrite-strings -std=c89 -std=gnu89 -std=iso9899:199409 -std=c99 -std=c11 -std=c17 -std=gnu23 -std=c23 -std=gnu2y -std=gnu999 -std= \
  --target=x86_64-pc-windows-macho --target=x86_64-unknown-linux-gnux32-macho --target=x86_64-apple-macos10.9-gnux32 --target=x86_64-apple-macosx10.9- \
  --target=x86_64-apple-darwin13-gnux32-macho --target=i386-apple-macos10.9 '-target x86_64-apple-macos10.9'; do
  own "$T/out" --flags "/c/clang -c a.m $f"
  case $f in '-mllvm '*|'-x '*) want=$f ;; *) want=${f%% *} ;; esac
  case "$(cat "$T/out")" in
    "no: compiled with $want"*) ;;
    *) [ "$f" = @flags ] && grep 'two input files' "$T/out" >/dev/null || fail "flags_not_on_the_list: '$f' gives '$(cat "$T/out")'" ;;
  esac
  n=$((n + 1))
done
is flags_not_on_the_list 66 "$n"

# ---- the cost of binding -----------------------------------------------------------------------------------------------

# many CASE SPEC: binds the units of SPEC, in hand-written sections, against $T/r
many() { hand "$1" "$2"; driver "$T/out" --bound "$T/r" --sections "$T/$1"; }
A32=41414141414141414141414141414141
raw "${HEAD}unit;a.m;$X64;$A32;noarc|"; ended
# spec: 64 MiB of recorded command lines are judged, and not a byte more: 256 of the longest. Repeated strings and strings
#       that overlap count each time; unlimited, the last case runs past the driver's 60 seconds.
longest='$str = qq(\0) . q(c) x 24573 . q( a.m) . q( -Os) x 59391 . q( -w) . qq(\0)'
many longest_lines_to_the_limit "$longest; recorded(q(a), table([q(A)], $S), 1) for 1 .. 256"
is longest_lines_to_the_limit '0 256' "$rc $(grep -c "${TAB}a\.m$" "$T/out")"
refuses_more() {
  if [ "$rc" = 4 ] && [ ! -s "$T/out" ] && [ "$(grep -vc 'malloc: ' "$T/err")" -eq 1 ] &&
    grep '^oversized-input: .*command lines.*64 MiB' "$T/err" >/dev/null; then pass "$1"; else fail "$1: exit $rc"; fi
}
many one_byte_past_the_limit "$longest; recorded(q(a), table([q(A)], $S), 1) for 1 .. 256; recorded(q(a), table([q(A)], $S), length(\$str) - 2)"
refuses_more one_byte_past_the_limit
many many_long_lines_that_overlap "$longest; recorded(q(a), table([q(A)], $S), 1 + int(\$_ / 2)) for 1 .. 40000"
refuses_more many_long_lines_that_overlap
# spec: a unit whose ARC no text has doesn't walk its MD5's other texts: that too runs past the 60 seconds
perl -e 'my ($head, $x64, $md5) = @ARGV; $head =~ tr/|/\n/; print $head;
  printf "unit\tu%06d.m\t%s\t%s\tarc\n", $_, $x64, $md5 for 0 .. 199999; print "end\t200004\n"' "$HEAD" "$X64" "$A32" >"$T/r"
many many_texts_of_one_md5 "\$str = qq(\0c -c a.m\0c -c a.m -fobjc-arc\0); recorded(q(a), table([q(A)], $S), \$_ ? 1 : 10) for 0 .. 150000"
is many_texts_of_one_md5 '0 1 150000' "$rc $(grep -c "${TAB}u000000\.m$" "$T/out") $(grep -c "${TAB}-$" "$T/out")"

# ---- units bound in an artifact --------------------------------------------------------------------------------------

# platform: these cases run drydock-objc, which no sanitized build replaces, so objc_own_source runs them alone.
if [ -z "${DRYDOCK_OBJC_UNITS_SANITIZED:-}" ]; then
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
BX="$HERE/fixtures/own-source/bind"
if [ "$(uname -s)" = Darwin ]; then gate_test "${DRYDOCK_OBJC_ARCH:-$(uname -m)}"; fi
RECEIPT_CLANG=$(sh "$SHIPYARD_SCRIPTS/fetch_clang22.sh" "$ROOT/components/objc-receipt-clang") || stop 'cannot fetch the pinned receipt clang'
SDK=$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch x86_64) || stop 'cannot fetch the pinned floor SDK'

# text DIR NAME [SOURCE]: DIR/NAME.m, the preprocessed text of SOURCE.m, or of unit.m, its function called NAME
text() { mkdir -p "$1"; env -i PATH=/usr/bin:/bin "$CC" -E -P "-DNAME=$2" "$BX/${3:-unit}.m" -o "$1/$2.m" 2>"$T/err" || stop "$2 does not preprocess"; }
# compiled DIR ARG...: clang22 in DIR, with what every unit is compiled with
compiled() {
  compiled_in=$1; shift
  ( cd "$compiled_in" && env -i PATH=/usr/bin:/bin "$CC" -Os -w -c "$@" ) 2>"$T/err" || stop "$* does not compile"
}
# app NAME OBJ...: $T/app/NAME, linked from OBJs, and $T/NAME.dSYM
app() {
  app_name=$1; shift
  mkdir -p "$T/app"
  env -i PATH=/usr/bin:/bin "$CC" -dynamiclib "$@" -lobjc -o "$T/app/$app_name" 2>"$T/err" &&
    "$DSYMUTIL" "$T/app/$app_name" -o "$T/$app_name.dSYM" 2>"$T/err" || stop "$app_name does not link"
}
# receipt OUTPUT ARG...
receipt() {
  receipt_out=$1; shift
  "$DRYDOCK_OBJC" own-receipt --clang-prefix "$RECEIPT_CLANG" --sdk "$SDK" "$@" --output "$receipt_out" 2>"$T/err" || stop "own-receipt $receipt_out"
}
# analyze NAME ARG...: exit in $rc, $T/report and $T/err
analyze() {
  analyze_of=$1; shift
  rm -f "$T/report"
  rc=0; "$DRYDOCK_OBJC" analyze --artifact "$T/app/$analyze_of" --root "$T/app" --references "$ROOT/reference/objc" --report "$T/report" \
    "$@" 2>"$T/err" || rc=$?
}
# bound: the count; unbound: NAME: REASON of each
bound() { sed -n 's/.*"own_source_receipt": {"sha256": "[0-9a-f]*", "bound": \([0-9a-z]*\),.*/\1/p' "$T/report"; }
unbound() { perl -0ne 'if (/"own_source_receipt": \{"sha256": "[0-9a-f]+", "bound": \w+, "unbound": \[(.*?)\], "closed": 0\}/s) {
  my $l = $1; print "$1: $2\n" while $l =~ /\{"name": "((?:[^"\\]|\\.)*)", "reason": "((?:[^"\\]|\\.)*)"\}/g }' "$T/report"; }

U=$T/units
for u in plain arc quiet flagged dwarf4 define wp include unlisted two_a two_b objcxx unread_arc unread_noarc unrecorded cppout same missing; do text "$U" $u; done
text "$U" direct direct; text "$U" strings strings
R5='-gdwarf-5 -grecord-command-line'
mkdir -p "$U/a dir"; echo '#define UNUSED 1' >"$U/extra.h"
compiled "$U" $R5 plain.m
compiled "$U" $R5 -fno-objc-arc -fobjc-arc arc.m
compiled "$U" $R5 -fobjc-arc -fno-objc-arc quiet.m
compiled "$U" $R5 -x objective-c -std=gnu99 -Wall -pipe -fblocks -fPIC -fno-common -fvisibility=hidden -fstack-protector-strong \
  -fno-omit-frame-pointer -I "a dir" -Fq -idirafter q -iframework q -mllvm -enable-tail-merge=0 -mllvm -sink-common-insts=0 \
  -ffile-prefix-map=q=r -target x86_64-apple-macos10.9 -mmacosx-version-min=10.9 -arch x86_64 -fuse-ld=lld --ld-path=/l/ld64.lld flagged.m
compiled "$U" -gdwarf-4 -grecord-command-line dwarf4.m
compiled "$U" $R5 -DUNUSED=1 define.m
compiled "$U" $R5 -Wp,-DUNUSED=1 wp.m
compiled "$U" $R5 --include=extra.h include.m
compiled "$U" $R5 -funsigned-char unlisted.m
compiled "$U" $R5 two_a.m two_b.m
compiled "$U" $R5 -x objective-c++ objcxx.m
compiled "$U" $R5 -fobjc-arc unread_arc.m
compiled "$U" $R5 unread_noarc.m
compiled "$U" -gdwarf-5 unrecorded.m
compiled "$U" $R5 -x objective-c-cpp-output cppout.m
compiled "$U" $R5 missing.m
compiled "$U" $R5 -gno-inline-line-tables direct.m
compiled "$U" $R5 -Wwrite-strings strings.m
printf '.globl _assembled\n_assembled:\n  ret\n' >"$U/assembled.s"; compiled "$U" $R5 assembled.s
mv "$U/same.m" "$U/renamed.m"; compiled "$U" $R5 renamed.m; mv "$U/renamed.m" "$U/same.m"
app all "$U"/*.o
cp "$U/plain.m" "$U/twin.m"; compiled "$U" $R5 -fobjc-arc twin.m
app twin "$U/twin.o"
# the receipt's missing.m is another text, and its same.m is what renamed.m was
mkdir -p "$T/other"; sed 's/hash/ hash/' "$U/missing.m" >"$T/other/missing.m"
set --; for u in "$U"/*.m; do [ "$u" = "$U/missing.m" ] || set -- "$@" --unit "$u"; done
receipt "$T/all.receipt" "$@" --unit "$T/other/missing.m" --arc "$U/arc.m" --arc "$U/twin.m" --arc "$U/unread_noarc.m"

analyze all --dsym "$T/all.dSYM"
is analyzed_without_the_option 0 "$rc"
cp "$T/report" "$T/without"
analyze all --dsym "$T/all.dSYM" --own-source-receipt "$T/all.receipt"
is analyzed_with_the_option 0 "$rc"
unbound >"$T/unbound"
is binds_every_unit 5 "$(bound)"
for u in plain:binds_every_unit arc:binds_arc_unit quiet:last_arc_flag_counts flagged:binds_unit_with_allowed_flags renamed:binds_by_text_not_by_name; do
  if [ "$(bound)" = 5 ] && ! grep "^${u%:*}\.m: " "$T/unbound" >/dev/null; then pass "${u#*:}"; else fail "${u#*:}: $(grep "^${u%:*}\.m: " "$T/unbound")"; fi
done
# left CASE NAME REASON: the report names the unit, and says REASON
left() { if grep -F -- "$2.${4:-m}: $3" "$T/unbound" >/dev/null; then pass "$1"; else fail "$1: '$(grep "^$2\.m: " "$T/unbound")', want '$3'"; fi; }
left unit_missing_from_receipt missing "no text of the receipt has its MD5, $(md5of "$U/missing.m")"
left dwarf4_unit dwarf4 'its line table is DWARF 4, not 5'
left unit_compiled_with_D define 'compiled with -D'
left unit_compiled_with_Wp_D wp 'compiled with -Wp,-DUNUSED=1'
left unit_compiled_with_long_include include 'compiled with -include'
left unit_with_unlisted_flag unlisted 'compiled with -funsigned-char'
left unit_with_two_inputs two_a 'its recorded command line names two input files, two_a.m and two_b.m'
left unit_with_two_inputs two_b 'its recorded command line names two input files, two_a.m and two_b.m'
left unit_compiled_as_objcxx objcxx 'its language is not Objective-C'
left arc_mismatch unread_arc 'compiled with ARC, but the receipt read it without'
left arc_mismatch unread_noarc 'compiled without ARC, but the receipt read it with'
left unit_without_recorded_flags unrecorded 'it records no command line'
left unit_compiled_as_preprocessor_output cppout 'compiled with -x objective-c-cpp-output'
left unit_without_inline_line_tables direct 'compiled with -gno-inline-line-tables'
left unit_with_const_strings strings 'compiled with -Wwrite-strings'
left assembly_unit assembled 'it has no line table that names a file' s
is no_other_unit_is_unbound 16 "$(wc -l <"$T/unbound" | tr -d ' ')"
sed 's/, "own_source_receipt": {.*, "closed": 0}//' "$T/report" >"$T/stripped"
if cmp -s "$T/without" "$T/stripped" && ! cmp -s "$T/without" "$T/report" && ! grep own_source "$T/without" >/dev/null
then pass option_adds_its_key_alone; else fail option_adds_its_key_alone; fi
is receipt_is_named_by_its_sha256 1 "$(grep -c "\"own_source_receipt\": {\"sha256\": \"$(if command -v sha256sum >/dev/null 2>&1; then sha256sum "$T/all.receipt"; else shasum -a 256 "$T/all.receipt"; fi | cut -c1-64)\"" "$T/report")"

analyze twin --dsym "$T/twin.dSYM" --own-source-receipt "$T/all.receipt"
is binds_one_text_read_with_and_without_arc '0 1' "$rc $(bound)"

# spec: only the x86_64 slice binds, and only its units are reported
app one "$U/plain.o"
"$T/makefat" "$T/app/fat" "$T/app/all" 0x1000007 3 12 "$T/app/one" 0x100000c 0 14 >/dev/null &&
  "$T/makefat" "$T/fat.dwarf" "$T/all.dSYM/Contents/Resources/DWARF/all" 0x1000007 3 12 \
    "$T/one.dSYM/Contents/Resources/DWARF/one" 0x100000c 0 14 >/dev/null || stop makefat
analyze fat --dsym "$T/fat.dwarf" --own-source-receipt "$T/all.receipt"
unbound >"$T/fat.unbound"
if [ "$rc $(bound)" = '0 5' ] && cmp -s "$T/unbound" "$T/fat.unbound"; then pass binds_universal_app_with_unbound_arm64
else fail "binds_universal_app_with_unbound_arm64: exit $rc, $(bound) bound"; fi

# spec: objc_own_unit gives the receipt unit whose text and ARC the compile unit has, in the slice asked for, whatever
#       the names. The labels' order isn't their MD5s'; one.dSYM stands for an unbound arm64 slice, before the others.
"$T/makefat" "$T/second.dwarf" "$T/one.dSYM/Contents/Resources/DWARF/one" 0x100000c 0 14 \
  "$T/all.dSYM/Contents/Resources/DWARF/all" 0x1000007 3 12 >/dev/null &&
  "$T/makefat" "$T/pair.dwarf" "$T/all.dSYM/Contents/Resources/DWARF/all" 0x1000007 3 12 \
    "$T/twin.dSYM/Contents/Resources/DWARF/twin" 0x1000007 8 12 >/dev/null || stop makefat
awk -F"$TAB" '$1 == "unit" { print $4 }' "$T/all.receipt" >"$T/md5s"
if LC_ALL=C sort -c "$T/md5s" 2>/dev/null; then fail 'labels in the order of their MD5s'; fi
# labels CASE DWARF WANT: "ARCH NAME LABEL" of each unit, but for x86_64's unbound ones
labels() {
  driver "$T/out" --bound "$T/all.receipt" "$2"
  is "$1" "0 $3" "$rc $(awk -F"$TAB" '$1 == "bound" && ($2 != "x86_64" || $4 != "-") { print $2, $3, $4 }' "$T/out" | LC_ALL=C sort | tr '\n' '|')"
}
ALL='x86_64 arc.m arc.m|x86_64 flagged.m flagged.m|x86_64 plain.m plain.m|x86_64 quiet.m quiet.m|x86_64 renamed.m same.m|'
labels labels_of_two_x86_64_slices "$T/pair.dwarf" "${ALL}x86_64h twin.m twin.m|"
labels labels_after_an_arm64_slice "$T/second.dwarf" "arm64 plain.m -|$ALL"
is an_unbound_unit_has_no_label 16 "$(awk -F"$TAB" '$2 == "x86_64" && $4 == "-"' "$T/out" | wc -l | tr -d ' ')"

# refused CASE CODE PATTERN: the last analysis was exit 4, for CODE alone, and says PATTERN
refused() {
  if [ "$rc" = 4 ] && [ -s "$T/err" ] && ! grep -v "^objc-compat: $2: " "$T/err" >/dev/null && grep -e "$3" "$T/err" >/dev/null &&
    grep "\"code\": \"$2\"" "$T/report" >/dev/null; then pass "$1"; else fail "$1: exit $rc"; fi
}
sed 's/hash\]/hash ]/' "$U/plain.m" >"$T/other/plain.m"
receipt "$T/edited.receipt" --unit "$T/other/plain.m"
analyze one --dsym "$T/one.dSYM" --own-source-receipt "$T/edited.receipt"
refused edited_after_build own-source-unbound "plain\.m: no text of the receipt has its MD5, $(md5of "$U/plain.m")"
is the_report_names_them_too "0 1" "$(bound) $(unbound | grep -c '^plain\.m: ')"
receipt "$T/one.receipt" --unit "$U/plain.m"
cp "$BX/unit.m" "$BX/unit.h" "$T/other/"
compiled "$T/other" $R5 -DNAME=plain unit.m
app original "$T/other/unit.o"
analyze original --dsym "$T/original.dSYM" --own-source-receipt "$T/one.receipt"
refused original_file_compiled own-source-unbound 'unit\.m: its line table names 2 files.*clang -E -P'
analyze one --dsym "$T/original.dSYM" --own-source-receipt "$T/one.receipt"
refused wrong_dsym dsym-mismatch x86_64
sed "s/^tool${TAB}.*/tool${TAB}$X64/" "$T/one.receipt" >"$T/r"
analyze one --dsym "$T/one.dSYM" --own-source-receipt "$T/r"
refused other_tool own-source-tool-mismatch 'not this drydock-objc'
head -c $(($(wc -c <"$T/one.receipt") - 5)) "$T/one.receipt" >"$T/r"
analyze one --dsym "$T/one.dSYM" --own-source-receipt "$T/r"
refused truncated_receipt malformed-own-source-receipt 'not newline-terminated text'
sed '$d' "$T/one.receipt" >"$T/r"
analyze one --dsym "$T/one.dSYM" --own-source-receipt "$T/r"
refused receipt_without_its_last_line malformed-own-source-receipt 'no end line'
cut_anywhere a_written_receipt_cut_at_every_line "$T/one.receipt"
analyze one --own-source-receipt "$T/one.receipt"
[ "$rc" = 2 ] && [ ! -e "$T/report" ] && grep -- '--own-source-receipt needs --dsym' "$T/err" >/dev/null && pass needs_dsym || fail "needs_dsym: exit $rc"
analyze one --dsym "$T/one.dSYM" --own-source-receipt "$T/one.receipt" --own-source-receipt "$T/one.receipt"
is option_given_twice 2 "$rc"

# spec: without the option, a report's bytes are what they were; objc-report-parity-test.sh compares the other fixtures
for n in classify merged closure; do
  rm -f "$T/report"
  "$DRYDOCK_OBJC" analyze --artifact "$HERE/parity/root/bin/$n" --root "$HERE/parity/root" --references "$ROOT/reference/objc" --mode inventory \
    --analyzer-id drydock-objc-parity --report "$T/report" 2>"$T/err" || :
  is report_identical_without_option "$(awk -F'\t' -v n=$n '$1 == n { print $2 }' "$HERE/parity/digests.tsv")" "$(shasum -a 256 "$T/report" | cut -c1-64)"
done
fi
[ "$fails" = 0 ] || { echo "objc-own-source-test: $fails failed"; exit 1; }
passed=1
echo 'PASS: objc-own-source-test.sh'
