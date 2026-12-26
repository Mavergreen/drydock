#!/bin/sh
# platform: host-agnostic -- builds the fixtures with clang22, lld and its dsymutil, and parses the .dSYM alone
# spec: src/objc/dwarf-info.h -- a .dSYM's compile units with their source's MD5, flags and line rows, and the row that
#       governs an address; what can't be read gives a unit no files, and what is in doubt is ambiguous.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC_UNITS_DRIVER:?names the built objc-units-driver (CTest sets it)}"
: "${DRYDOCK_OBJC_INLINE_DRIVER:?names the built objc-inline-driver (CTest sets it)}"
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

[ "$fails" = 0 ] || { echo "objc-own-source-test: $fails failed"; exit 1; }
passed=1
echo 'PASS: objc-own-source-test.sh'
