#!/bin/sh
# platform: host-agnostic -- builds the fixture with clang22 (ThinLTO, lld) and its dsymutil; the reader parses the
#           .dSYM alone, and llvm-dwarfdump only states the facts it is checked against.
# spec: src/objc/dwarf-info.h -- every subprogram with code and every inlined copy in a .dSYM, with its ranges and
#       linkage name, nested as the DIE tree nests them; malformed DWARF refused whole.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC_INLINE_DRIVER:?names the built objc-inline-driver (CTest sets it)}"
D=$DRYDOCK_OBJC_INLINE_DRIVER
FX="$HERE/fixtures/inline"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-inline-map-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/err" ] || tail -5 "$T/err" >&2; exit 1; }

LEAF=__RNvCs1In_7fixture4leaf MID=__RNvCs1In_7fixture3mid OUTER=__RNvCs1In_7fixture5outer
REMOTE=__RNvCs1In_7fixture6remote

# spec: build NAME CC FLAGS...: $T/NAME linked by lld from app.c and other.c under ThinLTO, and $T/NAME.dSYM
build() {
  n=$1 cc=$2; shift 2
  mkdir -p "$T/$n.lto"
  # platform: env -i keeps CPATH and SDKROOT from steering the fixture away from the pinned SDK.
  env -i PATH=/usr/bin:/bin "$cc" -g -O2 -flto=thin "$@" -c "$FX/app.c" -o "$T/$n.app.o" &&
  env -i PATH=/usr/bin:/bin "$cc" -g -O2 -flto=thin "$@" -c "$FX/other.c" -o "$T/$n.other.o" &&
  env -i PATH=/usr/bin:/bin "$cc" -O2 -flto=thin "$T/$n.app.o" "$T/$n.other.o" -lobjc -o "$T/$n" \
    -Wl,-object_path_lto,"$T/$n.lto" &&
  "$DSYMUTIL" "$T/$n" -o "$T/$n.dSYM" 2>"$T/err"
}

# spec: facts ARCH DSYM: what llvm-dwarfdump says, in the driver's form: each subprogram with code and each inlined
#       copy, one line per non-empty range, its chain of NAME@DIE from the subprogram down, NAME the linkage name
#       reached through abstract_origin and specification, or "-".
facts() {
  "$DWARFDUMP" --debug-info "$2" | awk -v arch="$1" '
    function hx(s) { sub(/^0x0*/, "", s); return "0x" (s == "" ? "0" : s) }
    function name(o,   h) { for (h = 0; h < 16 && !(o in link) && (o in ref); h++) o = ref[o]; return (o in link) ? link[o] : "-" }
    /^0x[0-9a-f]+: +(DW_TAG_|NULL)/ {
      inr = 0
      if ($2 == "NULL") next
      n++; off[n] = hx(substr($1, 1, length($1) - 1)); tag[n] = $2
      match($0, /DW_TAG_/); depth[n] = (RSTART - 13) / 2
      next
    }
    inr && /^ *\[0x[0-9a-f]+, 0x[0-9a-f]+\)/ {
      s = $0; gsub(/[][(),]/, " ", s); split(s, w, " "); nr[n]++; rlo[n, nr[n]] = hx(w[1]); rhi[n, nr[n]] = hx(w[2]); next
    }
    { inr = 0 }
    $1 == "DW_AT_low_pc" { lo[n] = hx(substr($2, 2, length($2) - 2)) }
    $1 == "DW_AT_high_pc" { hi[n] = hx(substr($2, 2, length($2) - 2)) }
    $1 == "DW_AT_ranges" { inr = 1; ranged[n] = 1 }
    $1 == "DW_AT_linkage_name" || $1 == "DW_AT_MIPS_linkage_name" { s = $2; gsub(/[("")]/, "", s); link[off[n]] = s }
    $1 == "DW_AT_abstract_origin" || ($1 == "DW_AT_specification" && !(off[n] in ref)) { ref[off[n]] = hx(substr($2, 2)) }
    END {
      for (i = 1; i <= n; i++) {
        cur = depth[i] ? encl[depth[i] - 1] : ""
        code = ranged[i] || ((i in lo) && (i in hi))
        node = (tag[i] == "DW_TAG_subprogram" && code) || (tag[i] == "DW_TAG_inlined_subroutine" && cur != "")
        chain[i] = (node ? (tag[i] == "DW_TAG_inlined_subroutine" ? chain[cur] " " : "") name(off[i]) "@" off[i] : "")
        encl[depth[i]] = node ? i : cur
        if (!node || !code) continue
        if (!ranged[i]) { nr[i] = 1; rlo[i, 1] = lo[i]; rhi[i, 1] = hi[i] }
        for (k = 1; k <= nr[i]; k++) if (rlo[i, k] != rhi[i, k]) print arch, rlo[i, k], rhi[i, k], chain[i]
      }
    }' | LC_ALL=C sort
}

# spec: expect_chains FACTS: for every range start and last byte, the chain of the deepest range in FACTS holding it.
expect_chains() {
  awk '
    function num(s,   v, i, c) { v = 0; s = tolower(substr(s, 3)); for (i = 1; i <= length(s); i++) { c = index("0123456789abcdef", substr(s, i, 1)) - 1; v = v * 16 + c } return v }
    function hx(v,   s, d) { s = ""; do { d = v % 16; s = substr("0123456789abcdef", d + 1, 1) s; v = (v - d) / 16 } while (v > 0); return "0x" s }
    { n++; a[n] = $1; l[n] = num($2); h[n] = num($3); c = $0; sub(/^[^ ]+ [^ ]+ [^ ]+ /, "", c); ch[n] = c; len[n] = NF - 3 }
    END {
      for (i = 1; i <= n; i++) { q[l[i]] = a[i]; q[h[i] - 1] = a[i] }
      for (x in q) {
        best = 0
        for (i = 1; i <= n; i++) if (a[i] == q[x] && l[i] <= x + 0 && x + 0 < h[i] && (!best || len[i] > len[best])) best = i
        print q[x], hx(x + 0), ch[best]
      }
    }' "$1" | LC_ALL=C sort
}

# spec: check NAME ARCH: the driver's ranges, and its chains at every range's ends, equal llvm-dwarfdump's facts.
check() {
  facts "$2" "$T/$1.dSYM" >"$T/$1.want"
  [ -s "$T/$1.want" ] || fail "$1: llvm-dwarfdump states no ranges"
  rc=0; "$D" "$T/$1.dSYM" >"$T/$1.got" 2>"$T/err" || rc=$?
  [ "$rc" = 0 ] || fail "$1: driver exit $rc"
  LC_ALL=C sort "$T/$1.got" -o "$T/$1.got"
  diff "$T/$1.want" "$T/$1.got" >"$T/err" || fail "$1: the driver's ranges are not llvm-dwarfdump's"
  expect_chains "$T/$1.want" >"$T/$1.qwant"
  "$D" "$T/$1.dSYM" $(awk '{ print $2 }' "$T/$1.qwant") | LC_ALL=C sort >"$T/$1.qgot"
  diff "$T/$1.qwant" "$T/$1.qgot" >"$T/err" || fail "$1: objc_inline_chain disagrees with the deepest range"
}

# spec: copies NAME PREFIX: the distinct copies (NAME@DIE) one level below the chain PREFIX, one per line.
copies() { awk -v p="$2" '{ c = $4; for (i = 5; i < NF; i++) c = c " " $i } NF > 4 && c == p { print $NF }' "$T/$1.got" | sort -u; }
names() { sed 's/@0x[0-9a-f]*//g' "$1"; }

for v in 4 5; do
  build "v$v" "$CC" -gdwarf-$v || fail "v$v: building the fixture"
  check "v$v" x86_64
  # spec: outer holds two copies of mid and one of leaf, each mid one leaf, each mid two ranges (its cold call)
  outer=$(awk -v o="$OUTER" 'NF == 4 && $4 ~ "^" o "@" { print $4 }' "$T/v$v.got" | sort -u)
  [ "$(echo "$outer" | wc -l | tr -d ' ')" = 1 ] || fail "v$v: outer is not one subprogram: $outer"
  mids=$(copies "v$v" "$outer" | grep "^$MID@") || fail "v$v: no mid inlined into outer"
  [ "$(echo "$mids" | wc -l | tr -d ' ')" = 2 ] || fail "v$v: outer holds $(echo "$mids" | wc -l) copies of mid, want 2"
  [ "$(copies "v$v" "$outer" | grep -c "^$LEAF@")" = 1 ] || fail "v$v: outer does not hold one copy of leaf"
  [ "$(copies "v$v" "$outer" | wc -l | tr -d ' ')" = 3 ] || fail "v$v: outer holds other copies: $(copies "v$v" "$outer")"
  for m in $mids; do
    [ "$(copies "v$v" "$outer $m" | grep -c "^$LEAF@")" = 1 ] || fail "v$v: mid copy $m does not hold one leaf"
    [ "$(awk -v c="$outer $m" '$4 " " $5 == c && NF == 5' "$T/v$v.got" | wc -l | tr -d ' ')" = 2 ] ||
      fail "v$v: mid copy $m does not have two ranges (DW_AT_ranges)"
  done
  # spec: remote's copy of leaf names leaf through DW_FORM_ref_addr, into app.c's unit
  far=$(awk -v r="$REMOTE" -v l="$LEAF" 'NF == 5 && $4 ~ "^" r "@" && $5 ~ "^" l "@" { print $5 }' "$T/v$v.got")
  [ -n "$far" ] || fail "v$v: remote holds no copy of leaf"
  "$DWARFDUMP" --debug-info --show-form "$T/v$v.dSYM" >"$T/v$v.forms"
  awk -v o="${far#*@}" '/^0x/ { split($1, w, ":"); d = w[1]; sub(/^0x0*/, "0x", d) } d == o && /DW_AT_abstract_origin \[DW_FORM_ref_addr\]/' \
    "$T/v$v.forms" | grep . >/dev/null || fail "v$v: remote's copy of leaf ($far) is not a cross-unit reference"
  # spec: the bundle and its DWARF Mach-O are one input
  "$D" "$T/v$v.dSYM/Contents/Resources/DWARF/v$v" | LC_ALL=C sort >"$T/v$v.bare"
  cmp "$T/v$v.got" "$T/v$v.bare" >/dev/null || fail "v$v: the bundle and its DWARF file read differently"
done
names "$T/v4.got" | awk '{ $2 = ""; $3 = ""; print }' | sort >"$T/v4.shape"
names "$T/v5.got" | awk '{ $2 = ""; $3 = ""; print }' | sort >"$T/v5.shape"
cmp "$T/v4.shape" "$T/v5.shape" >/dev/null || fail 'DWARF 4 and 5 give different chains'

# spec: a fat .dSYM gives each slice's map under its own arch.
# platform: the arm64 slice is built by $CC_ARM64 where clang22 targets arm64; elsewhere (10.9's clang22 has no
#           AArch64 backend) it is the x86_64 DWARF file under arm64's cputype, as objc-provider-test.sh's fat
#           consumer is.
if [ -x "${DRYDOCK_MAKEFAT:-}" ]; then cp "$DRYDOCK_MAKEFAT" "$T/makefat"
else "$HOST_CC" -O2 -o "$T/makefat" "$ROOT/tests/makefat.c" || fail 'building makefat'; fi
if build a64 "$CC_ARM64" 2>/dev/null; then
  check a64 arm64
  arm="$T/a64.dSYM/Contents/Resources/DWARF/a64"
else
  arm="$T/v4.dSYM/Contents/Resources/DWARF/v4"
  sed 's/^x86_64 /arm64 /' "$T/v4.got" >"$T/a64.got"
fi
mkdir -p "$T/fat.dSYM/Contents/Resources/DWARF"
"$T/makefat" "$T/fat.dSYM/Contents/Resources/DWARF/fat" "$T/v5.dSYM/Contents/Resources/DWARF/v5" 0x1000007 3 12 \
  "$arm" 0x100000c 0 14 >/dev/null || fail 'makefat'
"$D" "$T/fat.dSYM" | LC_ALL=C sort >"$T/fat.got" || fail 'the fat .dSYM: driver failed'
cat "$T/v5.got" "$T/a64.got" | LC_ALL=C sort | cmp - "$T/fat.got" >/dev/null || fail 'the fat .dSYM does not give each slice its own map'

# spec: malformed input is refused whole, exit 4 with a reason. Hand-written DWARF 4 sections, one unit: a compile
#       unit; a declaration "_x" (DIE 0xc); a subprogram (0x10) of [0x1000, 0x1010), abstract_origin 0xc by ref4;
#       in it an inlined copy (0x21) of [0x1004, 0x1008), abstract_origin 0xc by ref_addr. Each case edits it.
hex() { for b in "$@"; do printf "\\$(printf %03o "0x$b")"; done; }
ABBREV='01 11 01 00 00  02 2e 01 11 01 12 06 31 13 00 00  03 2e 00 6e 08 00 00  04 1d 00 31 10 11 01 12 06 00 00  05 0b 01 00 00
        06 2e 01 6e 08 11 01 12 06 00 00  07 2e 00 6e 08 11 01 12 06 00 00  00'
SUB='02  00 10 00 00 00 00 00 00  10 00 00 00  0c 00 00 00'
INL='04 10 00 00 00 00 00 00  04 00 00 00'
# spec: unit CASE ABBREV [BYTES...]: $T/CASE/info and abbrev, around BYTES or an existing $T/CASE/body
unit() {
  c=$1 a=$2; shift 2
  mkdir -p "$T/$c"; hex $a >"$T/$c/abbrev"
  [ $# = 0 ] || hex "$@" >"$T/$c/body"
  len=$(($(wc -c <"$T/$c/body") + 7))
  { hex $(printf '%02x %02x %02x %02x' $((len & 255)) $((len >> 8 & 255)) $((len >> 16 & 255)) $((len >> 24))) 04 00 00 00 00 00 08
    cat "$T/$c/body"; } >"$T/$c/info"
}
# spec: refused CASE REASON-FRAGMENT [INPUT]: the driver on INPUT (default --sections $T/CASE) exits 4, its reason
#       holding REASON-FRAGMENT
refused() {
  c=$1 r=$2
  rc=0; if [ $# -gt 2 ]; then "$D" "$3"; else "$D" --sections "$T/$c"; fi >"$T/out" 2>"$T/err" || rc=$?
  [ "$rc" = 4 ] || fail "$c: exit $rc, want 4"
  grep -F -- "$r" "$T/err" >/dev/null || fail "$c: no reason with '$r'"
}

# spec: positive control, the unedited unit reads.
unit good "$ABBREV" 01 03 5f 78 00 $SUB 04 0c 00 00 00 $INL 00 00
"$D" --sections "$T/good" >"$T/out" 2>"$T/err" || fail 'good: the hand-written unit is refused'
printf '%s\n' '- 0x1000 0x1010 _x@0x10' '- 0x1004 0x1008 _x@0x10 _x@0x21' | cmp - "$T/out" >/dev/null ||
  fail "good: read as $(cat "$T/out")"

unit truncated "$ABBREV" 01 03 5f 78 00 02 00 10 00 00
refused truncated 'truncated at DIE 0x10'
unit no-abbrev "$ABBREV" 01 03 5f 78 00 09 $(echo "$SUB" | cut -c5-) 04 0c 00 00 00 $INL 00 00
refused no-abbrev 'DIE 0x10 uses abbreviation code 9, which its table lacks'
unit bad-form "$(echo "$ABBREV" | sed 's/12 06 31 13/12 7f 31 13/')" 01 03 5f 78 00 $SUB 04 0c 00 00 00 $INL 00 00
refused bad-form 'unknown form 0x7f'
unit far-origin "$ABBREV" 01 03 5f 78 00 $SUB 04 ff ff ff 00 $INL 00 00
refused far-origin 'DIE 0x21 refers to 0xffffff, outside its .debug_info'
unit cycle "$ABBREV" 01 03 5f 78 00 $(echo "$SUB" | sed 's/0c 00 00 00$/21 00 00 00/') 04 10 00 00 00 $INL 00 00
refused cycle 'DIE 0x10: its abstract_origin/specification chain loops'
mkdir -p "$T/deep"
{ printf '\001'; i=0; while [ $i -lt 1100 ]; do printf '\005'; i=$((i + 1)); done
  i=0; while [ $i -lt 1101 ]; do printf '\000'; i=$((i + 1)); done; } >"$T/deep/body"
unit deep "$ABBREV"
refused deep 'nested deeper than 1024'
unit wraps "$ABBREV" 01 03 5f 78 00 02 00 ff ff ff ff ff ff ff 00 02 00 00 0c 00 00 00 00 00
refused wraps 'DIE 0x10: its high_pc wraps'

# spec: a reference inside .debug_info that lands on no DIE naming anything gives no linkage name, not a refusal.
unit unrecorded "$ABBREV" 01 03 5f 78 00 $SUB 04 05 00 00 00 $INL 00 00
"$D" --sections "$T/unrecorded" >"$T/out" 2>"$T/err" || fail 'unrecorded: refused'
printf '%s\n' '- 0x1000 0x1010 _x@0x10' '- 0x1004 0x1008 _x@0x10 -@0x21' | cmp - "$T/out" >/dev/null ||
  fail "unrecorded: read as $(cat "$T/out")"

# spec: ranges that do not nest as the DIE tree does are read, and the addresses they cover are ambiguous. Subprogram
#       _p (0x10) of [0x2000, 0x2010) with an inlined copy (0x20) of [0x2008, 0x2018), past its parent; _i (0x32) and
#       _j (0x42) both of [0x3000, 0x3010), as identical-code folding makes; _s (0x52) of [0x4000, 0x4020) with
#       overlapping sibling copies (0x62, 0x73) of [0x4004, 0x400c) and [0x4008, 0x4010).
ADDR8() { printf '%s 00 00 00 00 00 00' "$1"; }
unit nesting "$ABBREV" 01 03 5f 78 00 \
  06 5f 70 00 $(ADDR8 "00 20") 10 00 00 00  04 0c 00 00 00 $(ADDR8 "08 20") 10 00 00 00  00 \
  07 5f 69 00 $(ADDR8 "00 30") 10 00 00 00  07 5f 6a 00 $(ADDR8 "00 30") 10 00 00 00 \
  06 5f 73 00 $(ADDR8 "00 40") 20 00 00 00  04 0c 00 00 00 $(ADDR8 "04 40") 08 00 00 00 \
  04 0c 00 00 00 $(ADDR8 "08 40") 08 00 00 00  00  00
"$D" --sections "$T/nesting" >"$T/out" 2>"$T/err" || fail 'nesting: the map is refused'
[ "$(wc -l <"$T/out" | tr -d ' ')" = 7 ] || fail "nesting: $(wc -l <"$T/out") ranges, want 7"
"$D" --sections "$T/nesting" 0x2002 0x200a 0x2014 0x3004 0x4002 0x4005 0x4009 0x400e 0x4018 0x5000 >"$T/out" 2>"$T/err" ||
  fail 'nesting: the queries are refused'
printf '%s\n' '- 0x2002 _p@0x10' '- 0x200a _p@0x10 _x@0x20' '- 0x2014 ambiguous' '- 0x3004 ambiguous' \
  '- 0x4002 _s@0x52' '- 0x4005 _s@0x52 _x@0x62' '- 0x4009 ambiguous' '- 0x400e _s@0x52 _x@0x73' '- 0x4018 _s@0x52' \
  '- 0x5000 none' | diff - "$T/out" >"$T/err" || fail 'nesting: the chains are not as the DIE tree nests'

# spec: a .dSYM whose DWARF is malformed is refused by its reader, naming the file and the slice.
x=$T/v4.dSYM/Contents/Resources/DWARF/v4
off=$("$OTOOL" -l "$x" | awk '$1 == "sectname" { s = $2 } s == "__debug_info" && $1 == "offset" { print $2; exit }')
[ -n "$off" ] || fail 'no __debug_info in the DWARF 4 .dSYM'
printf '\177' | dd of="$x" bs=1 seek=$((off + 11)) conv=notrunc 2>/dev/null
refused edited-dsym "$x: its x86_64 slice's DWARF: DIE 0xb uses abbreviation code 127" "$x"
refused edited-bundle "$x: its x86_64 slice's DWARF: DIE 0xb uses abbreviation code 127" "$T/v4.dSYM"

passed=1
echo 'PASS: objc-inline-map-test.sh'
