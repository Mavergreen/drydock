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
#   unterminated string, a key clang's lookup does not reach) and one with a string not UTF-8, exit 1, nothing
#   printed; it reads both byte orders. Refused, exit 1, nothing written, naming the setting, its value and where it
#   is set: a header-map setting at a value no golden pins (hmap and flags alike); and, naming the headers, two
#   headers one key names (case-insensitively, as clang looks keys up), a header in two Headers phases, a script
#   phase's outputs (which Xcode may map), a target whose temporary directory leaves --build-dir. Usage errors exit 2.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
LC_ALL=C; export LC_ALL
HERE=$(cd "$(dirname "$0")" && pwd)
FX=$HERE/fixtures
. "$HERE/lib/skeleton.sh"
. "$HERE/lib/chain.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-hmap.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
T=$(cd -P "$T" && pwd) || exit 1
. "$HERE/lib/gmalloc.sh"
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

B=$T/b S=$T/s D=$T/d H=$T/h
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
lay() {  # NAME: the fixture copied to $T/w/NAME; W its real path; B emptied
  rm -rf "$T/w/$1" "$B"
  mkdir -p "$T/w" "$B" || return 1
  cp -R "$FX/$1" "$T/w/$1" || return 1
  W=$(cd -P "$T/w/$1" && pwd)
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

# The goldens: every built fixture's targets.
n=0 nfiles=0 ngold=0 rows=0 nother=0
for d in "$FX"/*/; do
  name=$(basename "$d")
  [ -f "$d/capture.txt" ] || continue
  [ "$(sed -n 's/^kind //p' "$d/capture.txt")" = build ] || continue
  c=$(sed -n 's/^configurations \([^ ]*\).*/\1/p' "$d/capture.txt")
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
    [ -s "$T/roles" ] || { flunk "$name $t: no header-map goldens"; continue; }
    while read -r role; do
      case $role in
        (traditional) echo "./project.build/$c/$t.build/$pn.hmap" ;;
        (*) echo "./project.build/$c/$t.build/$pn-$role.hmap" ;;
      esac
    done <"$T/roles" | sort >"$T/want"
    written >"$T/got"
    cmp -s "$T/want" "$T/got" || { flunk "$name $t: wrote $(tr '\n' ' ' <"$T/got"), not $(tr '\n' ' ' <"$T/want")"; continue; }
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
for setting in 'USE_HEADERMAP = NO' 'HEADERMAP_INCLUDES_FLAT_ENTRIES_FOR_TARGET_BEING_BUILT = NO' \
    'HEADERMAP_INCLUDES_PROJECT_HEADERS = NO' 'HEADERMAP_INCLUDES_NONPUBLIC_NONPRIVATE_HEADERS = NO' \
    'HEADERMAP_INCLUDES_FRAMEWORK_ENTRIES_FOR_ALL_PRODUCT_TYPES = NO' 'HEADERMAP_USES_FRAMEWORK_PREFIX_ENTRIES = NO' \
    'ALWAYS_SEARCH_USER_PATHS = NO' 'ALWAYS_USE_SEPARATE_HEADERMAPS = YES' 'HEADERMAP_USES_VFS = YES' \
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
done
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
# A header in two targets' Headers phases.
lay settings-headermap
awk '{ print } /^\t*5E7783C80000000000000021 \/\* other\.h in Headers \*\/,$/ { print "\t\t\t\t5E7783C80000000000000017 /* a.h in Headers */," }' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
refused "a header in two Headers phases" a.h Lib Other -- --build-dir "$B" --target Other "$W/project.xcodeproj"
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
refused "another target with public headers that is a framework" Lib com.apple.product-type.framework -- \
  --build-dir "$B" --target Other "$W/project.xcodeproj"
lay settings-headermap
awk '!done && /PRODUCT_NAME = "\$\(TARGET_NAME\)";/ { sub(/"\$\(TARGET_NAME\)"/, "Renamed"); done = 1 } { print }' \
  "$FX/settings-headermap/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
refused "another target's PRODUCT_NAME other than its name" "target Lib's PRODUCT_NAME is Renamed" -- \
  --build-dir "$B" --target Other "$W/project.xcodeproj"
# Header types no golden pins: another header type, and a header's extension without a type.
lay settings-headermap
sed '/loose\.h \*\/ = {/,/};/ s/sourcecode\.c\.h/sourcecode.cpp.h/' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
refused "a sourcecode.cpp.h header" 5E7783C80000000000000007 loose.h sourcecode.cpp.h -- --build-dir "$B" --target Lib \
  "$W/project.xcodeproj"
lay settings-headermap
sed '/loose\.h \*\/ = {/,/};/ { /lastKnownFileType/d; }' "$FX/settings-headermap/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
refused "a header's extension without a file type" 5E7783C80000000000000007 loose.h 'no file type' -- --build-dir "$B" \
  --target Lib "$W/project.xcodeproj"

# flags passes the maps, so where hmap refuses a target, flags does too, with hmap's reason: every target of the three
# real projects (Xcode 27's defaults), and copies taking them past their first refusal to the header maps' own.
same() {  # WHAT T W ARGS...: hmap refused, and flags with the same reason
  _what=$1 _t=$2 _w=$3; shift 3
  rm -rf "$B" && mkdir -p "$B"
  run --xcode 27 --build-dir "$B" --sdk-path "$S" --target "$_t" "$@" "$_w/project.xcodeproj"
  _hr=$rc; sed "s/^drydock-xcode: target [^:]*: //" "$T/err" >"$T/hwhy"
  rc=0; "$X" flags --xcode 27 --build-dir "$B" --sdk-path "$S" --target "$_t" --language c "$@" "$_w/project.xcodeproj" \
    >"$T/raw" 2>"$T/err" || rc=$?
  if [ "$_hr" != 1 ]; then flunk "$_what: hmap exit $_hr"; return; fi
  case $rc:$(cat "$T/err") in
    (1:*"$(cat "$T/hwhy")") [ -s "$T/raw" ] && flunk "$_what: flags printed" || pass "$_what: flags refused as hmap is: $(cut -c1-200 "$T/hwhy")" ;;
    (*) flunk "$_what: flags exit $rc, $(cut -c1-300 "$T/err"), not hmap's $(cut -c1-200 "$T/hwhy")" ;;
  esac
}
real() {  # NAME: laid out as its skeleton in $T/w/NAME; W
  rm -rf "$T/w/$1" && lay_skeleton "$FX/$1" "$T/w/$1" && W=$(cd -P "$T/w/$1" && pwd)
}
for f in iterm2-3.2.9 iterm2-3.0.15 colorpicker-3.2.9; do
  real "$f" || { flunk "$f: could not lay it out"; continue; }
  while read -r t; do
    same "$f $t" "$t" "$W"
  done <"$FX/$f/targets.txt"
done
real iterm2-3.2.9
grep -v 'ALWAYS_SEARCH_USER_PATHS = NO;' "$FX/iterm2-3.2.9/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
same "iTerm2 3.2.9's SSKeychain, a header in two Headers phases" SSKeychain "$W" --configuration Deployment
grep -q 'is in target iTerm2.s Headers phase and target SSKeychain.s' "$T/hwhy" &&
  pass "iTerm2's SSKeychain reaches the header in two Headers phases" || flunk "iTerm2's SSKeychain: $(cat "$T/hwhy")"
real colorpicker-3.2.9
sed 's/ALWAYS_SEARCH_USER_PATHS = NO;/HEADERMAP_USES_VFS = NO;/' "$FX/colorpicker-3.2.9/project.xcodeproj/project.pbxproj" \
  >"$W/project.xcodeproj/project.pbxproj"
same "ColorPicker, a framework with public headers" ColorPicker "$W"
grep -q 'is a com.apple.product-type.framework' "$T/hwhy" &&
  pass "ColorPicker reaches its framework's public headers" || flunk "ColorPicker: $(cat "$T/hwhy")"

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
