#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode hmap and hmap-dump on the committed settings fixtures Xcode built, on
#   projects generated from them here and on header maps made here; with DRYDOCK_XCODE_GMALLOC=1 under macOS guard
#   malloc, SKIP (77) without it
# spec: drydock-xcode hmap [settings options] --build-dir B --target T PROJECT.xcodeproj writes the header maps Xcode
#   27.2 wrote for T, at Xcode's paths under B: for every built fixture and target, the files written are exactly
#   those its golden.hmap.T.ROLE.txt files name (B/project.build/CONFIG/T.build/P-ROLE.hmap, P.hmap for the
#   traditional map, P being PRODUCT_NAME), and hmap-dump of each, the host paths given for @PROJECT@ and @BUILD@, equals its golden. The
#   paths flags passes are the files hmap writes. hmap-dump refuses a file clang would not read (truncated, bad
#   magic, version or reserved field, a bucket count not a power of two, a string offset past the file, an
#   unterminated string, a key clang's lookup does not reach), one with a string not UTF-8 and one whose rows pass the
#   output cap, exit 1, nothing printed, in time linear in its size and rows; it reads both byte orders. Refused, exit 1, nothing written, naming the setting, its value and where it
#   is set: a header-map setting at a value no golden pins (hmap and flags alike); and, naming the headers, two
#   headers one key names (case-insensitively, as clang looks keys up) but for project headers at their own paths in
#   the order of their ids, the first kept, or one header twice, a header in two Headers phases but as a project header of static libraries and applications, a script
#   phase's outputs (which Xcode may map), a target whose temporary directory leaves --build-dir. With --all-refusals,
#   a target with no refusal is written the same, exit 0; one with refusals writes nothing and lists every one, the
#   plain run's first, exit 1, as flags --all-refusals lists them too; one key's headers in the order drydock
#   reaches them, on every host. Usage errors exit 2.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
LC_ALL=C; export LC_ALL
HERE=$(cd "$(dirname "$0")" && pwd)
FX=$HERE/fixtures
. "$HERE/lib/skeleton.sh"
. "$HERE/lib/chain.sh"
. "$HERE/lib/pending.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-hmap.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
T=$(cd -P "$T" && pwd) || exit 1
. "$HERE/lib/gmalloc.sh"
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

B=$T/b S=$T/s D=$T/d H=$T/h B0=$T/b
mkdir "$H" || exit 1

# A line with the host paths made tokens again, longest first.
tokens() {  # W
  awk -v w="$1" -v b="$B" -v s="$S" -v d="$D" '
    function rep(str, from, to,   out, i) {
      out = ""
      while ((i = index(str, from)) > 0) { out = out substr(str, 1, i - 1) to; str = substr(str, i + length(from)) }
      return out str
    }
    { print rep(rep(rep(rep($0, w, "@PROJECT@"), b, "@BUILD@"), s, "@SDK@"), d, "@DEVELOPER@") }'
}
lay() {  # NAME: the fixture copied to $T/w/NAME (lay_copy); W its real path; B its build directory, emptied
  lay_copy "$1" || return 1
  rm -rf "$B" && mkdir -p "$B"
}
run() {  # ARGS...: rc, $T/raw, $T/err
  rc=0
  limit 20 "$X" hmap "$@" >"$T/raw" 2>"$T/err" || rc=$?
}
dump() {  # FILE: rc, $T/raw, $T/err
  rc=0
  limit 20 "$X" hmap-dump "$1" >"$T/raw" 2>"$T/err" || rc=$?
}
written() { (cd "$B" && find . -type f) | sort; }
sums() { (cd "$B" && find . -type f -exec cksum {} \; >"$T/s") || exit 1; sort "$T/s"; }

# The goldens: every built fixture's targets.
n=0 nfiles=0 ngold=0 rows=0 nother=0 ident=0 nnone=0
for d in "$FX"/*/; do
  name=$(basename "$d")
  pending "$name" && continue
  [ -f "$d/capture.txt" ] || continue
  [ "$(sed -n 's/^kind //p' "$d/capture.txt")" = build ] || continue
  c=$(configs "$name" | sed -n 1p)
  ngold=$((ngold + $(ls "$d" | grep -c '^golden\.hmap\.')))
  while read -r t; do
    n=$((n + 1))
    lay "$name" || { flunk "$name: could not copy it"; continue; }
    run --configuration "$c" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" "$W/project.xcodeproj"
    if [ "$rc" != 0 ] || [ -s "$T/raw" ]; then flunk "$name $t: exit $rc, $(cut -c1-400 "$T/err")"; continue; fi
    # The maps are named by PRODUCT_NAME, settings-operators' not its target's name.
    pn=$(sed -n 's/^PRODUCT_NAME = //p' "$d/golden.settings.$t.$c.txt")
    [ "$pn" = "$t" ] || nother=$((nother + 1))
    ls "$d" | sed -n "s/^golden\.hmap\.$t\.\(.*\)\.txt\$/\1/p" | sort >"$T/roles"
    # None, where USE_HEADERMAP = NO: Xcode wrote no map (settings-no-headermap), as scripts/xcode-goldens.sh checks.
    [ -s "$T/roles" ] || grep -qxF 'USE_HEADERMAP = NO' "$d/golden.settings.$t.$c.txt" ||
      { flunk "$name $t: no header-map goldens"; continue; }
    [ -s "$T/roles" ] || nnone=$((nnone + 1))
    while read -r role; do
      case $role in
        (traditional) echo "./project.build/$c/$t.build/$pn.hmap" ;;
        (*) echo "./project.build/$c/$t.build/$pn-$role.hmap" ;;
      esac
    done <"$T/roles" | sort >"$T/want"
    written >"$T/got"
    cmp -s "$T/want" "$T/got" || { flunk "$name $t: wrote $(tr '\n' ' ' <"$T/got"), not $(tr '\n' ' ' <"$T/want")"; continue; }
    # A target with no refusal: --all-refusals writes the same maps, prints nothing, exit 0.
    sums >"$T/sums0"
    rm -rf "$B" && mkdir -p "$B" || exit 1
    run --all-refusals --configuration "$c" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" \
      "$W/project.xcodeproj"
    sums >"$T/sums"
    if [ "$rc" = 0 ] && [ ! -s "$T/raw" ] && [ ! -s "$T/err" ] && cmp -s "$T/sums" "$T/sums0"; then ident=$((ident + 1))
    else flunk "$name $t: --all-refusals exits $rc or writes otherwise, $(cut -c1-300 "$T/err")"; fi
    while read -r role; do
      case $role in (traditional) f=$B/project.build/$c/$t.build/$pn.hmap ;; (*) f=$B/project.build/$c/$t.build/$pn-$role.hmap ;; esac
      dump "$f"
      [ "$rc" = 0 ] || { flunk "$name $t $role: hmap-dump exit $rc, $(cat "$T/err")"; continue; }
      tokens "$W" <"$T/raw" >"$T/map"
      if cmp -s "$T/map" "$d/golden.hmap.$t.$role.txt"; then
        nfiles=$((nfiles + 1)); rows=$((rows + $(wc -l <"$T/map")))
      else flunk "$name $t $role: not the golden's map: $(diff "$d/golden.hmap.$t.$role.txt" "$T/map" | head -10 | tr '\n' ' ')"; fi
    done <"$T/roles"
  done <"$d/targets.txt"
done
[ "$n" -ge 17 ] && [ "$nfiles" = "$ngold" ] && pass "$n targets: $nfiles maps, $rows entries, equal all $ngold goldens" ||
  flunk "$n targets, $nfiles of $ngold goldens matched (want 17 or more targets, every golden)"
[ "$rows" -ge 20 ] || flunk "only $rows entries compared"
[ "$nnone" = 1 ] && pass "settings-no-headermap's App, USE_HEADERMAP = NO: no map written, as Xcode wrote none" ||
  flunk "$nnone targets with USE_HEADERMAP = NO written as Xcode's, want 1"
[ "$ident" = "$n" ] && pass "$ident targets: --all-refusals writes the same maps, exit 0" ||
  flunk "--all-refusals wrote as the plain run for $ident of $n targets"
[ "$nother" -ge 1 ] && pass "$nother targets' maps are named by a PRODUCT_NAME other than the target's" ||
  flunk "no golden names its maps by a PRODUCT_NAME other than the target's"

# Positive control: a golden one entry off is seen.
lay settings-headermap
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
dump "$B/project.build/Release/Lib.build/Lib-project-headers.hmap"
tokens "$W" <"$T/raw" | sed 's/^loose\.h	/Loose.h	/' >"$T/off"
cmp -s "$T/off" "$FX/settings-headermap/golden.hmap.Lib.project-headers.txt" &&
  flunk "a map one key off still matches" || pass "a map one key off is seen"
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
[ "$rc" = 0 ] && pass "hmap run again replaces its maps" || flunk "hmap run again: exit $rc, $(cat "$T/err")"

# The maps flags passes are the files hmap writes.
lay settings-headermap
awk '{ print } /PRODUCT_NAME = "\$\(TARGET_NAME\)";/ { print "\t\t\t\tARCHS = x86_64;\n\t\t\t\tGCC_C_LANGUAGE_STANDARD = gnu11;" }' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
run --build-dir "$B" --sdk-path "$S" --target Lib "$W/project.xcodeproj"
rc0=$rc
"$X" flags --build-dir "$B" --sdk-path "$S" --target Lib --language c "$W/project.xcodeproj" >"$T/flags" 2>"$T/err" || rc0=x
awk '/\.hmap$/ { sub(/^-I/, ""); print }' "$T/flags" | sort >"$T/fl"
(cd "$B" && find "$B" -type f) | sort >"$T/all"
if [ "$rc0" = 0 ] && [ "$(wc -l <"$T/fl")" -eq 4 ] && [ -z "$(comm -23 "$T/fl" "$T/all")" ]; then
  pass "flags' four maps are files hmap wrote"
else flunk "flags' maps (exit $rc0, $(cat "$T/err")): $(tr '\n' ' ' <"$T/fl"); written: $(tr '\n' ' ' <"$T/all")"; fi

# hmap resolves as flags does, --arch x86_64 by default: with PRODUCT_NAME set for x86_64 alone, the maps flags passes
# are the ones hmap writes, and no others are written.
lay settings-inherited-bottom
awk '/OTHER_CFLAGS = / { print "\t\t\t\tARCHS = x86_64;\n\t\t\t\tGCC_C_LANGUAGE_STANDARD = gnu11;\n\t\t\t\t\"PRODUCT_NAME[arch=x86_64]\" = LibX;"; next }
  { print }' "$FX/settings-inherited-bottom/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
archmaps() {  # WHAT P ARGS...: flags' maps and hmap's files, for the same ARGS, P-named
  _what=$1 _p=$2; shift 2
  rm -rf "$B" && mkdir -p "$B"
  run --build-dir "$B" --sdk-path "$S" --target Lib "$@" "$W/project.xcodeproj"
  rc0=$rc
  "$X" flags --build-dir "$B" --sdk-path "$S" --target Lib --language c "$@" "$W/project.xcodeproj" >"$T/flags" 2>"$T/err" || rc0=x
  awk '/\.hmap$/ { sub(/^-I/, ""); print }' "$T/flags" | sort >"$T/fl"
  find "$B" -type f -name '*-*.hmap' ! -name '*-all-non-framework-target-headers.hmap' | sort >"$T/all"
  if [ "$rc0" = 0 ] && [ "$(wc -l <"$T/fl")" -eq 4 ] && cmp -s "$T/fl" "$T/all" && grep -q "/$_p-project-headers.hmap\$" "$T/fl"; then
    pass "$_what: flags' four maps are exactly those hmap wrote, $_p's"
  else flunk "$_what (exit $rc0, $(cat "$T/err")): flags $(tr '\n' ' ' <"$T/fl"); hmap $(tr '\n' ' ' <"$T/all")"; fi
}
archmaps "PRODUCT_NAME[arch=x86_64], no --arch" LibX
archmaps "PRODUCT_NAME[arch=x86_64], --arch x86_64" LibX --arch x86_64

# hmap-dump on maps made here: both byte orders, and what clang would not read.
printf 'pamh\001\000\000\000\044\000\000\000\001\000\000\000\001\000\000\000\003\000\000\000\001\000\000\000\003\000\000\000\006\000\000\000\000a\000b/\000a\000' >"$H/le.hmap"
printf 'hmap\000\001\000\000\000\000\000\044\000\000\000\001\000\000\000\001\000\000\000\003\000\000\000\001\000\000\000\003\000\000\000\006\000a\000b/\000a\000' >"$H/be.hmap"
for e in le be; do
  dump "$H/$e.hmap"
  [ "$rc" = 0 ] && [ "$(cat "$T/raw")" = "$(printf 'a\tb/\ta')" ] && pass "a hand-made $e map dumps" ||
    flunk "a hand-made $e map: exit $rc, $(cat "$T/raw") $(cat "$T/err")"
done
bad() {  # WHAT FILE WORD
  dump "$2"
  case $rc:$(cat "$T/err") in
    (1:*"$3"*) [ -s "$T/raw" ] && flunk "$1: printed" || pass "hmap-dump refuses $1: $(cut -c1-200 "$T/err")" ;;
    (*) flunk "$1: exit $rc, $(cut -c1-300 "$T/err")" ;;
  esac
}
M=$H/m.hmap
lay settings-headermap
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
cp "$B/project.build/Release/Lib.build/Lib-project-headers.hmap" "$M" || flunk "no project-headers map to break"
patch() {  # OFFSET BYTES (printf format): $T/p.hmap, $M so patched
  cp "$M" "$H/p.hmap" && printf "$2" | dd of="$H/p.hmap" bs=1 seek="$1" conv=notrunc 2>/dev/null
}
u32() { od -An -tu4 -j "$2" -N 4 "$1" | tr -d ' '; }   # FILE OFFSET; the hosts are little-endian
dd if="$M" of="$H/p.hmap" bs=1 count=30 2>/dev/null; bad "a truncated map" "$H/p.hmap" "buckets run past"
dd if="$M" of="$H/p.hmap" bs=1 count=10 2>/dev/null; bad "a map shorter than its header" "$H/p.hmap" "24-byte header"
patch 0 'xxxx'; bad "a bad magic" "$H/p.hmap" "magic"
patch 4 '\002\000'; bad "version 2" "$H/p.hmap" "version 2"
patch 6 '\001\000'; bad "a reserved field set" "$H/p.hmap" "reserved"
patch 16 '\003\000\000\000'; bad "3 buckets" "$H/p.hmap" "not a power of two"
patch 16 '\000\000\000\000'; bad "0 buckets" "$H/p.hmap" "not a power of two"
patch 8 '\377\377\377\177'; bad "a string table past the file" "$H/p.hmap" "string table"
size=$(wc -c <"$M" | tr -d ' ')
patch $((size - 1)) 'x'; bad "an unterminated string" "$H/p.hmap" "not NUL-terminated"
nb=$(u32 "$M" 16)
i=0 first=-1 moved=0
while [ "$i" -lt "$nb" ]; do
  k=$(u32 "$M" $((24 + 12 * i)))
  if [ "$k" != 0 ]; then
    [ "$first" -ge 0 ] || first=$i
    prev=$(( (i + nb - 1) % nb ))
    if [ "$moved" = 0 ] && [ "$(u32 "$M" $((24 + 12 * prev)))" = 0 ]; then
      cp "$M" "$H/q.hmap"
      dd if="$M" of="$H/q.hmap" bs=1 skip=$((24 + 12 * i)) seek=$((24 + 12 * prev)) count=12 conv=notrunc 2>/dev/null
      printf '\000\000\000\000\000\000\000\000\000\000\000\000' | dd of="$H/q.hmap" bs=1 seek=$((24 + 12 * i)) conv=notrunc 2>/dev/null
      moved=1
    fi
  fi
  i=$((i + 1))
done
[ "$moved" = 1 ] && bad "a key moved before its hash's bucket" "$H/q.hmap" "does not reach" ||
  flunk "no bucket to move a key into"
patch $((24 + 12 * first)) '\377\377\377\177'; bad "a key's string offset past the file" "$H/p.hmap" "past the file"
printf 'pamh\001\000\000\000\044\000\000\000\001\000\000\000\001\000\000\000\003\000\000\000\001\000\000\000\003\000\000\000\006\000\000\000\000\377\000b/\000a\000' >"$H/u.hmap"
bad "a key that is not UTF-8" "$H/u.hmap" "UTF-8"
printf 'pamh\001\000\000\000\044\000\000\000\001\000\000\000\001\000\000\000\003\000\000\000\001\000\000\000\003\000\000\000\006\000\000\000\000a\000b\t\000a\000' >"$H/t.hmap"
bad "a prefix with a tab" "$H/t.hmap" "tab"
bad "a file that does not exist" "$H/none.hmap" "cannot read"

# Hostile maps, made here: each exits 0 or 1 under the time limit, never crashes, and prints at most the cap.
patch 16 '\000\000\000\200'; bad "2^31 buckets" "$H/p.hmap" "2147483648 buckets run past"
patch 16 '\377\377\377\377'; bad "4294967295 buckets" "$H/p.hmap" "not a power of two"
patch 8 '\377\377\377\377'; bad "a string table at 2^32 - 1" "$H/p.hmap" "string table"
# hand NB STRINGS_AT BUCKETS... -- TAIL: a little-endian map of NB buckets (each KEY,PREFIX,SUFFIX offsets, unlisted
# ones empty), its string table at STRINGS_AT (24 + 12 NB when empty), then TAIL's bytes (printf escapes).
hand() {
  _nb=$1 _st=$2; shift 2
  _b=
  while [ "$1" != -- ]; do _b="$_b $1"; shift; done
  shift
  perl -e 'my ($nb, $st, $b, $tail) = @ARGV; my @o = split /[ ,]+/, $b; shift @o if @o && $o[0] eq "";
    push @o, 0 while @o < 3 * $nb; $st = 24 + 12 * $nb if $st eq "";
    binmode STDOUT; print pack("a4 v v V V V V V*", "pamh", 1, 0, $st, $nb, $nb, 0, @o)' "$_nb" "$_st" "$_b" &&
    printf "$1"
}
hand 1 '' 1,3,3 -- '\000a\000b\000' >"$H/e.hmap"
dump "$H/e.hmap"
[ "$rc" = 0 ] && [ "$(cat "$T/raw")" = "$(printf 'a\tb\tb')" ] && pass "control: a hand-made map at the very end dumps" ||
  flunk "a hand-made map at the very end: exit $rc, $(cat "$T/raw") $(cat "$T/err")"
hand 1 '' 1,4,4 -- '\000a\000b\000' >"$H/e.hmap"
dump "$H/e.hmap"
[ "$rc" = 0 ] && [ "$(cat "$T/raw")" = "$(printf 'a\t\t')" ] && pass "a prefix and suffix at the file's last byte, its NUL, are empty" ||
  flunk "strings at the last byte: exit $rc, $(cat "$T/raw") $(cat "$T/err")"
hand 1 '' 1,5,1 -- '\000a\000b\000' >"$H/e.hmap"
bad "a prefix at the offset one past the file's end" "$H/e.hmap" "prefix at string offset 5 is past the file"
hand 1 41 1,1,1 -- '\000a\000b\000' >"$H/e.hmap"
bad "a string table at the file's end" "$H/e.hmap" "key at string offset 1 is past the file"
hand 1 '' 1,1,1 -- '\000abc' >"$H/e.hmap"
bad "a key with no NUL before the file ends" "$H/e.hmap" "key at string offset 1 is not NUL-terminated"
hand 1 '' 3,1,1 -- '\000a\000bcd' >"$H/e.hmap"
bad "a key at the end with no NUL" "$H/e.hmap" "key at string offset 3 is not NUL-terminated"
# N distinct keys of one hash in 2N buckets (each 8 bytes, pairs of letters summing to the same), each in the
# bucket clang's lookup reaches it at, so the last lies N buckets from its hash's: a lookup per key walked
# N^2/2 buckets, minutes for 131072 keys.
same_hash() {  # NB N
  perl -e 'my ($nb, $n) = @ARGV; my @b = (0) x (3 * $nb); my $tab = "\0x\0"; my $at = -1;
    for my $k (0 .. $n - 1) {
      my ($key, $v) = ("", $k);
      for (1 .. 4) { my $c = $v % 26; $v = int($v / 26); $key .= chr(97 + $c) . chr(122 - $c); }
      my $h = 0; $h += 13 * ord($_) for split //, $key;
      $at = $at < 0 ? $h & ($nb - 1) : ($at + 1) & ($nb - 1);
      @b[3 * $at .. 3 * $at + 2] = (length $tab, 1, 1); $tab .= "$key\0";
    }
    binmode STDOUT; print pack("a4 v v V V V V V*", "pamh", 1, 0, 24 + 12 * $nb, $n, $nb, 0, @b), $tab' "$1" "$2"
}
same_hash 262144 131072 >"$H/same.hmap"
dump "$H/same.hmap"
[ "$rc" = 0 ] && [ "$(wc -l <"$T/raw" | tr -d ' ')" = 131072 ] && sort -c "$T/raw" &&
  pass "131072 keys of one hash dump, under the time limit" ||
  flunk "131072 keys of one hash: exit $rc (142 is the time limit), $(wc -l <"$T/raw") lines, $(cut -c1-200 "$T/err")"
# Its controls: one key moved a bucket further, past an empty one, and a key twice (case aside), are not reached.
same_hash 16 3 >"$H/s3.hmap"
dump "$H/s3.hmap"
[ "$rc" = 0 ] && [ "$(wc -l <"$T/raw" | tr -d ' ')" = 3 ] && pass "control: 3 keys of one hash dump" || flunk "3 keys of one hash: exit $rc, $(cat "$T/err")"
at=$(od -An -tu4 -j 16 -N 4 "$H/s3.hmap" | tr -d ' ')
i=0 last=
while [ "$i" -lt "$at" ]; do [ "$(u32 "$H/s3.hmap" $((24 + 12 * i)))" = 0 ] || last=$i; i=$((i + 1)); done
cp "$H/s3.hmap" "$H/q.hmap"
dd if="$H/s3.hmap" of="$H/q.hmap" bs=1 skip=$((24 + 12 * last)) seek=$((24 + 12 * ((last + 2) % 16))) count=12 conv=notrunc 2>/dev/null
printf '\000\000\000\000\000\000\000\000\000\000\000\000' | dd of="$H/q.hmap" bs=1 seek=$((24 + 12 * last)) conv=notrunc 2>/dev/null
bad "a key past an empty bucket from its hash's" "$H/q.hmap" "bucket $(((last + 2) % 16))'s key"
cp "$H/s3.hmap" "$H/q.hmap"
k0=$(u32 "$H/s3.hmap" $((24 + 12 * ((last + 14) % 16))))
printf "$(printf '\\%03o\\%03o' $((k0 % 256)) $((k0 / 256)))\000\000" | dd of="$H/q.hmap" bs=1 seek=$((24 + 12 * last)) conv=notrunc 2>/dev/null
bad "a key twice, the second not reached" "$H/q.hmap" "bucket $last's key"
k2=$(u32 "$H/s3.hmap" $((24 + 12 * last)))
cp "$H/s3.hmap" "$H/q.hmap"
printf 'BY' | dd of="$H/q.hmap" bs=1 seek=$((24 + 12 * 16 + k2)) conv=notrunc 2>/dev/null
bad "a key twice, in another case" "$H/q.hmap" "bucket $last's key"
# Keys sharing one string of a million bytes, as do every prefix and suffix: 2048 rows of 3 MB each, past the cap.
long_strings() {  # NB L
  perl -e 'my ($nb, $l) = @ARGV; my @b = (0) x (3 * $nb);
    for my $k (0 .. $nb / 2 - 1) {
      my $h = (($l - $k) * 97 * 13) & ($nb - 1);
      $h = ($h + 1) & ($nb - 1) while $b[3 * $h];
      @b[3 * $h .. 3 * $h + 2] = (1 + $k, 1, 1);
    }
    binmode STDOUT; print pack("a4 v v V V V V V*", "pamh", 1, 0, 24 + 12 * $nb, $nb / 2, $nb, 0, @b), "\0", "a" x $l, "\0"' "$1" "$2"
}
long_strings 4096 1000000 >"$H/long.hmap"
for cap in 10000000 ''; do
  rc=0
  limit 20 env DRYDOCK_XCODE_OUTPUT_CAP=$cap "$X" hmap-dump "$H/long.hmap" >"$T/raw" 2>"$T/err" || rc=$?
  case $rc:$(cat "$T/err") in
    (1:*"more than ${cap:-268435456} bytes"*) [ -s "$T/raw" ] && flunk "long strings, cap ${cap:-real}: printed" ||
      pass "keys sharing a million-byte string are refused at the ${cap:+lowered }cap: $(cut -c1-160 "$T/err")" ;;
    (*) flunk "long strings, cap ${cap:-real}: exit $rc (142 is the time limit), $(wc -c <"$T/raw") bytes, $(cut -c1-200 "$T/err")" ;;
  esac
done
long_strings 16 1000 >"$H/long.hmap"
rc=0
limit 20 env DRYDOCK_XCODE_OUTPUT_CAP=23996 "$X" hmap-dump "$H/long.hmap" >"$T/raw" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] && [ "$(wc -c <"$T/raw" | tr -d ' ')" -le 23996 ] && [ "$(wc -l <"$T/raw" | tr -d ' ')" = 8 ] &&
  pass "control: 8 rows of 3000 bytes dump under a cap of 23996, their size" || flunk "8 long rows: exit $rc, $(cut -c1-200 "$T/err")"
rc=0
limit 20 env DRYDOCK_XCODE_OUTPUT_CAP=23995 "$X" hmap-dump "$H/long.hmap" >"$T/raw" 2>"$T/err" || rc=$?
[ "$rc" = 1 ] && [ ! -s "$T/raw" ] && pass "control: and are refused one byte under" || flunk "8 long rows, one byte under: exit $rc"

# A target with 10,000 more headers, h1.h ... h10000.h in GroupA, in Lib's Headers phase: its maps are written under
# the time limit, all at most the cap; a cap a byte under their bytes refuses them all, writing none.
lay settings-headermap
awk -v k=10000 '
  function fid(j) { return sprintf("F1F1F1F1%016X", j) }
  function bid(j) { return sprintf("B1B1B1B1%016X", j) }
  /End PBXBuildFile section/ { for (j = 1; j <= k; j++) printf "\t\t%s = {isa = PBXBuildFile; fileRef = %s;};\n", bid(j), fid(j) }
  /End PBXFileReference section/ {
    for (j = 1; j <= k; j++)
      printf "\t\t%s = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.h; path = h%d.h; sourceTree = \"<group>\";};\n", fid(j), j
  }
  { print }
  /^\t*5E7783C80000000000000002 \/\* a\.h \*\/,$/ { for (j = 1; j <= k; j++) printf "\t\t\t\t%s,\n", fid(j) }
  /^\t*5E7783C80000000000000017 \/\* a\.h in Headers \*\/,$/ { for (j = 1; j <= k; j++) printf "\t\t\t\t%s,\n", bid(j) }' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
j=1
while [ "$j" -le 10000 ]; do : >"$W/GroupA/h$j.h"; j=$((j + 1)); done
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
P=$B/project.build/Release/Lib.build/Lib-project-headers.hmap
if [ "$rc" = 0 ] && [ -f "$P" ]; then
  dump "$P"
  all=$(find "$B" -name '*.hmap' -exec cat {} + | wc -c | tr -d ' ')
  [ "$rc" = 0 ] && grep -q "^h10000\.h	$W/GroupA/	h10000\.h\$" "$T/raw" && [ "$(grep -c '^h[0-9]*\.h	' "$T/raw")" = 10000 ] &&
    [ "$all" -le 268435456 ] && pass "10,000 headers: their maps are written, $all bytes in all" ||
    flunk "10,000 headers: dump exit $rc, $(grep -c '^h[0-9]*\.h	' "$T/raw") rows, $all bytes of maps"
  for cap in "$all" $((all - 1)); do
    rm -rf "$B" && mkdir -p "$B"
    rc=0
    DRYDOCK_XCODE_OUTPUT_CAP=$cap limit 20 "$X" hmap --build-dir "$B" --target Lib "$W/project.xcodeproj" >"$T/raw" 2>"$T/err" || rc=$?
    case $cap:$rc:$(cat "$T/err") in
      ("$all":0:) pass "10,000 headers, a cap of the maps' bytes: written" ;;
      ("$((all - 1))":1:*"header maps would make more than $((all - 1)) bytes"*)
        [ -z "$(find "$B" -name '*.hmap')" ] && pass "10,000 headers, a cap a byte under the maps': refused, none written" ||
          flunk "10,000 headers under the cap: refused, but maps were written" ;;
      (*) flunk "10,000 headers, a cap of $cap: exit $rc, $(cut -c1-200 "$T/err")" ;;
    esac
  done
else flunk "10,000 headers: exit $rc (142 is the time limit), $(cut -c1-300 "$T/err")"; fi

# Refusals: exit 1, nothing written, stderr naming each word.
maps_outside() { find "$T" -path "$H" -prune -o -name '*.hmap' -print; }
refused() {  # WHAT WORDS... -- ARGS...
  _what=$1; shift
  _words=
  while [ "$1" != -- ]; do _words="$_words
$1"; shift; done
  shift
  rm -rf "$B" && mkdir -p "$B"
  run "$@"
  if [ "$rc" != 1 ] || [ -s "$T/raw" ] || [ -n "$(maps_outside)" ]; then
    flunk "$_what: exit $rc, $(maps_outside | wc -l | tr -d ' ') maps written, $(cut -c1-300 "$T/err")"; return
  fi
  _ok=1
  while IFS= read -r _x; do
    [ -n "$_x" ] || continue
    case $(cat "$T/err") in (*"$_x"*) ;; (*) _ok=0 ;; esac
  done <<EOF
$_words
EOF
  [ "$_ok" = 1 ] && pass "refuses $_what: $(cut -c1-240 "$T/err")" || flunk "$_what: stderr does not name all of$_words: $(cat "$T/err")"
  census_first "$_what" hmap "$@"
}
# census_first WHAT VERB ARGS...: after a plain run of VERB that refused ($T/err), --all-refusals exits 1, prints nothing
# on stdout, writes no map, and its first line is the plain run's refusal, then the settings refused through it, if
# any; $T/cerr its lines.
census_first() {
  _cw=$1 _cv=$2; shift 2
  cp "$T/err" "$T/err0" || exit 1
  rm -rf "$B" && mkdir -p "$B"
  rc=0
  limit 20 "$X" "$_cv" --all-refusals "$@" >"$T/raw" 2>"$T/cerr" || rc=$?
  _first=$(sed -n 1p "$T/cerr")
  case $_first in
    ("$(cat "$T/err0")"' (also refused through it: '*')') _first=$(cat "$T/err0") ;;
  esac
  if [ "$rc" = 1 ] && [ ! -s "$T/raw" ] && [ -z "$(maps_outside)" ] && [ "$_first" = "$(cat "$T/err0")" ]; then
    pass "$_cv --all-refusals, $_cw: line 1 is the plain run's refusal"
  else flunk "$_cv --all-refusals, $_cw: exit $rc, $(wc -c <"$T/raw") bytes printed, $(maps_outside | wc -l | tr -d ' ') maps, line 1 $(sed -n 1p "$T/cerr" | cut -c1-200), not $(cut -c1-200 "$T/err0")"; fi
}
# with LINES: settings-headermap with LINES (\n-separated) in both targets' configurations.
with() {
  lay settings-headermap
  awk -v l="$1" '{ print } /PRODUCT_NAME = "\$\(TARGET_NAME\)";/ { print "\t\t\t\tARCHS = x86_64;\n\t\t\t\tGCC_C_LANGUAGE_STANDARD = gnu11;\n\t\t\t\t" l }' \
    "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
}
with ''
run --build-dir "$B" --sdk-path "$S" --target Lib "$W/project.xcodeproj"
[ "$rc" = 0 ] && pass "control: the generated project's maps are written" || flunk "control: exit $rc, $(cat "$T/err")"
for setting in 'USE_HEADERMAP = MAYBE' 'HEADERMAP_INCLUDES_FLAT_ENTRIES_FOR_TARGET_BEING_BUILT = NO' \
    'HEADERMAP_INCLUDES_PROJECT_HEADERS = NO' 'HEADERMAP_INCLUDES_NONPUBLIC_NONPRIVATE_HEADERS = NO' \
    'HEADERMAP_INCLUDES_FRAMEWORK_ENTRIES_FOR_ALL_PRODUCT_TYPES = NO' 'HEADERMAP_USES_FRAMEWORK_PREFIX_ENTRIES = NO' \
    'ALWAYS_SEARCH_USER_PATHS = MAYBE' 'ALWAYS_USE_SEPARATE_HEADERMAPS = YES' 'HEADERMAP_USES_VFS = YES' \
    'USE_HEADER_SYMLINKS = YES' 'CPP_HEADERMAP_FILE = x.hmap' 'CPP_HEADERMAP_FILE_FOR_PROJECT_FILES = x.hmap' \
    'HEADERMAP_FILE_FORMAT = traditional' 'DERIVED_FILE_DIR = /tmp/elsewhere' 'TARGET_TEMP_DIR = /tmp/elsewhere'; do
  nm=${setting%% = *} v=${setting#* = }
  with "$setting;"
  refused "$setting" "$nm" "$v" target:Release -- --build-dir "$B" --sdk-path "$S" --target Lib "$W/project.xcodeproj"
  rc=0; "$X" flags --build-dir "$B" --sdk-path "$S" --target Lib --language c "$W/project.xcodeproj" >"$T/raw" 2>"$T/err" || rc=$?
  case $rc:$(cat "$T/err") in
    (1:*"$nm"*"$v"*target:Release*) [ -s "$T/raw" ] && flunk "flags, $setting: printed" || pass "flags refuses $setting" ;;
    (*) flunk "flags, $setting: exit $rc, $(cut -c1-300 "$T/err")" ;;
  esac
  census_first "$setting" flags --build-dir "$B" --sdk-path "$S" --target Lib --language c "$W/project.xcodeproj"
done
# USE_HEADERMAP = NO, pinned for an application alone (settings-no-headermap's App): no map, exit 0, as its build
# writes none; the other settings still checked, as with it YES. For a static library it is refused (below).
lay settings-no-headermap
run --all-refusals --build-dir "$B" --sdk-path "$S" --target App "$W/project.xcodeproj"
[ "$rc" = 0 ] && [ ! -s "$T/err" ] && [ -z "$(written)" ] &&
  pass "hmap --all-refusals, USE_HEADERMAP = NO for an application: no map written, exit 0" ||
  flunk "hmap --all-refusals, USE_HEADERMAP = NO: exit $rc, $(cat "$T/err")"
awk '{ print } /USE_HEADERMAP = NO;/ { print "\t\t\t\tUSE_HEADER_SYMLINKS = YES;" }' \
  "$FX/settings-no-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
grep -q 'USE_HEADER_SYMLINKS = YES;' "$W/project.xcodeproj/project.pbxproj" || flunk "App was not given USE_HEADER_SYMLINKS"
refused "USE_HEADERMAP = NO with USE_HEADER_SYMLINKS = YES" USE_HEADER_SYMLINKS -- --build-dir "$B" --sdk-path "$S" \
  --target App "$W/project.xcodeproj"
lay settings-headermap
sed 's/PRODUCT_NAME = "$(TARGET_NAME)";/PRODUCT_NAME = Renamed;/' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
refused "a PRODUCT_NAME other than the target's name" PRODUCT_NAME Renamed target:Release -- --build-dir "$B" \
  --target Lib "$W/project.xcodeproj"
# Two headers one key names: case-insensitively, B.h and b.h; and a.h twice.
for h in B.h a.h; do
  lay settings-headermap
  : >"$W/GroupB/sub/$h"
  sed "s/path = c.h;/path = $h;/" "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
  lower=$(echo "$h" | tr 'B' 'b')
  refused "two headers keyed $h" "$h" "GroupB/sub/$h" "$lower" -- --build-dir "$B" --target Other "$W/project.xcodeproj"
done
# Many headers one key names (settings-header-same-name's dup.h, 24 times): each a project header at its own path, the
# first in the phase's and the groups' order, which is the first by id, is kept in own-target-headers and
# project-headers; public, each map's refusals name them in the order drydock reaches them, whatever order the host's
# qsort leaves equal keys in: the phase's in own-target-headers, the groups' in project-headers, d00 first in each.
dups() {  # ATTRIBUTES: settings-header-two-phases with d00/dup.h to d23/dup.h in Lib's phase and its group
  lay settings-header-two-phases
  i=0
  while [ "$i" -lt 24 ]; do mkdir -p "$W/d$((i / 10))$((i % 10))" && : >"$W/d$((i / 10))$((i % 10))/dup.h" || exit 1; i=$((i + 1)); done
  awk -v a="$1" 'function each(fmt,   i, n) { for (i = 0; i < 24; i++) { n = sprintf("%02d", i); printf fmt, n, n, n } }
    { print }
    /Begin PBXBuildFile section/ { each("\t\tD0D2000000000000000000%s /* dup.h in Headers */ = {\n\t\t\tisa = PBXBuildFile;\n\t\t\tfileRef = D0D1000000000000000000%s /* d%s/dup.h */;\n" a "\t\t};\n") }
    /Begin PBXFileReference section/ { each("\t\tD0D1000000000000000000%s /* d%s/dup.h */ = {\n\t\t\tisa = PBXFileReference;\n\t\t\tlastKnownFileType = sourcecode.c.h;\n\t\t\tpath = d%s/dup.h;\n\t\t\tsourceTree = \"<group>\";\n\t\t};\n") }
    /^\t\t\t\tB2A400000000000000000004 \/\* shared\.h \*\/,$/ { each("\t\t\t\tD0D1000000000000000000%s /* d%s/dup.h%.0s */,\n") }
    /^\t\t\t\tB2A400000000000000000007 \/\* Lib\.h in Headers \*\/,$/ { each("\t\t\t\tD0D2000000000000000000%s /* dup.h in Headers%.0s%.0s */,\n") }' \
    "$FX/settings-header-two-phases/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj" || exit 1
}
dups ''
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
dump "$B/project.build/Release/Lib.build/Lib-own-target-headers.hmap"
cp "$T/raw" "$T/own"
dump "$B/project.build/Release/Lib.build/Lib-project-headers.hmap"
[ "$rc" = 0 ] && [ "$(grep -c 'dup\.h' "$T/own")" = 2 ] && grep -q "^dup\.h	$W/d00/	dup\.h\$" "$T/own" &&
  grep -q "^Lib/dup\.h	$W/d00/	dup\.h\$" "$T/own" && [ "$(grep -c 'dup\.h' "$T/raw")" = 1 ] &&
  grep -q "^dup\.h	$W/d00/	dup\.h\$" "$T/raw" &&
  pass "one key's 24 project headers: d00, first in the phase, the groups and by id, kept in both maps" ||
  flunk "one key's 24 project headers: exit $rc, $(cat "$T/err") $(cat "$T/own" "$T/raw" | tr '\n' ' ')"
dups '\t\t\tsettings = {ATTRIBUTES = (Public, ); };\n'
run --all-refusals --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
grep 'keys \(Lib/\)*dup\.h' "$T/err" |
  sed -E 's/.*header map ([a-z-]+): keys [^ ]* \([^)]*\/d([0-9]+)\/dup\.h\) and [^ ]* \([^)]*\/d([0-9]+)\/dup\.h\).*/\1 \2 \3/' >"$T/pairs"
want=$(for m in own-target-headers all-target-headers project-headers all-non-framework-target-headers; do
  i=0; while [ "$i" -lt 23 ]; do printf '%s %02d %02d\n' "$m" "$i" $((i + 1)); i=$((i + 1)); done
done)
if [ "$rc" = 1 ] && [ "$(cat "$T/pairs")" = "$want" ]; then
  pass "one key's 24 public headers: each map refused d00 to d23"
else flunk "one key's 24 public headers: exit $rc, refused in this order: $(tr "\n" ";" <"$T/pairs")"; fi
# One key for two project headers at their own paths, the first in the phase's order not the first by id: no golden
# pins which Xcode keeps then.
lay settings-header-same-name
sed -e 's/B2A500000000000000000006/B2A50000000000000000000X/g' -e 's/B2A500000000000000000008/B2A500000000000000000006/g' \
  -e 's/B2A50000000000000000000X/B2A500000000000000000008/g' \
  "$FX/settings-header-same-name/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
refused "one key for two project headers whose ids are in the other order" 'keys dup.h' b/dup.h a/dup.h -- \
  --build-dir "$B" --target Lib "$W/project.xcodeproj"
# A header in two targets' Headers phases.
lay settings-headermap
awk '{ print } /^\t*5E7783C80000000000000021 \/\* other\.h in Headers \*\/,$/ { print "\t\t\t\t5E7783C80000000000000017 /* a.h in Headers */," }' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
refused "a public header in two Headers phases" a.h Lib Other public -- --build-dir "$B" --target Other "$W/project.xcodeproj"
# A script phase's outputs, which Xcode may map; with none, the maps are written.
script() {  # OUTPUTS
  lay settings-headermap
  awk -v o="$1" '
    /Begin PBXSourcesBuildPhase section/ {
      print "\t\t5E7783C800000000000000F1 = {isa = PBXShellScriptBuildPhase; buildActionMask = 2147483647; files = (); inputPaths = (); outputPaths = (" o "); runOnlyForDeploymentPostprocessing = 0; shellPath = /bin/sh; shellScript = true;};"
    }
    { print }
    /^\t*5E7783C80000000000000015 \/\* Headers \*\/,$/ { print "\t\t\t\t5E7783C800000000000000F1," }' \
    "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
}
script ''
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
[ "$rc" = 0 ] && pass "control: a script phase without outputs" || flunk "a script phase without outputs: exit $rc, $(cat "$T/err")"
script '"$(DERIVED_FILE_DIR)/gen.h"'
refused "a script phase's outputs" 5E7783C800000000000000F1 gen.h -- --build-dir "$B" --target Lib "$W/project.xcodeproj"
# A target whose name takes its temporary directory out of --build-dir.
lay settings-headermap
sed -e 's/name = Lib;/name = "..\/..\/..\/x";/' -e 's/PRODUCT_NAME = "$(TARGET_NAME)";/PRODUCT_NAME = Lib;/' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
refused "a temporary directory leaving --build-dir" TARGET_TEMP_DIR -- --build-dir "$B" --target ../../../x \
  "$W/project.xcodeproj"
lay settings-headermap
refused "a --build-dir that does not exist" "$T/nowhere" -- --build-dir "$T/nowhere" --target Lib "$W/project.xcodeproj"

# --all-refusals lists every refusal of the header maps: each setting, then the headers, past the first.
with 'ALWAYS_USE_SEPARATE_HEADERMAPS = YES;\n\t\t\t\tUSE_HEADER_SYMLINKS = YES;'
sed '/loose\.h \*\/ = {/,/};/ s/sourcecode\.c\.h/sourcecode.objcpp.h/' "$W/project.xcodeproj/project.pbxproj" >"$T/pbx" &&
  cp "$T/pbx" "$W/project.xcodeproj/project.pbxproj"
refused "two header-map settings and a header type" ALWAYS_USE_SEPARATE_HEADERMAPS -- --build-dir "$B" --sdk-path "$S" \
  --target Lib "$W/project.xcodeproj"
if [ "$(wc -l <"$T/cerr" | tr -d ' ')" = 3 ] && sed -n 2p "$T/cerr" | grep -q '^drydock-xcode: target Lib: USE_HEADER_SYMLINKS = YES' &&
  sed -n 3p "$T/cerr" | grep -q '^drydock-xcode: target Lib: file reference 5E7783C80000000000000007 (loose.h) is a sourcecode.objcpp.h'; then
  pass "hmap --all-refusals lists all three, in the plain run's order"
else flunk "hmap --all-refusals: $(cat "$T/cerr")"; fi
rm -rf "$B" && mkdir -p "$B"
rc=0; limit 20 "$X" flags --all-refusals --build-dir "$B" --sdk-path "$S" --target Lib --language c++ "$W/project.xcodeproj" \
  >"$T/raw" 2>"$T/cerr" || rc=$?
if [ "$rc" = 1 ] && [ ! -s "$T/raw" ] && [ "$(grep -c '^drydock-xcode: target Lib, c++: flags needs the header maps hmap cannot write: ' "$T/cerr")" = 3 ]; then
  pass "flags --all-refusals lists the three, each worded as flags words it"
else flunk "flags --all-refusals: exit $rc, $(cat "$T/cerr")"; fi

# Past each refusal of the walk, the census goes on: settings-headermap with a refusal at each of its places, the
# target's generators (two headers copied as resources, two script phases' outputs), a reference to another project, its Headers records, its PRODUCT_NAME, a key not ASCII, the
# groups' headers (a type, a variant group's header; a file not there is mapped), the headers in no group (two) and keys clang
# reads as one (two), each listed once, in the walk's order.
walk() {
  lay settings-headermap
  _e=$(printf '\303\251')
  mv "$W/GroupB/b.h" "$W/GroupB/b$_e.h" && : >"$W/GroupA/X.h" && : >"$W/GroupA/x.h" && : >"$W/GroupA/Y.h" &&
    : >"$W/GroupA/y.h" && : >"$W/GroupA/res.h" && : >"$W/GroupA/res2.h" || return 1
  awk '
    /Begin PBXSourcesBuildPhase section/ {
      print "\t\t5E7783C800000000000000F1 = {isa = PBXShellScriptBuildPhase; buildActionMask = 2147483647; files = (); inputPaths = (); outputPaths = (\"$(DERIVED_FILE_DIR)/gen.h\"); runOnlyForDeploymentPostprocessing = 0; shellPath = /bin/sh; shellScript = true;};"
      print "\t\t5E7783C800000000000000F2 = {isa = PBXShellScriptBuildPhase; buildActionMask = 2147483647; files = (); inputPaths = (); outputPaths = (\"$(DERIVED_FILE_DIR)/gen2.h\"); runOnlyForDeploymentPostprocessing = 0; shellPath = /bin/sh; shellScript = true;};"
      print "\t\t5E7783C800000000000000F5 = {isa = PBXResourcesBuildPhase; buildActionMask = 2147483647; files = (5E7783C800000000000000F6, 5E7783C800000000000000F8); runOnlyForDeploymentPostprocessing = 0;};"
      print "\t\t5E7783C800000000000000F6 = {isa = PBXBuildFile; fileRef = 5E7783C800000000000000F7;};"
      print "\t\t5E7783C800000000000000F8 = {isa = PBXBuildFile; fileRef = 5E7783C800000000000000F9;};"
    }
    /End PBXFileReference section/ {
      n = split("X.h x.h Y.h y.h", h, " ")
      for (i = 1; i <= n; i++) printf "\t\t5E7783C8000000000000F00%d = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.h; path = %s; sourceTree = \"<group>\";};\n", i, h[i]
      print "\t\t5E7783C8000000000000F0F1 = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.h; path = gone.h; sourceTree = \"<group>\";};"
      print "\t\t5E7783C800000000000000F7 = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.h; path = res.h; sourceTree = \"<group>\";};"
      print "\t\t5E7783C800000000000000F9 = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.h; path = res2.h; sourceTree = \"<group>\";};"
      print "\t\t5E7783C8000000000000F0F2 = {isa = PBXVariantGroup; children = (5E7783C8000000000000F0F3); name = v.h; sourceTree = \"<group>\";};"
      print "\t\t5E7783C8000000000000F0F3 = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.h; path = v.h; sourceTree = \"<group>\";};"
    }
    /mainGroup = / { print "\t\t\tprojectReferences = ({ProductGroup = 5E7783C8000000000000000C; ProjectRef = 5E7783C80000000000000013;});" }
    { print }
    /PRODUCT_NAME = "\$\(TARGET_NAME\)";/ { print "\t\t\t\tARCHS = x86_64;\n\t\t\t\tGCC_C_LANGUAGE_STANDARD = gnu11;\n\t\t\t\tGCC_ENABLE_PASCAL_STRINGS = NO;" }
    /^\t*5E7783C80000000000000015 \/\* Headers \*\/,$/ { print "\t\t\t\t5E7783C800000000000000F1,\n\t\t\t\t5E7783C800000000000000F2,\n\t\t\t\t5E7783C800000000000000F5," }
    /^\t*Public,$/ { print "\t\t\t\t\tPrivate," }
    /^\t*5E7783C80000000000000007 \/\* loose\.h \*\/,$/ {
      for (i = 1; i <= 4; i++) printf "\t\t\t\t5E7783C8000000000000F00%d,\n", i
      print "\t\t\t\t5E7783C8000000000000F0F1,\n\t\t\t\t5E7783C8000000000000F0F2,\n\t\t\t\t5E7783C800000000000000F7,\n\t\t\t\t5E7783C800000000000000F9,"
    }
  ' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" |
  awk '!done && /PRODUCT_NAME = "\$\(TARGET_NAME\)";/ { sub(/"\$\(TARGET_NAME\)"/, "Renamed"); done = 1 } { print }' |
  awk '!/^\t*5E7783C80000000000000004 \/\* c\.h \*\/,$/ && !/^\t*5E7783C80000000000000006 \/\* other\.h \*\/,$/' |
  sed -e '/5E7783C80000000000000004 \/\* c\.h \*\/ = {/,/};/ s|path = c\.h;|path = GroupB/sub/c.h;|' \
      -e '/5E7783C80000000000000004 \/\* c\.h \*\/ = {/,/};/ s|sourceTree = "<group>";|sourceTree = SOURCE_ROOT;|' \
      -e '/5E7783C80000000000000006 \/\* other\.h \*\/ = {/,/};/ s|path = other\.h;|path = GroupB/other.h;|' \
      -e '/5E7783C80000000000000006 \/\* other\.h \*\/ = {/,/};/ s|sourceTree = "<group>";|sourceTree = SOURCE_ROOT;|' \
      -e '/5E7783C80000000000000003 \/\* b\.h \*\/ = {/,/};/ s|path = b\.h;|path = "b'"$_e"'.h";|' \
      -e '/loose\.h \*\/ = {/,/};/ s/sourcecode\.c\.h/sourcecode.objcpp.h/' \
    >"$W/project.xcodeproj/project.pbxproj"
}
# lines PREFIX TEXT...: $T/cerr is one line per TEXT, in order, each PREFIX then TEXT.
lines() {
  _p=$1; shift
  _i=0 _bad=
  for _x in "$@"; do
    _i=$((_i + 1))
    case $(sed -n "${_i}p" "$T/cerr") in ("$_p$_x"*) ;; (*) _bad="$_bad line $_i not '$_x';" ;; esac
  done
  [ "$(wc -l <"$T/cerr" | tr -d ' ')" = "$#" ] || _bad="$_bad $(wc -l <"$T/cerr" | tr -d ' ') lines, not $#;"
  [ -z "$_bad" ]
}
walk || flunk "could not lay out the walk's project"
refused "a refusal at each place of the walk" GroupA/res.h 'as a resource' -- --build-dir "$B" --target Lib \
  "$W/project.xcodeproj"
set -- "target Lib copies header GroupA/res.h as a resource" "target Lib copies header GroupA/res2.h as a resource" \
  "target Lib's script phase 5E7783C800000000000000F1 has outputs" \
  "target Lib's script phase 5E7783C800000000000000F2 has outputs" \
  "the project refers to other projects" \
  "build file 5E7783C80000000000000017 of target Lib's Headers phase has ATTRIBUTES (Public, Private)" \
  "PRODUCT_NAME = Renamed (target:Release) is not the target's name" \
  "header $W/GroupB/b$_e.h's key b$_e.h is not ASCII" "header $W/GroupB/b$_e.h's key Lib/b$_e.h is not ASCII" \
  "file reference 5E7783C80000000000000007 (loose.h) is a sourcecode.objcpp.h" \
  "variant group 5E7783C8000000000000F0F2 holds header 5E7783C8000000000000F0F3" \
  "header 5E7783C80000000000000006 (GroupB/other.h), which build file 5E7783C80000000000000021 names, is in no group" \
  "header 5E7783C80000000000000004 (GroupB/sub/c.h), which build file 5E7783C80000000000000019 names, is in no group" \
  "header map project-headers: keys X.h" "header map project-headers: keys Y.h"
lines 'drydock-xcode: target Lib: ' "$@" && pass "hmap --all-refusals goes on past each place of the walk: $# lines" ||
  flunk "hmap --all-refusals, the walk:$_bad $(cat "$T/cerr")"
rm -rf "$B" && mkdir -p "$B"
rc=0; limit 20 "$X" flags --all-refusals --build-dir "$B" --sdk-path "$S" --target Lib --language c "$W/project.xcodeproj" \
  >"$T/raw" 2>"$T/cerr" || rc=$?
cp "$T/cerr" "$T/walk" || exit 1
head -n "$#" "$T/walk" >"$T/cerr"
lines 'drydock-xcode: target Lib, c: flags needs the header maps hmap cannot write: ' "$@" && [ "$rc" = 1 ] &&
  [ ! -s "$T/raw" ] && [ "$(sed -n "$(($# + 1))p" "$T/walk")" = "drydock-xcode: target Lib, c: GCC_ENABLE_PASCAL_STRINGS = NO (target:Release): no golden pins its clang arguments in c" ] &&
  [ "$(wc -l <"$T/walk" | tr -d ' ')" = $(($# + 1)) ] &&
  pass "flags --all-refusals lists them all, worded as flags words them, then the arguments'" ||
  flunk "flags --all-refusals, the walk: exit $rc,$_bad $(cat "$T/walk")"
# Past a header whose explicitFileType is no string (in another target's Headers phase and no group), the headers in no
# group the build files name after it.
lay settings-headermap
: >"$W/GroupA/bad.h" || exit 1
awk '
    /End PBXFileReference section/ {
      print "\t\t5E7783C800000000000000F9 = {isa = PBXFileReference; explicitFileType = (a, b); lastKnownFileType = sourcecode.c.h; path = bad.h; sourceTree = \"<group>\";};"
      print "\t\t5E7783C800000000000000F8 = {isa = PBXBuildFile; fileRef = 5E7783C800000000000000F9;};"
    }
    { print }
    /^\t*5E7783C80000000000000021 \/\* other\.h in Headers \*\/,$/ { print "\t\t\t\t5E7783C800000000000000F8," }' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" | awk '!/^\t*5E7783C80000000000000004 \/\* c\.h \*\/,$/' |
  sed -e '/5E7783C80000000000000004 \/\* c\.h \*\/ = {/,/};/ s|path = c\.h;|path = GroupB/sub/c.h;|' \
      -e '/5E7783C80000000000000004 \/\* c\.h \*\/ = {/,/};/ s|sourceTree = "<group>";|sourceTree = SOURCE_ROOT;|' \
  >"$W/project.xcodeproj/project.pbxproj"
refused "a header's explicitFileType no string, and a header in no group" 5E7783C800000000000000F9 explicitFileType -- \
  --build-dir "$B" --target Lib "$W/project.xcodeproj"
lines 'drydock-xcode: target Lib: ' 'file reference 5E7783C800000000000000F9 (bad.h) has an explicitFileType that is not a string' \
  'header 5E7783C80000000000000004 (GroupB/sub/c.h), which build file 5E7783C80000000000000019 names, is in no group' &&
  pass "hmap --all-refusals goes on past a file type it cannot read" || flunk "hmap --all-refusals, a file type:$_bad $(cat "$T/cerr")"
# Past a temporary directory leaving --build-dir, the target's first phase (a header copied as a resource) and its
# headers (the target's name, not its PRODUCT_NAME, one of them).
lay settings-headermap
: >"$W/GroupA/res.h" || exit 1
awk '
    /Begin PBXSourcesBuildPhase section/ {
      print "\t\t5E7783C800000000000000F5 = {isa = PBXResourcesBuildPhase; buildActionMask = 2147483647; files = (5E7783C800000000000000F6); runOnlyForDeploymentPostprocessing = 0;};"
      print "\t\t5E7783C800000000000000F6 = {isa = PBXBuildFile; fileRef = 5E7783C800000000000000F7;};"
    }
    /End PBXFileReference section/ {
      print "\t\t5E7783C800000000000000F7 = {isa = PBXFileReference; lastKnownFileType = sourcecode.c.h; path = res.h; sourceTree = \"<group>\";};"
    }
    /^\t*5E7783C80000000000000015 \/\* Headers \*\/,$/ { print "\t\t\t\t5E7783C800000000000000F5," }
    { print }
    /^\t*5E7783C80000000000000007 \/\* loose\.h \*\/,$/ { print "\t\t\t\t5E7783C800000000000000F7," }' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" |
  sed -e 's/name = Lib;/name = "..\/..\/..\/x";/' -e 's/PRODUCT_NAME = "$(TARGET_NAME)";/PRODUCT_NAME = Lib;/' \
    -e '/loose\.h \*\/ = {/,/};/ s/sourcecode\.c\.h/sourcecode.objcpp.h/' >"$W/project.xcodeproj/project.pbxproj"
refused "a temporary directory leaving --build-dir, and a header type" TARGET_TEMP_DIR -- --build-dir "$B" \
  --target ../../../x "$W/project.xcodeproj"
lines 'drydock-xcode: target ../../../x: ' 'TARGET_TEMP_DIR = ' 'target ../../../x copies header GroupA/res.h as a resource' \
  "PRODUCT_NAME = Lib (target:Release) is not the target's name" \
  'file reference 5E7783C80000000000000007 (loose.h) is a sourcecode.objcpp.h' &&
  pass "hmap --all-refusals goes on past the directory" || flunk "hmap --all-refusals, the directory:$_bad $(cat "$T/cerr")"

# A header that is not there: in a group and no phase it is mapped to its path (settings-header-missing's gone.h); in a
# Headers phase, or under a directory leading out of the project, it is refused.
lay settings-header-missing
rm -f "$W/Lib.h"
refused "a header in a Headers phase that is not there" B2A600000000000000000004 Lib.h 'does not exist' -- \
  --build-dir "$B" --target Lib "$W/project.xcodeproj"
lay settings-header-missing
mkdir -p "$T/away" && ln -s "$T/away" "$W/away" || exit 1
sed 's|path = gone.h;|path = away/gone.h;|' "$FX/settings-header-missing/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
refused "a header not there, under a link out of the project" B2A60000000000000000000E away/gone.h 'outside the project' -- \
  --build-dir "$B" --target Lib "$W/project.xcodeproj"
lay settings-header-missing
mkdir "$W/here" || exit 1
sed 's|path = gone.h;|path = here/deeper/gone.h;|' "$FX/settings-header-missing/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
dump "$B/project.build/Release/Lib.build/Lib-project-headers.hmap"
[ "$rc" = 0 ] && grep -q "^gone\.h	$W/here/deeper/	gone\.h\$" "$T/raw" &&
  pass "a header not there, two directories down, one of them not there either, is mapped to its path" ||
  flunk "a header not there, under a directory not there: exit $rc, $(cat "$T/err") $(cat "$T/raw")"

# A symbolic link under --build-dir, leading out of it: refused before any directory is made, and nothing made.
lay settings-headermap
mkdir -p "$T/outside" && ln -s "$T/outside" "$B/project.build"
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
case $rc:$(cat "$T/err") in
  (1:*"$B/project.build"*"symbolic link"*)
    if [ -n "$(ls -A "$T/outside")" ] || [ "$(cd "$B" && find . | sort | tr '\n' ' ')" != ". ./project.build " ]; then
      flunk "a symbolic link under --build-dir: refused, but made $(cd "$T" && find outside b | tr '\n' ' ')"
    else pass "refuses a symbolic link under --build-dir, making nothing: $(cut -c1-200 "$T/err")"; fi ;;
  (*) flunk "a symbolic link under --build-dir: exit $rc, $(cut -c1-300 "$T/err")" ;;
esac
rm -f "$B/project.build"

# A header in a Headers phase that no group under mainGroup holds (a SOURCE_ROOT file, so the project still opens).
lay settings-headermap
awk '!/^\t*5E7783C80000000000000004 \/\* c\.h \*\/,$/' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" |
  sed -e '/5E7783C80000000000000004 \/\* c\.h \*\/ = {/,/};/ s|path = c\.h;|path = GroupB/sub/c.h;|' \
      -e '/5E7783C80000000000000004 \/\* c\.h \*\/ = {/,/};/ s|sourceTree = "<group>";|sourceTree = SOURCE_ROOT;|' \
  >"$W/project.xcodeproj/project.pbxproj"
refused "a header in a Headers phase but in no group" 5E7783C80000000000000004 c.h 'no group' -- --build-dir "$B" \
  --target Lib "$W/project.xcodeproj"
# ATTRIBUTES no golden shows: Public and Private together, and an unknown value.
lay settings-headermap
awk '{ print } /^\t*Public,$/ { print "\t\t\t\t\tPrivate," }' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
refused "ATTRIBUTES (Public, Private)" 5E7783C80000000000000017 'Public, Private' -- --build-dir "$B" --target Lib \
  "$W/project.xcodeproj"
lay settings-headermap
sed 's/^\([[:space:]]*\)Public,$/\1Project,/' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
refused "ATTRIBUTES (Project)" 5E7783C80000000000000017 Project -- --build-dir "$B" --target Lib "$W/project.xcodeproj"
# Another target whose public headers the maps name: a framework, and a PRODUCT_NAME other than its name.
lay settings-headermap
awk '!done && /productType = "com.apple.product-type.library.static";/ { sub(/library\.static/, "framework"); done = 1 } { print }' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
refused "another target with public headers that is a framework" Lib 'is a framework' 'an application or a tool built' -- \
  --build-dir "$B" --target Other "$W/project.xcodeproj"
lay settings-headermap
awk '!done && /PRODUCT_NAME = "\$\(TARGET_NAME\)";/ { sub(/"\$\(TARGET_NAME\)"/, "Renamed"); done = 1 } { print }' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
refused "another target's PRODUCT_NAME other than its name" "target Lib's PRODUCT_NAME is Renamed" -- \
  --build-dir "$B" --target Other "$W/project.xcodeproj"
# A sourcecode.cpp.h header in a group is mapped as a C header is (settings-header-same-name's lru.hpp); in a Headers
# phase it is refused. Header types no golden pins: another header type, and a header's extension without a type.
lay settings-headermap
sed '/loose\.h \*\/ = {/,/};/ s/sourcecode\.c\.h/sourcecode.cpp.h/' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
dump "$B/project.build/Release/Lib.build/Lib-project-headers.hmap"
[ "$rc" = 0 ] && grep -q "^loose\.h	$W/GroupA/	loose\.h\$" "$T/raw" &&
  pass "a sourcecode.cpp.h header in a group is mapped to its path" ||
  flunk "loose.h a sourcecode.cpp.h: exit $rc, $(cat "$T/err") $(cat "$T/raw")"
lay settings-headermap
sed '/c\.h \*\/ = {/,/};/ s/sourcecode\.c\.h/sourcecode.cpp.h/' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
refused "a sourcecode.cpp.h header in a Headers phase" 5E7783C80000000000000004 sourcecode.cpp.h 'headers phase' -- \
  --build-dir "$B" --target Lib "$W/project.xcodeproj"
lay settings-headermap
sed '/loose\.h \*\/ = {/,/};/ s/sourcecode\.c\.h/sourcecode.objcpp.h/' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
refused "another header type" 5E7783C80000000000000007 loose.h sourcecode.objcpp.h -- --build-dir "$B" --target Lib \
  "$W/project.xcodeproj"
lay settings-headermap
sed '/loose\.h \*\/ = {/,/};/ { /lastKnownFileType/d; }' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
refused "a header's extension without a file type" 5E7783C80000000000000007 loose.h 'no file type' -- --build-dir "$B" \
  --target Lib "$W/project.xcodeproj"
# explicitFileType before lastKnownFileType, as Xcode reads them and as describe does: a Headers-phase file whose
# explicit type is Objective-C is no header, so refused as the phase's other files are; a group's is not mapped.
lay settings-headermap
sed '/c\.h \*\/ = {/,/};/ s/lastKnownFileType = sourcecode\.c\.h;/explicitFileType = sourcecode.c.objc; &/' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
grep -q 'explicitFileType = sourcecode.c.objc; lastKnownFileType = sourcecode.c.h;' "$W/project.xcodeproj/project.pbxproj" ||
  flunk "c.h was not given an explicitFileType"
refused "a Headers-phase file whose explicitFileType is sourcecode.c.objc" 5E7783C80000000000000004 sourcecode.c.objc \
  'headers phase' -- --build-dir "$B" --target Lib "$W/project.xcodeproj"
lay settings-headermap
sed '/loose\.h \*\/ = {/,/};/ s/lastKnownFileType = sourcecode\.c\.h;/explicitFileType = sourcecode.c.objc; &/' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
dump "$B/project.build/Release/Lib.build/Lib-project-headers.hmap"
[ "$rc" = 0 ] && grep -q '^c\.h	' "$T/raw" && ! grep -q '^loose\.h	' "$T/raw" &&
  pass "a group's file whose explicitFileType is sourcecode.c.objc is not mapped as a header" ||
  flunk "loose.h with explicitFileType sourcecode.c.objc: exit $rc, $(cat "$T/err") $(cut -f1 "$T/raw" | tr '\n' ' ')"

# A present explicitFileType that is no string is refused, not skipped for lastKnownFileType: a list, on a group's header
# in no phase; and the same header with a string one writes the maps.
lay settings-headermap
sed '/loose\.h \*\/ = {/,/};/ s/lastKnownFileType = sourcecode\.c\.h;/explicitFileType = (a, b); &/' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
grep -q 'explicitFileType = (a, b); lastKnownFileType = sourcecode.c.h;' "$W/project.xcodeproj/project.pbxproj" ||
  flunk "loose.h was not given a list explicitFileType"
refused "a header whose explicitFileType is a list" 5E7783C80000000000000007 explicitFileType -- --build-dir "$B" \
  --target Lib "$W/project.xcodeproj"
lay settings-headermap
sed '/loose\.h \*\/ = {/,/};/ s/lastKnownFileType = sourcecode\.c\.h;/explicitFileType = sourcecode.c.h; &/' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
run --build-dir "$B" --target Lib "$W/project.xcodeproj"
[ "$rc" = 0 ] && [ -s "$B/project.build/Release/Lib.build/Lib-project-headers.hmap" ] &&
  pass "a header whose explicitFileType is the string sourcecode.c.h writes the maps" ||
  flunk "loose.h with explicitFileType sourcecode.c.h: exit $rc, $(cat "$T/err")"

# flags passes the maps, so where hmap refuses a target, flags does too, with hmap's reason: every target of the three
# real projects (Xcode 27's defaults), and copies taking them past their first refusal to the header maps' own.
same() {  # WHAT T W ARGS...: hmap refused, and flags with the same reason
  _what=$1 _t=$2 _w=$3; shift 3
  rm -rf "$B" && mkdir -p "$B"
  run --xcode 27 --build-dir "$B" --sdk-path "$S" --target "$_t" "$@" "$_w/project.xcodeproj"
  _hr=$rc; sed "s/^drydock-xcode: target [^:]*: //" "$T/err" >"$T/hwhy"
  rc=0; "$X" flags --xcode 27 --build-dir "$B" --sdk-path "$S" --target "$_t" --language c "$@" "$_w/project.xcodeproj" \
    >"$T/raw" 2>"$T/err" || rc=$?
  if [ "$_hr" = 0 ]; then
    # hmap writes the maps: flags refuses nothing of them.
    case $rc:$(cat "$T/err") in
      (0:* | 1:*) grep -q 'flags needs the header maps' "$T/err" && flunk "$_what: hmap wrote its maps, yet flags: $(cut -c1-300 "$T/err")" ||
        { nwritten=$((nwritten + 1)); pass "$_what: hmap writes its maps, and flags refuses none of them"; } ;;
      (*) flunk "$_what: hmap wrote its maps; flags exit $rc, $(cut -c1-300 "$T/err")" ;;
    esac
    return
  fi
  if [ "$_hr" != 1 ]; then flunk "$_what: hmap exit $_hr"; return; fi
  case $rc:$(cat "$T/err") in
    (1:*"$(cat "$T/hwhy")") [ -s "$T/raw" ] && flunk "$_what: flags printed" || pass "$_what: flags refused as hmap is: $(cut -c1-200 "$T/hwhy")" ;;
    (*) flunk "$_what: flags exit $rc, $(cut -c1-300 "$T/err"), not hmap's $(cut -c1-200 "$T/hwhy")" ;;
  esac
}
real() {  # NAME: laid out as its skeleton in $T/w/NAME; W
  rm -rf "$T/w/$1" && lay_skeleton "$FX/$1" "$T/w/$1" && W=$(cd -P "$T/w/$1" && pwd)
}
nwritten=0
for f in iterm2-3.2.9 iterm2-3.0.15 colorpicker-3.2.9; do
  real "$f" || { flunk "$f: could not lay it out"; continue; }
  while read -r t; do
    same "$f $t" "$t" "$W"
  done <"$FX/$f/targets.txt"
done
# iTerm2 3.2.9's SSKeychain, a static library, holds iTermTip.h as a project header, as iTerm2, an application, does:
# mapped as settings-header-app-lib's shared.h, each its own.
real iterm2-3.2.9
rm -rf "$B" && mkdir -p "$B"
run --xcode 27 --configuration Deployment --build-dir "$B" --sdk-path "$S" --target SSKeychain "$W/project.xcodeproj"
dump "$B/project.build/Deployment/SSKeychain.build/SSKeychain-project-headers.hmap"
[ "$rc" = 0 ] && grep -q '^iTermTip\.h	' "$T/raw" &&
  pass "iTerm2's SSKeychain maps iTermTip.h, in iTerm2's and its Headers phases" ||
  flunk "iTerm2's SSKeychain: exit $rc, $(cut -c1-300 "$T/err")"
# ColorPicker, a framework with public headers, HEADERMAP_USES_VFS YES and ALWAYS_SEARCH_USER_PATHS = NO, as
# settings-user-paths-types' Fw: mapped as it is, and with DEFINES_MODULE = NO, where Xcode's HEADERMAP_USES_VFS is
# NO (settings-compile-framework-off's FwOff). With CLANG_ENABLE_MODULES = YES, DEFINES_MODULE YES or NO, which no
# golden of a framework compared shows, refused.
real colorpicker-3.2.9
rm -rf "$B" && mkdir -p "$B"
run --xcode 27 --build-dir "$B" --sdk-path "$S" --target ColorPicker "$W/project.xcodeproj"
dump "$B/project.build/Release/ColorPicker.build/ColorPicker-own-target-headers.hmap"
[ "$rc" = 0 ] && grep -q '	ColorPicker/	' "$T/raw" &&
  pass "ColorPicker's public headers are mapped to ColorPicker/NAME in its own map" ||
  flunk "ColorPicker: exit $rc, $(cat "$T/err") $(head -3 "$T/raw" | tr '\n' ' ')"
dump "$B/project.build/Release/ColorPicker.build/ColorPicker-all-non-framework-target-headers.hmap"
[ "$rc" = 0 ] && [ ! -s "$T/raw" ] && pass "ColorPicker's all-non-framework-target-headers is empty, as Fw's" ||
  flunk "ColorPicker's all-non-framework-target-headers: exit $rc, $(head -3 "$T/raw" | tr '\n' ' ')"
real colorpicker-3.2.9
sed 's/DEFINES_MODULE = YES;/DEFINES_MODULE = NO;/' "$FX/colorpicker-3.2.9/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
grep -qF 'DEFINES_MODULE = NO;' "$W/project.xcodeproj/project.pbxproj" || flunk "ColorPicker does not set DEFINES_MODULE"
rm -rf "$B" && mkdir -p "$B"
run --xcode 27 --build-dir "$B" --sdk-path "$S" --target ColorPicker "$W/project.xcodeproj"
dump "$B/project.build/Release/ColorPicker.build/ColorPicker-own-target-headers.hmap"
[ "$rc" = 0 ] && grep -q '	ColorPicker/	' "$T/raw" && pass "ColorPicker with DEFINES_MODULE = NO is mapped as FwOff" ||
  flunk "ColorPicker with DEFINES_MODULE = NO: exit $rc, $(cat "$T/err")"
for m in 'CLANG_ENABLE_MODULES = YES;:DEFINES_MODULE = YES;' 'CLANG_ENABLE_MODULES = YES;:DEFINES_MODULE = NO;'; do
  real colorpicker-3.2.9
  sed -e "s/CLANG_ENABLE_MODULES = NO;/${m%%:*}/" -e "s/DEFINES_MODULE = YES;/${m#*:}/" \
    "$FX/colorpicker-3.2.9/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
  grep -qF "${m#*:}" "$W/project.xcodeproj/project.pbxproj" && grep -qF 'CLANG_ENABLE_MODULES = YES;' "$W/project.xcodeproj/project.pbxproj" ||
    flunk "ColorPicker was not set $m"
  refused "ColorPicker with $m" HEADERMAP_USES_VFS 'CLANG_ENABLE_MODULES NO or unset and DEFINES_MODULE YES or NO, not YES and' -- \
    --xcode 27 --build-dir "$B" --sdk-path "$S" --target ColorPicker "$W/project.xcodeproj"
done

# A data model compiled: settings-data-model's, an Xcode 7 model naming no codeGenerationType, generates no header,
# and its maps are empty, as the goldens compared above. Its current version's contents naming one, missing (iTerm2's
# skeleton lays out its model's directory alone), a link, or a model in no Sources phase: refused.
M=Model.xcdatamodeld/Model.xcdatamodel
lay settings-data-model
sed 's|<entity name="Item" |<entity name="Item" codeGenerationType="class" |' "$FX/settings-data-model/$M/contents" >"$W/$M/contents"
grep -q 'codeGenerationType="class"' "$W/$M/contents" || flunk "settings-data-model's entity was not given a codeGenerationType"
refused "a data model whose entity names a codeGenerationType" Model.xcdatamodeld codeGenerationType -- --build-dir "$B" \
  --target App "$W/project.xcodeproj"
awk 'BEGIN { for (i = 0; i < 1000; i++) printf "<!-- %04d padding the contents past one read -->\n", i }
  { print } /<entity / { print "<!-- codeGenerationType -->" }' "$FX/settings-data-model/$M/contents" >"$W/$M/contents"
refused "a data model naming codeGenerationType past its first 4096 bytes" Model.xcdatamodeld codeGenerationType -- \
  --build-dir "$B" --target App "$W/project.xcodeproj"
lay settings-data-model
rm "$W/$M/contents"
refused "a data model whose current version holds no contents" Model.xcdatamodeld 'no contents file' -- \
  --build-dir "$B" --target App "$W/project.xcodeproj"
lay settings-data-model
mv "$W/$M/contents" "$T/contents" && ln -s "$T/contents" "$W/$M/contents" || exit 1
refused "a data model whose contents is a link" Model.xcdatamodeld 'no contents file' -- \
  --build-dir "$B" --target App "$W/project.xcodeproj"
lay settings-data-model
sed '/currentVersion = /d' "$FX/settings-data-model/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
refused "a data model with no current version" Model.xcdatamodeld 'current version' -- \
  --build-dir "$B" --target App "$W/project.xcodeproj"
real iterm2-3.0.15
run --xcode 27 --configuration Deployment --build-dir "$B" --sdk-path "$S" --target iTerm2 "$W/project.xcodeproj"
grep -q 'data model Model.xcdatamodeld: its current version Model.xcdatamodel is not a directory' "$T/err" &&
  pass "iTerm2's data model, laid out as a directory alone, is refused" || flunk "iTerm2's data model: exit $rc, $(cat "$T/err")"

# Each product-type case no golden pins, refused naming it: settings-product-types (and settings-data-model) edited.
PT=settings-product-types
pt() {  # AWK-PROGRAM: settings-product-types laid out, its project run through AWK-PROGRAM
  lay $PT
  awk "$1" "$FX/$PT/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj" || exit 1
  cmp -s "$FX/$PT/project.xcodeproj/project.pbxproj" "$W/project.xcodeproj/project.pbxproj" && flunk "pt: the project is unchanged"
}
pt '{ print } /DEFINES_MODULE = YES;/ { print "\t\t\t\tHEADERMAP_USES_VFS = NO;" }'
refused "a framework with HEADERMAP_USES_VFS = NO" 'HEADERMAP_USES_VFS = NO' 'for a framework' "Xcode's YES" -- \
  --xcode 27 --build-dir "$B" --sdk-path "$S" --target Fw "$W/project.xcodeproj"
pt '{ print } /DEFINES_MODULE = YES;/ { print "\t\t\t\tHEADERMAP_USES_VFS = YES;" }'
run --xcode 27 --build-dir "$B" --sdk-path "$S" --target Fw "$W/project.xcodeproj"
[ "$rc" = 0 ] && pass "control: a framework with HEADERMAP_USES_VFS = YES, Xcode's, as Fw's golden" ||
  flunk "a framework with HEADERMAP_USES_VFS = YES: exit $rc, $(cat "$T/err")"
pt '{ sub(/com\.apple\.product-type\.framework/, "com.apple.product-type.library.static"); print }'
refused "a static library's named headers beside a built application" 'target Fw' 'is a static library' \
  'com.apple.product-type.application' 'but for a static library built' -- --xcode 27 --build-dir "$B" --sdk-path "$S" \
  --target App "$W/project.xcodeproj"
pt '{ print } /B2A200000000000000000005 \/\* App\.h in Headers \*\/,/ { print "\t\t\t\tB2A20000000000000000001A /* FwProject.h in Headers */," }'
refused "a project header in an application's and a framework's Headers phases" FwProject.h \
  'static libraries and applications' -- \
  --xcode 27 --build-dir "$B" --sdk-path "$S" --target App "$W/project.xcodeproj"
pt '{ sub(/com\.apple\.product-type\.application/, "com.apple.product-type.tool"); print }'
refused "a tool's own headers" 'target App' 'is a com.apple.product-type.tool' -- --xcode 27 --build-dir "$B" \
  --sdk-path "$S" --target App "$W/project.xcodeproj"
pt '{ print } /fileRef = B2A200000000000000000004 \/\* App\.h \*\/;/ { print "\t\t\tsettings = {ATTRIBUTES = (Public, ); };" }'
refused "the built application with a public header" 'target App' 'with public or private headers, or not the one built' -- \
  --xcode 27 --build-dir "$B" --sdk-path "$S" --target App "$W/project.xcodeproj"
refused "an application with a public header beside a built tool" 'target App' \
  'with public or private headers, or not the one built' -- --xcode 27 --build-dir "$B" --sdk-path "$S" --target Tool \
  "$W/project.xcodeproj"
# Another target's named headers in a built framework's maps: an application's, refused as above; a static library's
# and a framework's are refused by their own checks, so none reaches a framework's all-non-framework-target-headers.
refused "an application's named headers in a built framework's maps" 'target App' \
  'with public or private headers, or not the one built' -- --xcode 27 --build-dir "$B" --sdk-path "$S" --target Fw \
  "$W/project.xcodeproj"
# Settings pinned for some product types alone: ALWAYS_SEARCH_USER_PATHS = NO for a static library (NoUser), a
# framework, a tool and an application (settings-user-paths-types'), not a bundle; USE_HEADERMAP = NO for an
# application (settings-no-headermap's App).
for c in 'USE_HEADERMAP = NO;:Fw:framework:application' 'USE_HEADERMAP = NO;:Tool:tool:application'; do
  l=${c%%:*} r=${c#*:}; tg=${r%%:*} r=${r#*:}; ty=${r%%:*} only=${r#*:}
  pt '{ print } /PRODUCT_NAME = "\$\(TARGET_NAME\)";/ { print "\t\t\t\t'"$l"'" }'
  [ "$only" = static ] && only=library.static
  refused "$l for a $ty" "${l%;}" "for a com.apple.product-type.$ty" "but for a com.apple.product-type.$only" -- \
    --xcode 27 --build-dir "$B" --sdk-path "$S" --target "$tg" "$W/project.xcodeproj"
done
lay settings-more-products
project_set "$W" 'ALWAYS_SEARCH_USER_PATHS = NO;' || exit 1
refused "ALWAYS_SEARCH_USER_PATHS = NO for a bundle" 'ALWAYS_SEARCH_USER_PATHS = NO' 'for a com.apple.product-type.bundle' \
  'but for a com.apple.product-type.library.static, a com.apple.product-type.framework, a com.apple.product-type.tool, a com.apple.product-type.application' \
  -- --build-dir "$B" --sdk-path "$S" --target Bundle "$W/project.xcodeproj"
with 'USE_HEADERMAP = NO;'
refused "USE_HEADERMAP = NO for a static library" 'USE_HEADERMAP = NO' 'for a com.apple.product-type.library.static' \
  'but for a com.apple.product-type.application' -- --build-dir "$B" --sdk-path "$S" --target Lib "$W/project.xcodeproj"
lay settings-no-headermap
run --build-dir "$B" --sdk-path "$S" --target App "$W/project.xcodeproj"
[ "$rc" = 0 ] && [ -z "$(written)" ] && pass "control: settings-no-headermap's App, an application, writes no map" ||
  flunk "settings-no-headermap's App: exit $rc, $(cat "$T/err")"
lay settings-user-paths
run --build-dir "$B" --sdk-path "$S" --target NoUser "$W/project.xcodeproj"
[ "$rc" = 0 ] && pass "control: settings-user-paths' NoUser, a static library, writes its maps" ||
  flunk "settings-user-paths' NoUser: exit $rc, $(cat "$T/err")"
# A data model in no Sources phase, or in a target that is not an application (settings-data-model's App is one).
lay settings-data-model
awk '/B2A700000000000000000006 \/\* Model\.xcdatamodeld in Sources \*\/,/ { next }
  { print } /B2A700000000000000000003 \/\* Sources \*\/,/ { print "\t\t\t\tB2A7000000000000000000F1 /* Resources */," }
  /Begin PBXSourcesBuildPhase section/ { print "\t\tB2A7000000000000000000F1 = {isa = PBXResourcesBuildPhase; buildActionMask = 2147483647; files = (B2A700000000000000000006,); runOnlyForDeploymentPostprocessing = 0;};" }' \
  "$FX/settings-data-model/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
grep -q 'B2A7000000000000000000F1 /\* Resources \*/,' "$W/project.xcodeproj/project.pbxproj" || flunk "App was not given a Resources phase"
refused "a data model in no Sources phase" Model.xcdatamodeld 'in no Sources phase' -- --build-dir "$B" --target App \
  "$W/project.xcodeproj"
lay settings-data-model
sed 's/com\.apple\.product-type\.application/com.apple.product-type.tool/' \
  "$FX/settings-data-model/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
refused "a data model in a tool" Model.xcdatamodeld 'com.apple.product-type.tool' 'but in an application' -- \
  --build-dir "$B" --target App "$W/project.xcodeproj"

# Usage.
usage() {  # WHAT VERB ARG...
  _what=$1 _verb=$2; shift 2
  rc=0; "$X" "$_verb" "$@" >"$T/raw" 2>"$T/err" || rc=$?
  case $(sed -n 1p "$T/err") in ("usage: drydock-xcode $_verb"*) _ok=1 ;; (*) _ok=0 ;; esac
  [ "$rc" = 2 ] && [ "$_ok" = 1 ] && [ ! -s "$T/raw" ] && pass "usage: $_what exits 2" || flunk "usage: $_what: exit $rc, $(cat "$T/err")"
}
usage "hmap without --build-dir" hmap --target Lib "$W/project.xcodeproj"
usage "hmap without a target" hmap --build-dir "$B" "$W/project.xcodeproj"
usage "hmap with a language" hmap --build-dir "$B" --target Lib --language c "$W/project.xcodeproj"
usage "hmap with a relative --build-dir" hmap --build-dir b --target Lib "$W/project.xcodeproj"
usage "hmap --all-refusals twice" hmap --all-refusals --all-refusals --build-dir "$B" --target Lib "$W/project.xcodeproj"
"$X" hmap 2>&1 | grep -q -e '\[--all-refusals\]' && pass "the usage line offers --all-refusals" ||
  flunk "the usage line does not offer --all-refusals"
usage "hmap-dump without a file" hmap-dump
usage "hmap-dump with two files" hmap-dump "$M" "$M"

# The man page states the rules.
MAN=$(cd "$HERE/../.." && pwd)/man/drydock-xcode.1
sed 's/\\-/-/g' "$MAN" | tr '\n' ' ' >"$T/man"
for want in 'drydock-xcode hmap' 'drydock-xcode hmap-dump' 'project-headers' 'case-insensitive' 'DerivedSources'; do
  case $(cat "$T/man") in
    (*"$want"*) pass "the man page says $want" ;;
    (*) flunk "the man page does not say $want" ;;
  esac
done

echo "hmap_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: hmap_test.sh'
