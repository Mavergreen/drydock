#!/bin/sh
# platform: host-agnostic -- builds the fixtures with clang22, lld and its dsymutil, and parses the .dSYM; own-receipt
#           loads the pinned clang22's libclang, on a Mac and on Linux
# spec: src/objc/dwarf-info.h -- a .dSYM's compile units with their source's MD5, flags and line rows, and the row that
#       governs an address; what can't be read gives a unit no files, and what is in doubt is ambiguous.
# spec: src/objc/own-source.h, src/objc/main.c --own-source-receipt -- a unit is bound to a receipt when its one source file has a
#       receipt text's MD5 and its recorded command line compiles that text as own-receipt read it; the report names every
#       other unit, and with none bound the exit is 4. An open send that has one typed row at its place is closed by it, as is
#       one to an id<...> whose protocol requires the method in 10.9; the only row at a place gives a selector that the binary
#       doesn't. Any doubt leaves it open and says why, and a row at odds with what the binary measured is exit 4.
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

# driver OUTPUT ARG...: the driver under 60 seconds of its own CPU time, which a busy host doesn't use up, and a limit of
# memory, where the host enforces one, with what it frees overwritten unless $plain; exit in $rc.
# platform: a sanitized driver reserves far more address space than the limit.
plain=
driver() {
  driver_out=$1; shift
  rc=0
  ( [ -n "${DRYDOCK_OBJC_UNITS_SANITIZED:-}" ] || ulimit -v 4000000 2>/dev/null || :
    [ -n "$plain" ] || export MallocScribble=1 MALLOC_PERTURB_=85
    ulimit -t 60
    exec perl -e 'alarm shift; exec @ARGV or die "$ARGV[0]: $!\n"' 900 "$D" "$@" ) >"$driver_out" 2>"$T/err" || rc=$?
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
  # Some guest head implementations reject -c 0; the first cut is empty.
  if [ "$at" -eq 0 ]; then : >"$T/cut/line"
  else head -c "$at" "$T/raw/line" >"$T/cut/line"; fi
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
# spec: a unit whose ARC no text has doesn't walk its MD5's other texts: that too runs past the 60 seconds, of which
#       overwriting what is freed would take half
perl -e 'my ($head, $x64, $md5) = @ARGV; $head =~ tr/|/\n/; print $head;
  printf "unit\tu%06d.m\t%s\t%s\tarc\n", $_, $x64, $md5 for 0 .. 199999; print "end\t200004\n"' "$HEAD" "$X64" "$A32" >"$T/r"
plain=1; many many_texts_of_one_md5 "\$str = qq(\0c -c a.m\0c -c a.m -fobjc-arc\0); recorded(q(a), table([q(A)], $S), \$_ ? 1 : 10) for 0 .. 150000"; plain=
is many_texts_of_one_md5 '0 1 150000' "$rc $(grep -c "${TAB}u000000\.m$" "$T/out") $(grep -c "${TAB}-$" "$T/out")"

# ---- units bound in an artifact --------------------------------------------------------------------------------------

# platform: these cases run drydock-objc, which no sanitized build replaces, so objc_own_source runs them alone.
if [ -z "${DRYDOCK_OBJC_UNITS_SANITIZED:-}" ]; then
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
BX="$HERE/fixtures/own-source/bind"
if [ "$(uname -s)" = Darwin ]; then gate_test "${DRYDOCK_OBJC_ARCH:-$(uname -m)}"; fi
RECEIPT_CLANG=$(sh "$HERE/lib/fetch-clang-prefix.sh" "$ROOT/components/objc-receipt-clang") || stop 'cannot fetch the pinned receipt clang'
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
# analyze NAME ARG...: exit in $rc, $T/report and $T/err, by the facts in $REFS
REFS=$ROOT/reference/objc
analyze() {
  analyze_of=$1; shift
  rm -f "$T/report"
  rc=0; "$DRYDOCK_OBJC" analyze --artifact "$T/app/$analyze_of" --root "$T/app" --references "$REFS" --report "$T/report" \
    "$@" 2>"$T/err" || rc=$?
}
# bound: the count; unbound: NAME: REASON of each
bound() { sed -n 's/.*"own_source_receipt": {"sha256": "[0-9a-f]*", "bound": \([0-9a-z]*\),.*/\1/p' "$T/report"; }
unbound() { perl -0ne 'if (/"own_source_receipt": \{"sha256": "[0-9a-f]+", "bound": \w+, "unbound": \[(.*?)\], "closed": \d+\}/s) {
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
is receipt_is_named_by_its_sha256 1 "$(grep -c "\"own_source_receipt\": {\"sha256\": \"$(if command -v sha256sum >/dev/null 2>&1; then sha256sum "$T/all.receipt"; else shasum -a 256 "$T/all.receipt"; fi | cut -c1-64)\"" "$T/report")"

# spec: where no row closes a send, the option adds its input, three limits, its count and a clause to an open send's reason, and nothing else
sed -e '/^send/d' -e '$d' "$T/all.receipt" >"$T/r"; ended
analyze all --dsym "$T/all.dSYM" --own-source-receipt "$T/r"
sed -e 's/, "own_source_receipt": {.*, "closed": 0}//' -e 's/, "a send closed by the artifact.s own source [^"]*", "the own source is [^"]*", "both sends of d\[x\]\[y\] [^"]*"//' -e 's/, "own-source": 0//' \
  -e 's/; own source: [^";)]*//' "$T/report" >"$T/stripped"
if [ "$rc" = 0 ] && cmp -s "$T/without" "$T/stripped" && [ "$(grep -c '; own source: ' "$T/report")" = 21 ] && ! grep -E 'own.source' "$T/without" >/dev/null
then pass option_adds_its_own_alone; else fail option_adds_its_own_alone; fi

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

# ---- the build that drydock-objc(1) shows ----------------------------------------------------------------------------

# spec: man/drydock-objc.1 -- the commands of "Types from the artifact's own source", run as printed, close every send of a
#       program that keeps to that section's advice, one unit of it ARC
DOC=$T/documented
mkdir -p "$DOC/bin" "$DOC/clang22/bin"
ln -s "$RECEIPT_CLANG/lib" "$DOC/clang22/lib"
cp "$HERE/fixtures/own-source/documented/"*.m "$DOC/"
printf '#!/bin/sh\nexec "%s" "$@"\n' "$CC" >"$DOC/clang22/bin/clang"
printf '#!/bin/sh\nexec "%s" "$@"\n' "$DSYMUTIL" >"$DOC/clang22/bin/dsymutil"
# another clang is the first that PATH has, until the page's commands say otherwise
for x in clang dsymutil; do printf '#!/bin/sh\necho "another %s" >&2\nexit 1\n' "$x" >"$DOC/bin/$x"; done
# a build tree has no installed reference set
cat >"$DOC/bin/drydock-objc" <<EOF
#!/bin/sh
[ "\$1" != analyze ] || set -- "\$@" --references "$ROOT/reference/objc"
exec "$DRYDOCK_OBJC" "\$@"
EOF
chmod +x "$DOC/bin/"* "$DOC/clang22/bin/"*
awk '/^\.SS / { here = /own source$/ } here && /^\.nf$/ { on = 1; next } /^\.fi$/ { on = 0 } here && on' "$ROOT/man/drydock-objc.1" |
  sed -e 's/\\-/-/g' -e 's/\\(aq/'"'"'/g' -e 's/\\(ha/^/g' >"$DOC/commands"
is the_page_shows_a_build '2 1 1 1 1' "$(for c in '^clang.* -c ' '^clang.*-framework' '^dsymutil' '^drydock-objc own-receipt' '^drydock-objc analyze'; do grep -c -e "$c" "$DOC/commands" || :; done | tr '\n' ' ' | sed 's/ $//')"
rc=0
( cd "$DOC" && PATH=$DOC/bin:/usr/bin:/bin CLANG=$DOC/clang22 SDK=$SDK sh -eu commands ) >"$T/out" 2>"$T/err" || rc=$?
cp "$DOC/a.json" "$T/report" 2>/dev/null || :
is the_documented_build_passes_strict '0 2 16' "$rc $(bound) $(grep -c '"receiver_closure": "own-source".*"verdict": "floor-supported"' "$T/report" || :)"
# spec: the page's edit of the ARC unit is of the SDK's text alone, and gives the code that the original gives; without it, the text doesn't compile
as_object() { ( cd "$DOC" && env -i PATH=/usr/bin:/bin "$CC" -Os -w -fobjc-arc -c "$1" -o "$2" ) 2>"$T/err"; }
mkdir -p "$DOC/unedited"; cp "$DOC/build/b.i" "$DOC/unedited/b.m"
is the_edit_is_of_eight_lines 8 "$(diff "$DOC/build/b.i" "$DOC/build/b.m" | grep -c '^> __strong ')"
if ! as_object unedited/b.m unedited.o && grep 'no explicit ownership' "$T/err" >/dev/null; then pass the_edit_is_needed; else fail the_edit_is_needed; fi
if as_object b.m original.o && as_object build/b.m edited.o && cmp "$DOC/original.o" "$DOC/edited.o" 2>"$T/err"; then pass the_edit_changes_no_code; else fail the_edit_changes_no_code; fi

# ---- sends that the source closes ------------------------------------------------------------------------------------

FX5="$HERE/fixtures/own-source/close"
C5=$T/close
mkdir -p "$C5"
# unit NAME SOURCE FLAGS...: $C5/NAME.m, SOURCE.m preprocessed with the FLAGS that are -D, and NAME.o, compiled with the rest
unit() {
  unit_name=$1 unit_of=$2 unit_d= unit_f=; shift 2
  for f in "$@"; do case $f in -D*) unit_d="$unit_d $f" ;; *) unit_f="$unit_f $f" ;; esac; done
  env -i PATH=/usr/bin:/bin "$CC" -E -P $unit_d "$FX5/$unit_of.m" -o "$C5/$unit_name.m" 2>"$T/err" || stop "$unit_name does not preprocess"
  compiled "$C5" $R5 $unit_f "$unit_name.m"
}
# linked NAME LDFLAGS UNIT...: $T/app/NAME of those units' objects, and $T/NAME.dSYM
linked() {
  linked_as=$1 linked_with=$2; shift 2
  for u in "$@"; do set -- "$@" "$C5/$u.o"; shift; done
  app "$linked_as" "$@" $linked_with -Wl,-undefined,dynamic_lookup -framework AppKit -framework Foundation
}
# closing NAME ARG...: the analysis of that app with its .dSYM and $T/close.receipt
closing() { closing_of=$1; shift; analyze "$closing_of" --dsym "$T/$closing_of.dSYM" --own-source-receipt "$T/close.receipt" "$@"; }
# sends FUNCTION SELECTOR: "KIND+CLASS CLOSURE VERDICT", or "open VERDICT", of each such send, in the order of their addresses
sends() {
  perl -ne 'BEGIN { ($f, $s) = splice @ARGV, 0, 2 } next unless /"function": "\Q$f\E"/ && /"selector": "\Q$s\E"/;
    /"site": "0x(\w+)".*"receiver": (?:"([^"]*)"|null).*"method_kind": (?:"(.)"|null).*"receiver_closure": (?:"([^"]*)"|null).*"verdict": "([^"]*)"/;
    push @o, [hex $1, defined $4 ? "$3$2 $4 $5" : "open $5"]; END { print join "|", map $_->[1], sort { $a->[0] <=> $b->[0] } @o }' -- "$1" "$2" "$T/report"
}
# why FUNCTION SELECTOR: what each such send's proof says after its first clause, "-" for nothing
why() {
  perl -ne 'BEGIN { ($f, $s) = splice @ARGV, 0, 2 } next unless /"function": "\Q$f\E"/ && /"selector": "\Q$s\E"/;
    /"site": "0x(\w+)"/; $a = hex $1; push @o, [$a, /; own source: ([^"]*)"/ ? $1 : "-"]; END { print join "|", map $_->[1], sort { $a->[0] <=> $b->[0] } @o }' \
    -- "$1" "$2" "$T/report"
}
# proves CASE FUNCTION SELECTOR TEXT: such a send's finding holds TEXT
proves() { if grep -F "\"function\": \"$2\"" "$T/report" | grep -F "\"selector\": \"$3\"" | grep -F -- "$4" >/dev/null; then pass "$1"; else fail "$1: no '$4': $(why "$2" "$3")"; fi; }
# at LABEL TEXT: LINE:COL of TEXT in that unit, where it is once
at() { awk -v t="$2" '(i = index($0, t)) { n++; r = FNR ":" i } END { print (n == 1 ? r : "not once") }' "$C5/$1"; }
NEXT=countByEnumeratingWithState:objects:count:

unit closes closes; unit opens opens; unit merged merged -O2; unit arc arc -fobjc-arc; unit agree agree; unit order order
unit paths paths -mllvm -sink-common-insts=0
unit array_peer peer -DTYPE=NSArray -DCOUNT=array_count -DSHARED=array_shared
unit map_peer peer -DTYPE=NSDictionary -DCOUNT=map_count -DSHARED=map_shared
unit set_peer peer -DTYPE=NSSet -DCOUNT=set_count -DSHARED=set_shared
unit loose peer -DTYPE=NSSet -DCOUNT=loose_count -DSHARED=loose_shared -funsigned-char
unit first folded -DFIRST; unit second folded -DSECOND=; unit static folded -DSECOND=static; unit web web
unit tested stands; unit caller inlined -DCALLER -O2 -flto; unit callee inlined -DCALLEE -DMARK= -g0 -O2 -flto
unit lost lost -mllvm -enable-tail-merge=0 -mllvm -sink-common-insts=0; unit protocols protocols
unit nodebug inlined '-DMARK=__attribute__((nodebug,always_inline))' -O2; unit pragma pragma -O2; unit proxy stands -DPROXY; unit classed stands -DCLASS
set --; for u in "$C5"/*.m; do set -- "$@" --unit "$u"; done
receipt "$T/close.receipt" "$@" --arc "$C5/arc.m"
# the link's order isn't the labels'
PEERS='set_peer array_peer map_peer'
linked closing '' closes opens merged paths loose $PEERS arc agree order
closing closing
is closing_is_analyzed '0 10' "$rc $(bound)"
[ "$rc" = 0 ] || exit 1

STR='-NSString own-source floor-supported'
COUNTS='-NSArray own-source floor-supported'
is closes_ivar_parameter_property "$STR|$STR|$STR -MyView own-source floor-supported" "$(sends '-[MyView lengths:]' length) $(sends '-[MyView lengths:]' title)"
is closes_subscript_and_forin "-NSDictionary own-source floor-supported $STR|$STR -NSArray own-source floor-supported|-NSArray own-source floor-supported" \
  "$(sends _subscript_and_forin objectForKeyedSubscript:) $(sends _subscript_and_forin length) $(sends _subscript_and_forin $NEXT)"
is closes_forin_over_property "-NSArray own-source floor-supported|-NSArray own-source floor-supported" "$(sends '-[MyView eachName]' $NEXT)"
is closes_header_inline_in_two_units "$STR $STR" "$(sends _array_shared length) $(sends _set_shared length)"
is closes_inlined_static_function '-NSArray own-source floor-supported' "$(sends _inlines count)"
is closes_category_method "$STR" "$(sends '-[NSString(Mine) twice]' length)"
is closes_arc_unit "$STR" "$(sends '-[Keeper keep:]' length)"
is closes_beside_unbraced_loop "$STR -NSArray own-source floor-supported|open unresolved" "$(sends _unbraced_loop lowercaseString) $(sends _unbraced_loop $NEXT)"
is units_alike_close_by_their_own_rows '-NSArray own-source floor-supported -NSDictionary own-source floor-supported -NSSet own-source floor-supported' \
  "$(sends _array_count count) $(sends _map_count count) $(sends _set_count count)"
is later_api_is_unsupported '-NSString own-source unsupported' "$(sends _later containsString:)"
proves later_api_names_its_release _later containsString: 'introduced 10.10'
is superclass_receiver_uses_subclass_rules '-NSObject own-source unresolved' "$(sends _superclass_receiver length)"
proves superclass_receiver_names_a_subclass _superclass_receiver length 'a class cluster or private subclass may answer'
is redeclared_class_name '-NSColor own-source unsupported' "$(sends _redeclared drydockNewer)"
proves a_closed_send_names_its_place _later containsString: "\"receiver_basis\": \"own-source receipt $(shasum -a 256 "$T/close.receipt" | cut -c1-16): message containsString: at closes.m:$(at closes.m '[s containsString:s]; }') in _later, static type NSString *\""

# spec: a function inlined without debug information gives its own sends the place of its call, so no send closes there.
#       Under -flto the calling unit's text says nothing of it: the callee's unit was only compiled without -g.
linked inlined "-O2 -flto -Wl,-object_path_lto,$T/inlined.lto.o" caller callee
closing inlined
INNER='open unresolved'
is direct_call_beside_a_subscript "$INNER|$INNER" "$(sends _shared_start objectAtIndexedSubscript:)"
is direct_call_apart_from_a_subscript "$INNER|-NSArray own-source floor-supported" "$(sends _apart objectAtIndexedSubscript:)"
is direct_method_sending_its_own_name "$INNER $INNER" "$(sends _direct_message title) $(sends _direct_property title)"
is function_call_beside_a_subscript "$INNER|$INNER" "$(sends _shared_with_function objectAtIndexedSubscript:)"
# cleaned FUNCTION: how many of its own two sends and the cleanup function's close, and as what
cleaned() { sends "$1" "$NEXT" | tr '|' '\n' | awk '!/^open unresolved$/ { n++; as = as " " $0 } END { print n + 0 as, (NR >= 4 ? "of all" : "of too few") }'; }
is cleanup_function_that_loops '1 -NSArray own-source floor-supported of all' "$(cleaned _cleaned_body)"
is cleanup_function_at_an_empty_loop '0 of all' "$(cleaned _cleaned_empty)"
linked nodebug '' nodebug
closing nodebug
is cleanup_function_with_nodebug '1 -NSArray own-source floor-supported of all' "$(cleaned _cleaned_body)"
linked pragma '' pragma
closing pragma
is cleanup_function_given_by_a_pragma '1 -NSArray own-source floor-supported of all' "$(cleaned _pragmatic)"
closing closing

# open CASE FUNCTION SELECTOR WHY: the only such send, and what is said of it
open_at() { is "$1" "open unresolved $4" "$(sends "$2" "$3") $(why "$2" "$3")"; }
two() { echo "the receipt has ${3:-2} rows for it at $1:$2, not one"; }
P=$(two opens.m "$(at opens.m 'd[x][y]')")
is nested_subscript "open unresolved|open unresolved $P|$P" "$(sends _nested_subscript objectForKeyedSubscript:) $(why _nested_subscript objectForKeyedSubscript:)"
L=$(at opens.m 'for (id o in a) for (id i in d)'); L=${L%:*}
is forin_shared_brace "-NSArray own-source floor-supported|open unresolved|open unresolved|open unresolved -|$(two opens.m "$L:21")|$(two opens.m "$L:47")|$(two opens.m "$L:47")" \
  "$(sends _shared_brace $NEXT) $(why _shared_brace $NEXT)"
is forin_do_while_body '-NSArray own-source floor-supported|open unresolved|open unresolved|open unresolved' "$(sends _do_while $NEXT)"
open_at subscript_of_call _subscript_of_call objectAtIndexedSubscript: "$(two opens.m "$(at opens.m 'list()[0]')")"
open_at subscript_of_property_of_call _subscript_of_property_of_call objectForKeyedSubscript: "$(two opens.m "$(at opens.m 'owner().map')")"
open_at id_receiver _id_receiver length "at opens.m:$(at opens.m '[o length]; }') the source gives its receiver no class: id"
open_at protocol_receiver _protocol_receiver count "at opens.m:$(at opens.m '[o count]; }') the source gives its receiver no class, and no protocol that requires its method in 10.9 as there: id<Counted>"
open_at method_of_a_qualified_classs_protocol _method_of_its_protocol applyStyle \
  "at opens.m:$(at opens.m '[v applyStyle]') the source gives its receiver no class: a method of its protocols"
is method_of_a_qualified_class '-NSView own-source floor-supported' "$(sends _method_of_its_class display)"
MERGED='the compiler gives it no line and column, as it does a call merged from two'
open_at merged_from_two_lines _two_lines length "$MERGED"
open_at merged_from_one_macro _one_macro length "$MERGED"
is merged_call_judged_by_path 'open unresolved|open unresolved -|-' "$(sends _by_path count) $(why _by_path count)"
is selector_the_binary_does_not_give 1 "$(grep '"function": "_variable_selector"' "$T/report" | grep '"selector": null.*"receiver_closure": null' | grep -c '; own source: neither the binary nor the receipt, at opens\.m:[0-9:]*, gives its selector"')"
open_at send_of_unbound_unit _loose_count count "its compile unit isn't bound to the receipt"

is downcast_wins_over_declared_type '-NSString downcast floor-supported' "$(sends _downcast length)"
is class_receiver_of_root_instance_method_agrees '+NSString measured floor-supported' "$(sends _class_receiver respondsToSelector:)"
is own_subclass_against_floor_superclass_agrees '-AgreeView measured floor-supported' "$(sends _subclass_as_ancestor display)"

# spec: the count, the three limits and the closure's name are there with the option, and only then
N=$(grep -c '"receiver_closure": "own-source"' "$T/report") || :
is closed_is_counted "$N $N" "$(sed -n 's/.*"own_source_receipt": {.*, "closed": \([0-9]*\)}.*/\1/p' "$T/report") $(sed -n 's/.*"R3": [0-9]*, "own-source": \([0-9]*\)}.*/\1/p' "$T/report")"
limits() { grep -c 'a wrong type or cast there is believed, as is an object passed as id<P> that lacks a method P requires", "the own source is taken from the object files that the .dSYM was made from: where one was rebuilt after the link, its types are another build.s, and nothing here shows it", "both sends of d\[x\]\[y\] stay open' "$T/report" || :; }
W=$(limits)
cp "$T/report" "$T/closing.report"
analyze closing --dsym "$T/closing.dSYM"
is option_adds_its_limits_and_count '1 0 0' "$W $(limits) $(grep -c own-source "$T/report" || :)"

# spec: a check of the analyzer's own from outside: of the sends that the binary closes by itself, each that has one typed
#       row in the receipt has its class or an ancestor there
awk -F'"' '/"receiver_closure": "measured"/ && !/"incoming": "/ { print }' "$T/closing.report" |
  perl -ne '/"site": "(\w+)".*"receiver": "([^"]*)".*"method_kind": "(.)", "selector": "([^"]*)"/ and print "$1\t$3\t$2\t$4\n"' >"$T/measured"
driver "$T/places" "$T/closing.dSYM" $(cut -f1 "$T/measured")
driver "$T/listing" "$T/closing.dSYM"
perl -F'\t' -lane 'if ($ARGV =~ /listing$/) { $name[$F[2]] = $F[3] if $F[0] eq "unit" }
  elsif ($ARGV =~ /places$/) { $place{$F[2]} = $name[$F[3]] . "\t$F[4]:$F[5]" if @F > 5 }
  elsif ($ARGV =~ /\.receipt$/) { push @{$row{"$F[1]\t$F[2]"}}, [@F[4 .. 7]] if $F[0] eq "send" }
  elsif ($ARGV =~ /runtime\.tsv$/) { $super{$F[1]} = $F[3] if $F[0] eq "class" }
  elsif ($ARGV =~ /\.m$/) { $super{$1} ||= $2 if /^\@interface (\w+) : (\w+)/ }
  else { my ($at, $kind, $cls, $sel) = @F; my @r = grep { $_->[1] eq $sel || $_->[1] eq "?" } @{$row{$place{$at} || "-"} || []};
    next unless @r == 1 && $r[0][3] eq "typed"; $n++; my $c = $cls; $c = $super{$c} while defined $c && $c ne $r[0][2];
    print "$at: $kind$cls $sel, the receipt $r[0][0]$r[0][2]" unless defined $c && $r[0][0] eq $kind }
  END { print "compared ", $n >= 15 ? "enough" : $n + 0 }' \
  "$T/listing" "$T/places" "$T/close.receipt" "$ROOT/reference/objc/floor-runtime.tsv" "$C5/agree.m" "$T/measured" >"$T/compared"
is source_agrees_with_every_binary_closed_send 'compared enough' "$(cat "$T/compared")"

# spec: a universal app closes as its x86_64 slice alone does, whatever is before that slice
linked others '' map_peer closes set_peer opens array_peer
linked peers '' $PEERS
P='-NSArray own-source floor-supported|-NSDictionary own-source floor-supported|-NSSet own-source floor-supported|-NSString own-source floor-supported'
"$T/makefat" "$T/app/both.app" "$T/app/others" 0x100000c 0 14 "$T/app/peers" 0x1000007 3 12 >/dev/null &&
  "$T/makefat" "$T/both.dwarf" "$T/others.dSYM/Contents/Resources/DWARF/others" 0x100000c 0 14 \
    "$T/peers.dSYM/Contents/Resources/DWARF/peers" 0x1000007 3 12 >/dev/null || stop makefat
analyze both.app --dsym "$T/both.dwarf" --own-source-receipt "$T/close.receipt"
is closes_in_a_universal_app "0 $P" "$rc $(sends _array_count count)|$(sends _map_count count)|$(sends _set_count count)|$(sends _array_shared length)"

# ---- a selector that the source alone gives

# with_rows CASE-RECEIPT SED [ROW...]: $T/$1, $T/close.receipt edited by SED, with the ROWs added
with_rows() {
  sed -e '$d' -e "$2" "$T/close.receipt" >"$T/r"; rows_to=$1; shift 2
  for row in "$@"; do printf '%s\n' "$row" | tr ';' '\t' >>"$T/r"; done
  ended; mv "$T/r" "$T/$rows_to"
}
# sorted FUNCTION SELECTOR: what sends prints, in the order of its text
sorted() { sends "$1" "$2" | tr '|' '\n' | LC_ALL=C sort | tr '\n' '|' | sed 's/|$//'; }
# lost FUNCTION: how many of its sends have no selector, and what the proof of each says, once
lost() {
  perl -ne 'BEGIN { $f = shift } next unless /"function": "\Q$f\E"/ && /"selector": null/; $n++; $w{$1}++ if /; own source: ([^"]*)"/;
    END { print join "|", $n + 0, sort keys %w }' -- "$1" "$T/report"
}
linked lost '' lost
analyze lost --dsym "$T/lost.dSYM"
is the_binary_loses_these_selectors '12 10 1 1' "$(lost _taken) $(lost _condition) $(lost _beside) $(lost _beside_a_call_by_name)"
closing lost
is selector_from_source "0 $STR|$STR|open unresolved|open unresolved" "$(lost _taken) $(sorted _taken length)"
proves its_basis_says_so _taken length 'static type NSString *; the selector is the source'"'"'s"'
proves an_id_receivers_send_says_so _taken length "own source: the selector is the source's, but at lost.m:$(at lost.m '[o length]) u0') the source gives its receiver no class: id"
is selector_from_source_of_a_loop "$COUNTS|$COUNTS|$COUNTS|$COUNTS" "$(sends _taken $NEXT)"
is selector_from_source_of_an_id_for_r1 'open floor-supported|open floor-supported' "$(sends _taken hash)"
is selector_from_source_of_a_protocol "-id<NSCopying> own-source floor-supported|-id<NSCopying> own-source floor-supported" "$(sends _taken copyWithZone:)"
# The later call of a loop whose body is an `if` without braces is at the condition's property.
THREAD='-NSThread own-source floor-supported'
is forin_condition_property_stays_open "$THREAD|$THREAD|$THREAD|$THREAD $COUNTS|$COUNTS|$COUNTS|$COUNTS|$COUNTS|$COUNTS 4" \
  "$(sends _condition isMainThread) $(sends _condition $NEXT) $(lost _condition | cut -d'|' -f1)"
is a_place_of_two_rows_gives_no_selector 4 "$(lost _condition | tr '|' '\n' | grep -c '^the binary gives no selector, and the receipt has 2 rows at lost\.m:[0-9]*:35, not one$')"
for f in beside:'send(o, which, k)[k]' beside_a_call_by_name:'((NSDictionary *('; do
  is "variable_selector_beside_a_literal_stays_open (${f%%:*})" "1|the binary gives no selector, and the receipt has 2 rows at lost.m:$(at lost.m "${f#*:}"), not one open unresolved" \
    "$(lost "_${f%%:*}") $(sends "_${f%%:*}" objectForKeyedSubscript:)"
done
L=$(at lost.m '[s length]) u0')
with_rows beside_blocked '' "send;lost.m;$L;message;?;other;-;blocked;id"
analyze lost --dsym "$T/lost.dSYM" --own-source-receipt "$T/beside_blocked"
is blocked_row_at_position_stays_open "1|the binary gives no selector, and the receipt has 2 rows at lost.m:$L, not one $STR|open unresolved|open unresolved" "$(lost _taken) $(sorted _taken length)"
with_rows unrowed "/^send${TAB}lost\.m${TAB}$L${TAB}/d"
analyze lost --dsym "$T/lost.dSYM" --own-source-receipt "$T/unrowed"
is no_row_gives_no_selector "1|the binary gives no selector, and the receipt has 0 rows at lost.m:$L, not one" "$(lost _taken)"

# ---- sends to an id<...>

linked protocols '' protocols
closing protocols
# by CASE PROTOCOL REQUIRED_BY FUNCTION SELECTOR: closed, and the proof names both protocols
by() {
  is "$1" "-id<$2> own-source floor-supported" "$(sends "$4" "$5")"
  proves "$1: its proof" "$4" "$5" "required by protocol $3 in the 10.9 SDK: -$5, sent to an id<$2>"
}
by required_protocol_method_closes NSCopying NSCopying _required_method copyWithZone:
by required_by_the_second_of_two NSCopying NSCopying _second_of_two copyWithZone:
by inherited_protocol_method_closes NSSecureCoding NSCoding _inherited_method encodeWithCoder:
by adopted_sdk_protocol_closes NSCopying NSCopying '-[Adopter item]' copyWithZone:
by adopted_sdk_protocol_closes_a_property NSCopying NSCopying '-[Adopter another]' copyWithZone:
by protocol_that_inherits_an_optional_method_closes ICDeviceDelegate ICDeviceDelegate _removed didRemoveDevice:
by another_method_of_a_doubtful_one_closes NSDecimalNumberBehaviors NSDecimalNumberBehaviors _rounding roundingMode
FAST='-id<NSFastEnumeration> own-source floor-supported'
is forin_over_a_protocol_closes "$FAST|$FAST" "$(sends _loop $NEXT)"
is protocol_row_is_not_compared_with_a_measured_class '0 -NSString measured' "$rc $(sends _measured wantsToTrackMouse | cut -d' ' -f1-2)"
# stays CASE FUNCTION SELECTOR TYPE
stays() {
  is "$1" 'open unresolved' "$(sends "$2" "$3")"
  proves "$1: its proof" "$2" "$3" "no protocol that requires its method in 10.9 as there: $4"
}
stays optional_protocol_method_stays_open _optional_method debugDescription 'id<NSObject>'
stays own_protocol_with_newer_method_stays_open _own_with_newer_method containsString: 'id<Already>'
stays own_protocol_used_only_in_a_cast_stays_open _own_only_cast brandNew 'id<OnlyCast>'
stays own_protocol_that_inherits_an_sdk_one_stays_open _own_that_inherits copyWithZone: 'id<Copied>'
stays own_protocol_reusing_sdk_name_stays_open _own_of_sdk_name mutableCopyWithZone: 'id<NSMutableCopying>'
stays own_protocol_reusing_sdk_name_stays_open _own_method_of_sdk_name brandNew 'id<NSMutableCopying>'
stays sdk_name_inheriting_an_own_protocol_stays_open _sdk_name_inherits_own writableTypesForPasteboard: 'id<NSPasteboardWriting>'
stays inheritance_that_10_9_lacks_stays_open _inherits_in_source_alone copyWithZone: 'id<NSUserInterfaceValidations>'
stays own_protocol_making_optional_required_stays_open _required_in_source_alone numberOfRowsInTableView: 'id<NSTableViewDataSource>'
stays own_protocol_making_required_optional_stays_open _optional_in_source_alone tag 'id<NSValidatedUserInterfaceItem>'
stays method_both_required_and_optional_stays_open _required_and_optional scale 'id<NSDecimalNumberBehaviors>'
stays sdk_protocol_method_newer_than_floor_stays_open _newer_method cameraDevice:didReceiveThumbnail:forItem:error: 'id<ICCameraDeviceDelegate>'
stays sdk_protocol_method_newer_than_floor_stays_open _beside_a_newer_method didRemoveDevice: 'id<ICCameraDeviceDelegate>'
open_at protocol_only_forward_declared_stays_open _declared_nowhere beginContentAccess \
  "at protocols.m:$(at protocols.m '[(id<NSDiscardableContent>)o') the source gives its receiver no class: no readable selector"
is class_adopting_only_in_a_later_sdk '-id<NSLocking> own-source unresolved' "$(sends _adopted_later lock)"
proves class_adopting_only_in_a_later_sdk_is_named _adopted_later lock "NSOpenGLContext, which the newer SDK says adopts protocol NSLocking, doesn't on the floor, and lacks -lock"
linked webkit '-framework WebKit' protocols; closing webkit
is class_adopting_on_the_floor_without_the_method "-id<NSCopying> own-source floor-supported" "$(sends _required_method copyWithZone:)"
linked scenekit '-framework SceneKit' protocols; closing scenekit
is class_adopting_a_protocol_that_inherits_it_in_a_later_sdk "-id<NSSecureCoding> own-source unresolved" "$(sends _inherited_method encodeWithCoder:)"
# spec: 4000 sends of one method take what one does to judge; judged each by itself, they run past the 30 seconds of CPU time
mkdir -p "$T/repeated"
perl -e 'print "\@protocol NSCoding\n- (void)encodeWithCoder:(id)c;\n\@end\n"; print "void f$_(id<NSCoding> o) { [o encodeWithCoder:0]; }\n" for 1 .. 4000' >"$T/repeated/repeated.m"
compiled "$T/repeated" $R5 repeated.m
app repeated "$T/repeated/repeated.o" -framework WebKit -framework Foundation
receipt "$T/repeated.receipt" --unit "$T/repeated/repeated.m"
( ulimit -t 30; analyze repeated --dsym "$T/repeated.dSYM" --own-source-receipt "$T/repeated.receipt"; exit "$rc" ) && rc=0 || rc=$?
is many_sends_to_a_protocol '0 4000' "$rc $(grep -c '"receiver": "id<NSCoding>".*"verdict": "floor-supported"' "$T/report")"
S="s/^\(send${TAB}protocols.m${TAB}$(at protocols.m 'required_method(id' | sed 's/:.*//'):[0-9]*${TAB}message${TAB}\)-/\1+/"
with_rows classwise "$S"
analyze protocols --dsym "$T/protocols.dSYM" --own-source-receipt "$T/classwise"
stays method_of_the_other_kind_stays_open _required_method copyWithZone: 'id<NSCopying>'
with_rows all_classwise "$S;s/^\(protocol${TAB}protocols\.m${TAB}NSCopying${TAB}\)-/\1+/"
analyze protocols --dsym "$T/protocols.dSYM" --own-source-receipt "$T/all_classwise"
stays method_10_9_has_of_the_other_kind_stays_open _required_method copyWithZone: 'id<NSCopying>'
with_rows undeclared "/^protocol${TAB}protocols\.m${TAB}NSCopying${TAB}/d"
analyze protocols --dsym "$T/protocols.dSYM" --own-source-receipt "$T/undeclared"
stays method_the_source_does_not_list_stays_open _required_method copyWithZone: 'id<NSCopying>'
# facts NAME SED: $REFS, 10.9's SDK facts with -[NSCopying copyWithZone:]'s row edited; no real protocol is like these two
facts() {
  cp -R "$ROOT/reference/objc" "$T/$1"
  sed "/^protocol-method${TAB}Foundation${TAB}NSCopying${TAB}-/{$2;}" "$ROOT/reference/objc/floor-sdk.tsv" >"$T/$1/floor-sdk.tsv"
  h=$(shasum -a 256 "$T/$1/floor-sdk.tsv" | cut -c1-64)
  sed "s/\(\"name\": \"floor-sdk.tsv\", \"sha256\": \"\)[0-9a-f]*/\1$h/" "$ROOT/reference/objc/manifest.json" >"$T/$1/manifest.json"
  REFS=$T/$1
}
facts both_ways 'p;s/required$/optional/'
closing protocols; stays method_10_9_has_required_and_optional_stays_open _required_method copyWithZone: 'id<NSCopying>'
facts both_kinds "p;s/${TAB}-${TAB}copy/${TAB}+${TAB}copy/"
with_rows required_of_a_class "s/^\(protocol${TAB}protocols\.m${TAB}NSCopying${TAB}\)-/\1+/"
analyze protocols --dsym "$T/protocols.dSYM" --own-source-receipt "$T/required_of_a_class"
is facts_with_both_kinds_are_read 0 "$rc"
stays source_requiring_the_other_kind_stays_open _required_method copyWithZone: 'id<NSCopying>'
closing protocols; is facts_with_both_kinds_close_the_send '-id<NSCopying> own-source floor-supported' "$(sends _required_method copyWithZone:)"
REFS=$ROOT/reference/objc
# more CASE N ROW: $T/CASE, the receipt with N more protocol rows of protocols.m, ROW with each # its number
more() {
  sed '$d' "$T/close.receipt" | awk -v n="$2" -v row="protocol;protocols.m;$3" '
    /^send/ && !done++ { gsub(";", "\t", row); for (i = 1; i <= n; i++) { r = row; gsub("#", i, r); print r } } { print }' >"$T/r"
  ended; mv "$T/r" "$T/$1"
  analyze protocols --dsym "$T/protocols.dSYM" --own-source-receipt "$T/$1"
}
# spec: what one send reads of the protocol rows is bounded; past that, it stays open
COPY='-id<NSCopying> own-source floor-supported'
more rows_to_the_limit 4095 'NSCopying;-;copyWithZone:;required'; is protocol_rows_to_the_limit "$COPY" "$(sends _required_method copyWithZone:)"
more rows_past_it 4096 'NSCopying;-;copyWithZone:;required'; stays protocol_rows_past_the_limit _required_method copyWithZone: 'id<NSCopying>'
more names_to_the_limit 63 'NSCopying;-;Empty#;inherits'; is inherited_protocols_to_the_limit "$COPY" "$(sends _required_method copyWithZone:)"
more names_past_it 64 'NSCopying;-;Empty#;inherits'; stays inherited_protocols_past_the_limit _required_method copyWithZone: 'id<NSCopying>'

# ---- an artifact that was stripped after its .dSYM was made

unit hidden folded -DFIRST -fvisibility=hidden
linked shipped '' closes hidden
# sites FUNCTION SELECTOR: the address of its first such send; at_site ADDRESS: that send's function, closure and why
sites() { grep -F "\"function\": \"$1\"" "$T/report" | grep -F "\"selector\": \"$2\"" | sed 's/.*"site": "\([^"]*\)".*/\1/' | head -1; }
at_site() { grep -F "\"site\": \"$1\"" "$T/report" | perl -ne '/"function": (null|"[^"]*").*"receiver_closure": (null|"[^"]*")/; $c = "$1 $2"; $w = /; own source: ([^"]*)"/ ? $1 : "-"; print "$c $w"'; }
receipt "$T/shipped.receipt" --unit "$C5/closes.m" --unit "$C5/hidden.m"
shipped() { analyze shipped --dsym "$T/shipped.dSYM" --own-source-receipt "$T/shipped.receipt"; }
shipped; is shipped_closes "0 2" "$rc $(bound)"
METHOD=$(sites '-[MyView lengths:]' length); HIDDEN=$(sites _first count); GLOBAL=$(sites _later containsString:)
cp "$T/app/shipped" "$T/unstripped"
"$STRIP" -S "$T/app/shipped"; shipped
is strip_of_debug_symbols_does_no_harm '"-[MyView lengths:]" "own-source" -|"_first" "own-source" -' "$(at_site "$METHOD")|$(at_site "$HIDDEN")"
cp "$T/unstripped" "$T/app/shipped"; "$STRIP" -x "$T/app/shipped"; shipped
NOSYMBOL="the artifact has no symbol at its function's start, as after strip -x: analyze it before it is stripped"
is stripped_method_says_so "null null $NOSYMBOL" "$(at_site "$METHOD")"
is stripped_function_says_so "null null $NOSYMBOL" "$(at_site "$HIDDEN")"
is a_global_function_survives_strip_x '"_later" "own-source" -' "$(at_site "$GLOBAL")"

# ---- sends in doubt

FOLDED='two functions are folded into this one'
linked folded -Wl,--icf=all first second
closing folded
is folded_functions "open unresolved $FOLDED $COUNTS" "$(sends _first count) $(why _first count) $(sends _alone count)"
( cd "$C5" && env -i PATH=/usr/bin:/bin "$CC" -Os -w -c second.m -o plain.o ) || stop plain.o
linked plainly -Wl,--icf=all first plain
closing plainly
is folded_with_a_function_of_no_debug_info "open unresolved $FOLDED" "$(sends _first count) $(why _first count)"
linked nolocals -Wl,--icf=all,-x first static
closing nolocals
open_at folded_functions_no_locals _first count 'the .dSYM has no local symbols, so two functions could be folded into this one'

# edited NAME: $T/NAME.dSYM, a copy of the .dSYM of first.o alone, its DWARF file $DW
linked lone '' first
edited() { cp -R "$T/lone.dSYM" "$T/$1.dSYM"; DW=$T/$1.dSYM/Contents/Resources/DWARF/lone; }
doubted() { analyze lone --dsym "$T/$1.dSYM" --own-source-receipt "$T/close.receipt"; }
edited same; doubted same
is unedited_copy_closes "$COUNTS $COUNTS" "$(sends _first count) $(sends _alone count)"
edited hidden
# symbol AT PACKED: AT bytes into _alone's symbol in $DW, its type at 4 and its value at 8, those bytes instead
symbol() {
  AT=$1 BE=$2 perl -0777 -pi -e '$o = 32; $o += unpack "x$o x4 V", $_ while unpack("x$o V", $_) != 2; ($s, $n, $t) = unpack "x$o x8 VVV", $_;
  for $i (0 .. $n - 1) { $x = unpack "x$s x" . 16 * $i . " V", $_;
    substr($_, $s + 16 * $i + $ENV{AT}, length($ENV{BE}) / 2) = pack("H*", $ENV{BE}), $hid++ if unpack("x$t x$x Z*", $_) eq "_alone" } die "$hid symbols\n" unless $hid == 1' "$DW" || stop "editing _alone's symbol"
}
symbol 4 2e   # a stab, as if a strip had dropped it
doubted hidden
is function_without_a_symbol "open unresolved the .dSYM has no symbol for its function, so another could be folded into it $COUNTS" \
  "$(sends _alone count) $(why _alone count) $(sends _first count)"
edited inside
symbol 8 "$("$NM" "$DW" | awk '$3 == "_alone" { print substr($1, 15) }' | { read -r low; printf '%02x' $((0x$low + 4)); })"
doubted inside
is symbol_inside_the_function 'open unresolved the .dSYM has no symbol for its function, so another could be folded into it' "$(sends _alone count) $(why _alone count)"
# section_at NAME FILE: where that section is; info FILE: where its __debug_info is
section_at() { "$OTOOL" -l "$2" | awk -v n="$1" '$1 == "sectname" { s = $2 } $1 == "offset" && s == n { print $2; exit }'; }
info() { section_at __debug_info "$1"; }
edited overlap
"$DWARFDUMP" --debug-info "$DW" | awk '/DW_TAG_subprogram/ { d = $1 } /DW_AT_name/ && /"first"/ { sub(/:.*/, "", d); print d }' >"$T/die"
# perl: first's length, after its abbreviation and its address's index, now past the start of alone
perl -0777 -pi -e 'BEGIN { ($at, $die) = splice @ARGV, 0, 2; $at += 2 + hex $die } $n = unpack "x$at V", $_;
  die "a length of $n\n" unless $n > 8 && $n < 64; substr($_, $at, 4) = pack "V", $n + 32' "$(info "$DW")" "$(cat "$T/die")" "$DW" || stop 'widening first'
doubted overlap
is chain_ambiguous "open unresolved the .dSYM has two functions, or two inlined copies, at its address $COUNTS" \
  "$(sends _alone count) $(why _alone count) $(sends _first count)"
cp -R "$T/peers.dSYM" "$T/swapped.dSYM"; DW=$T/swapped.dSYM/Contents/Resources/DWARF/peers
driver "$T/listing" "$DW"
"$DWARFDUMP" --debug-line "$DW" | sed -n 's/^debug_line\[\(0x[0-9a-f]*\)\].*/\1/p' >"$T/tables"
# perl: the last two units' DW_AT_stmt_list exchanged, each in the 32 bytes after its unit's header
perl -0777 -pi -e 'BEGIN { ($info, $lo1, $lo2, $t0, $t1, $t2) = map { /^0x/ ? hex : $_ } splice @ARGV, 0, 6 }
  for $u ([$lo1, $t1, $t2], [$lo2, $t2, $t1]) { $from = $info + $u->[0] + 12; $i = index substr($_, $from, 32), pack "V", $u->[1];
    die "no table of $u->[1]\n" if $i < 0; substr($_, $from + $i, 4) = pack "V", $u->[2] }' \
  "$(info "$DW")" $(awk -F'\t' '$1 == "unit" && $3 > 0 { print $10 }' "$T/listing") $(cat "$T/tables") "$DW" || stop 'exchanging two line tables'
analyze peers --dsym "$T/swapped.dSYM" --own-source-receipt "$T/close.receipt"
is function_and_line_in_two_units "-NSSet own-source floor-supported open unresolved the .dSYM has its function in one unit and its line in another" \
  "$(sends _set_count count) $(sends _map_count count) $(why _map_count count)"

cp -R "$T/peers.dSYM" "$T/doubled.dSYM"; DW=$T/doubled.dSYM/Contents/Resources/DWARF/peers
# perl: the last table's first DW_LNE_set_address, made the one before it's
perl -0777 -pi -e 'BEGIN { ($line, $t0, $t1, $t2) = map { /^0x/ ? hex : $_ } splice @ARGV, 0, 4 }
  $from = index($_, "\0\x09\x02", $line + $t1); $to = index($_, "\0\x09\x02", $line + $t2);
  die "no address\n" if $from < 0 || $to < 0 || $from >= $line + $t2; substr($_, $to + 3, 8) = substr($_, $from + 3, 8)' \
  "$(section_at __debug_line "$DW")" $(cat "$T/tables") "$DW" || stop 'two line tables at one address'
analyze peers --dsym "$T/doubled.dSYM" --own-source-receipt "$T/close.receipt"
is two_line_tables_at_one_address "0 -NSSet own-source floor-supported open unresolved the .dSYM has two line tables, or two parts of one, at its address" \
  "$rc $(sends _set_count count) $(sends _array_count count) $(why _array_count count)"

L=$(at array_peer.m '[o count];')
with_rows double '' "send;array_peer.m;$L;message;-;count;NSArray;typed;NSArray *"
analyze peers --dsym "$T/peers.dSYM" --own-source-receipt "$T/double"
is two_sends_same_position "open unresolved $(two array_peer.m "$L") -NSSet own-source floor-supported" "$(sends _array_count count) $(why _array_count count) $(sends _set_count count)"
with_rows unread '' "send;array_peer.m;$L;runtime;?;?;-;blocked;no readable selector" "send;set_peer.m;$L;message;?;other;-;blocked;id"
analyze peers --dsym "$T/peers.dSYM" --own-source-receipt "$T/unread"
is unread_selector_counts_and_another_one_does_not "open unresolved $(two array_peer.m "$L") -NSSet own-source floor-supported" \
  "$(sends _array_count count) $(why _array_count count) $(sends _set_count count)"
M=$(at merged.m '((c) ?'); M=${M%:*}
with_rows zero '' "send;merged.m;0:0;message;-;length;NSString;typed;NSString *" "send;merged.m;$M:0;message;-;length;NSString;typed;NSString *" \
  $(awk 'BEGIN { for (c = 1; c <= 60; c++) print "send;merged.m;0:" c ";message;-;lowercaseString;NSString;typed;NSString" }')
analyze closing --dsym "$T/closing.dSYM" --own-source-receipt "$T/zero"
is line_zero "open unresolved $MERGED open unresolved $MERGED" "$(sends _two_lines length) $(why _two_lines length) $(sends _one_macro length) $(why _one_macro length)"
is line_zero_with_a_column "open unresolved $MERGED" "$(sends _column_alone lowercaseString) $(why _column_alone lowercaseString)"

# spec: a provider's own code is never looked up; perl: the parity app's UUID, given to a .dSYM that binds
PAR=$HERE/parity
uuid() { "$OTOOL" -l "$1" | awk '$1 == "uuid" { gsub("-", "", $2); print $2; exit }'; }
edited provider
perl -0777 -pi -e 'BEGIN { ($from, $to) = map { pack "H*", $_ } splice @ARGV, 0, 2 } s/\Q$from\E/$to/ == 1 or die "no UUID\n"' \
  "$(uuid "$DW")" "$(uuid "$PAR/root/bin/body")" "$DW" || stop 'another UUID'
rm -f "$T/report"
rc=0; "$DRYDOCK_OBJC" analyze --artifact "$PAR/root/bin/body" --root "$PAR/root" --references "$ROOT/reference/objc" --report "$T/report" \
  --build-evidence "$PAR/body.evidence" --provider-prefix "$PAR/pfx" --dsym "$DW" --own-source-receipt "$T/close.receipt" 2>"$T/err" || rc=$?
is provider_code_is_never_looked_up '0 open unresolved -' "$rc $(sends ___fixture_objc_workspace_open_urls count) $(why ___fixture_objc_workspace_open_urls count)"

# ---- a source that says otherwise than the binary

S=$(at agree.m '[s length] +')
# says NAME KIND CLASS: the receipt with that receiver for [s length] of agree.m, which the binary measures as an NSString
says() { with_rows "$1" "s/^\(send${TAB}agree.m${TAB}$S${TAB}message${TAB}\)-\(${TAB}length${TAB}\)NSString/\1$2\2$3/"; analyze closing --dsym "$T/closing.dSYM" --own-source-receipt "$T/$1"; }
says array - NSArray
refused source_contradicts_binary own-source-disagreement "length: the artifact measures the receiver -NSString; the receipt at agree\.m:$S says -NSArray"
with_rows own "s/^\(send${TAB}agree.m${TAB}$(at agree.m '[v display]')${TAB}.*${TAB}\)NSView${TAB}/\1NSArray${TAB}/"
analyze closing --dsym "$T/closing.dSYM" --own-source-receipt "$T/own"
refused source_contradicts_binary_of_an_own_class own-source-disagreement 'measures the receiver -AgreeView; .* says -NSArray'
linked tested '' tested; closing tested
is test_for_a_class_unrelated_to_the_declared_one '0 -NSString downcast floor-supported' "$rc $(sends _tested_for_another_class hash)"
linked proxy '' proxy; closing proxy
is proxy_cast_to_a_class '0 -Stand measured' "$rc $(sends _proxy_as_view display | cut -d' ' -f1-2)"
linked classed '' classed; closing classed
is class_object_as_its_root_class '0 +NSString measured floor-supported' "$rc $(sends _class_as_object respondsToSelector:)"
with_rows classwise "s/^\(send${TAB}classed.m${TAB}$(at classed.m '[(NSObject *)objc_getClass')${TAB}.*${TAB}\)NSObject${TAB}/\1NSArray${TAB}/"
analyze classed --dsym "$T/classed.dSYM" --own-source-receipt "$T/classwise"
refused class_object_as_another_class own-source-disagreement 'measures the receiver +NSString; .* says -NSArray'
says kind + NSString
refused source_contradicts_binary_in_kind own-source-disagreement 'the receipt at agree\.m:.* says +NSString'
says ancestor - NSObject; is ancestor_agrees 0 "$rc"
says descendant - NSMutableString; is descendant_agrees 0 "$rc"
says unknown - DrydockNowhere; is class_of_no_known_chain_contradicts_nothing 0 "$rc"

# ---- with build evidence

SRCID='"revision": "r", "patches_sha256": "p", "features": "f"'
# evidence GUARDS POSITIONS
evidence() {
  cat >"$T/evidence" <<EOF
{"schema": 1, "kind": "objc-build-evidence", "artifact": {"path": "closing", "sha256": "$(shasum -a 256 "$T/app/closing" | cut -c1-64)"},
 "source": {$SRCID}, "crates": [{"name": "fixture", "version": "1", "checksum": "c", "disambiguator": "1234"}],
 "type_map": [], "type_evidence": [], "binding_receipt": [], "guards": [$1], "position_evidence": [$2]}
EOF
  closing closing --build-evidence "$T/evidence"
}
PLACED='{"id": "p", "symbol": "__RNvCs1234_7fixture6placed", "selectors": ["length"], "kind": "-", "class": "NSString", "position": {"form": "result", "selector": "thing"}, "source": "s"}'
evidence "{\"id\": \"g\", \"function\": \"_guarded\", \"selector\": \"containsString:\", \"guard\": \"respondsToSelector:\", \"fallback\": \"returns 0\",
  \"source\": {\"file\": \"closes.m\", \"line\": 7, \"sha256\": \"s\", $SRCID}, \"review\": {\"status\": \"reviewed\", \"reviewer\": \"A. Reviewer\", \"reason\": \"why\"}}" \
  "$PLACED"
is guarded_send_is_guarded '0 -NSString own-source guarded' "$rc $(sends _guarded containsString:)"
is position_record_of_subclass_is_no_contradiction '0 -NSString R3 floor-supported' "$rc $(sends __RNvCs1234_7fixture6placed length)"

with_rows misplaced "s/^\(send${TAB}order.m${TAB}$(at order.m '[[o thing] length]')${TAB}.*${TAB}length${TAB}\)NSObject${TAB}/\1NSArray${TAB}/"
grep "^send${TAB}order.m.*NSArray" "$T/misplaced" >/dev/null || stop 'editing the row of a position record'
cp "$T/close.receipt" "$T/kept"; cp "$T/misplaced" "$T/close.receipt"
evidence '' "$PLACED"
cp "$T/kept" "$T/close.receipt"
is reviewed_record_is_not_compared '0 -NSString R3 floor-supported' "$rc $(sends __RNvCs1234_7fixture6placed length)"

# ---- with an overlay

# In a subshell, as the overlay helpers have names of their own for what is above.
(
  FULL="$ROOT/reference/objc" REF="$ROOT/reference/objc" ARTIFACTS=$T T=$T/overlay
  mkdir -p "$T/root/bin"
  . "$HERE/lib/objc_overlay.sh"
  cut_reference "$T/reference"; REF=$T/reference
  overlay_stubs "$T/stubs"
  fixture_overlay "$T" aqua-fixture --image "$T/stubs/WebKit" --image "$T/stubs/WebKitLegacy"
  env -i PATH=/usr/bin:/bin "$CC" -dynamiclib "$C5/web.o" -Wl,-syslibroot,"$T/stubs/sys" -framework AppKit -framework Foundation -lobjc \
    "$T/stubs/WebKit" -o "$T/root/bin/web" && "$DSYMUTIL" "$T/root/bin/web" -o "$T/web.dSYM" || exit 1
  analyze "$T/root/bin/web" inventory --overlay "$T/aqua-fixture" --dsym "$T/web.dSYM" --own-source-receipt "$ARTIFACTS/close.receipt"
  [ "$rc" = 0 ] || exit 1
  cp "$T/report" "$ARTIFACTS/web.report"
) >"$T/out" 2>"$T/err" || stop 'the overlay analysis'
cp "$T/web.report" "$T/report"
is overlay_send_is_spi '-WKWebView own-source spi' "$(sends _close_view _close)"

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
