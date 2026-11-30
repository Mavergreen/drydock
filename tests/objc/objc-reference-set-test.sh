#!/bin/sh
# platform: macOS-only -- builds and runs the native runtime capture tool and real host libclang over pinned SDKs
# spec: scripts/objc-reference-set.sh header -- the versioned reference set: SDK facts, the floor
#       runtime capture with its R1 root-method witness, and the manifest that binds them.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
# spec: build/msc.sh -- SHIPYARD_SCRIPTS, where shipyard's fetchers are (CTest passes it; a standalone run finds it).
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
FX="$HERE/fixtures"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-reference-set-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
. "$HERE/lib/objc_staged_scripts.sh"
REFSET="$(stage_objc_scripts "$T/staged")/objc-reference-set.sh"
PREFIX=${MAVERGREEN_OBJC_CLANG_PREFIX:-}
if [ -z "$PREFIX" ]; then
  case "$(uname -m)" in x86_64) short=clang22; flavor=native ;; arm64) short=clang22-cross; flavor=cross ;; *) exit 4 ;; esac
  version=$(tr -d '[:space:]' < "$ROOT/components/objc-reference-clang/version")
  PREFIX=$(sh "$SHIPYARD_SCRIPTS/fetch_product_pkg.sh" --asset "mavericks-clang-22-$flavor-$version.pkg" "$short" "$version" "${MAVERICKS_BUILD_ROOT:-${TMPDIR:-/tmp}/mm-build}/objc-reference-$short-$version")
fi
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/err" ] || tail -15 "$T/err" >&2; exit 1; }
OPEN='openURLs:withApplicationAtURL:options:configuration:error:'
# spec: scripts/objc-reference-set.sh header -- the committed recipe declares no framework override (a pristine
#       10.9.5). PLAIN is the small recipe the fixtures below are made for; OVRECIPE adds a Security override.
RECIPE="$ROOT/reference/objc-recipes/mavericks-10.9.recipe"
PLAIN="$T/plain.recipe"
OVRECIPE="$T/override.recipe"
grep '^floor-framework-override ' "$RECIPE" >/dev/null && fail 'the committed recipe declares a floor-framework-override'
{ grep -E '^(name|floor-os|floor-build|floor-arch) ' "$RECIPE"
  for i in /usr/lib/libobjc.A.dylib /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation \
    /System/Library/Frameworks/Foundation.framework/Versions/C/Foundation /System/Library/Frameworks/AppKit.framework/Versions/C/AppKit \
    /System/Library/Frameworks/Carbon.framework/Versions/A/Carbon /System/Library/Frameworks/CoreData.framework/Versions/A/CoreData \
    /System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore \
    /System/Library/Frameworks/QuartzCore.framework/Versions/A/Frameworks/CoreImage.framework/Versions/A/CoreImage \
    /System/Library/Frameworks/CFNetwork.framework/Versions/A/CFNetwork; do printf 'floor-image %s\n' "$i"; done
  grep -E '^(floor-sdk-arch|newer-sdk-arch) ' "$RECIPE"
  printf 'floor-header System/Library/Frameworks/AppKit.framework/Headers/AppKit.h\n'
  for h in runtime message objc-exception objc-sync; do printf 'floor-header usr/include/objc/%s.h\n' "$h"; done
  printf 'newer-header System/Library/Frameworks/AppKit.framework/Headers/AppKit.h\n'
  for c in NSURLSession NSURLSessionConfiguration NSURLSessionDataTask NSURLSessionDownloadTask NSURLSessionTask NSURLSessionUploadTask \
    __NSCFMemoryHTTPCookieStorage __NSCFMemoryURLCache __NSCFMemoryURLCredentialStorage; do printf 'initialize-change %s\n' "$c"; done
  grep -E '^root-selector ' "$RECIPE"
  printf 'root-subset %s\n' 'autorelease +- _NSZombie_ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder' \
    'class + NSLeafProxy _NSZombie_ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder' \
    'release +- _NSZombie_ __NSAtom __NSMessageBuilder' 'retain +- _NSZombie_ __NSAtom __NSMessageBuilder'
  printf 'root-exception %s\n' NSLeafProxy Object _NSZombie_ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder
  grep -E '^(behavior-class|behavior-selector|absent-target) ' "$RECIPE"
} >"$PLAIN"
{ cat "$PLAIN"; printf 'floor-framework-override Security=/System/Library/Frameworks/Security.framework/Versions/A/Security.original\n'; } >"$OVRECIPE"

# spec: scripts/objc-reference-set.sh header -- units: an SDK's public units, each framework with a current
#       Headers/ (nested ones too) and each /usr/lib dylib the recipe maps usr/include prefixes to.
U="$T/units-sdk"; UF="$U/System/Library/Frameworks"
mkdir -p "$UF/Umb.framework/Versions/A/Headers/sub" "$UF/Umb.framework/Versions/1.0/Headers" \
  "$UF/Umb.framework/Versions/A/Frameworks/Inner.framework/Versions/A/Headers" \
  "$UF/Bare.framework/Versions/A/Headers" "$UF/NoHeaders.framework/Versions/A/Resources" "$UF/Hid.framework/Versions/A/Headers/zz" "$UF/Bare.framework/Versions/A/Headers/zz" \
  "$U/usr/include/sys" "$U/usr/include/edit" "$U/usr/include/readline"
for h in Umb.framework/Versions/A/Headers/Umb.h Umb.framework/Versions/A/Headers/A.h Umb.framework/Versions/A/Headers/b.h \
  Umb.framework/Versions/A/Headers/sub/c.h Umb.framework/Versions/1.0/Headers/old.h Bare.framework/Versions/A/Headers/z.h \
  Bare.framework/Versions/A/Headers/y.h Umb.framework/Versions/A/Frameworks/Inner.framework/Versions/A/Headers/Inner.h \
  Umb.framework/Versions/A/Frameworks/Inner.framework/Versions/A/Headers/i.h Hid.framework/Versions/A/Headers/hid.h \
  Hid.framework/Versions/A/Headers/a.h Hid.framework/Versions/A/Headers/zz/Hid.h Bare.framework/Versions/A/Headers/zz/Bare.h; do : >"$UF/$h"; done
for f in Umb Bare Umb.framework/Versions/A/Frameworks/Inner NoHeaders Hid; do
  ln -s A "$UF/$f.framework/Versions/Current"
  case "$f" in NoHeaders|Hid) ;; *) ln -s Versions/Current/Headers "$UF/$f.framework/Headers" ;; esac
done
ln -s Versions/Current/Frameworks "$UF/Umb.framework/Frameworks"
ln -s ../../../../Bare.framework "$UF/Umb.framework/Versions/A/Frameworks/Bare.framework"
ln -s ../../../../NoHeaders.framework "$UF/Umb.framework/Versions/A/Frameworks/NoAlias.framework"
for h in top.h sys/s1.h sys/s2.h edit/e.h; do : >"$U/usr/include/$h"; done
ln -s ../edit/e.h "$U/usr/include/readline/e.h"
units() {
  { cat "$PLAIN"; printf '%s\n' "$1"; } >"$T/units.recipe"
  rc=0; sh "$REFSET" units --recipe "$T/units.recipe" "$U" floor >"$T/out" 2>"$T/err" || rc=$?
}
MAPS='usr-include-unit floor usr/include/sys usr/lib/libSystem.B.dylib
usr-include-unit floor usr/include/top.h usr/lib/libSystem.B.dylib
usr-include-unit floor usr/include/edit usr/lib/libedit.3.dylib
usr-include-unit newer usr/include/absent usr/lib/libabsent.dylib
floor-parse-target x86_64-apple-macos10.9
newer-parse-target arm64-apple-macos11.0
out-of-scope floor System/Library/Frameworks/Umb.framework/Versions/1.0 a non-current version'
UH="System/Library/Frameworks/Umb.framework/Versions/A/Headers"
IH="System/Library/Frameworks/Umb.framework/Versions/A/Frameworks/Inner.framework/Versions/A/Headers"
BH="System/Library/Frameworks/Bare.framework/Versions/A/Headers"
HH="System/Library/Frameworks/Hid.framework/Versions/A/Headers"
units "$MAPS"
printf '%s\t%s\t%s\t%s\n' \
  System/Library/Frameworks/Bare.framework framework parse "$BH/y.h $BH/z.h $BH/zz/Bare.h" \
  System/Library/Frameworks/Hid.framework framework parse "$HH/hid.h $HH/a.h $HH/zz/Hid.h" \
  System/Library/Frameworks/Umb.framework framework parse "$UH/Umb.h $UH/A.h $UH/b.h $UH/sub/c.h" \
  System/Library/Frameworks/Umb.framework/Frameworks/Inner.framework framework parse "$IH/Inner.h $IH/i.h" \
  usr/lib/libSystem.B.dylib dylib parse 'usr/include/sys/s1.h usr/include/sys/s2.h usr/include/top.h' \
  usr/lib/libedit.3.dylib dylib parse usr/include/edit/e.h >"$T/want"
[ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" || fail "units exits $rc and printed: $(tr '\t' '|' <"$T/out")"
for f in NoHeaders.framework Umb.framework/Frameworks/NoAlias.framework; do
  grep -Fx "objc-reference-set: no headers: System/Library/Frameworks/$f" "$T/err" >/dev/null || fail "units did not name $f as having no headers"
done
units "$(printf '%s\n' "$MAPS" | grep -v -e top.h -e usr/include/sys)
usr-include-unit floor usr/include usr/lib/libSystem.B.dylib"
[ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" || fail "units under a broader prefix exits $rc and printed: $(tr '\t' '|' <"$T/out")"
units "$MAPS
unit-exclusion floor System/Library/Frameworks/Bare.framework not in the floor's ABI;  two spaces kept
header-exclusion floor $UH/b.h private by design
unit-headers floor System/Library/Frameworks/Umb.framework/Frameworks/Inner.framework $IH/i.h $IH/Inner.h"
printf '%s\t%s\t%s\t%s\n' \
  System/Library/Frameworks/Bare.framework framework excluded "not in the floor's ABI;  two spaces kept" \
  System/Library/Frameworks/Hid.framework framework parse "$HH/hid.h $HH/a.h $HH/zz/Hid.h" \
  System/Library/Frameworks/Umb.framework framework parse "$UH/Umb.h $UH/A.h $UH/sub/c.h" \
  System/Library/Frameworks/Umb.framework/Frameworks/Inner.framework framework parse "$IH/i.h $IH/Inner.h" \
  usr/lib/libSystem.B.dylib dylib parse 'usr/include/sys/s1.h usr/include/sys/s2.h usr/include/top.h' \
  usr/lib/libedit.3.dylib dylib parse usr/include/edit/e.h >"$T/want"
[ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" || fail "units with exclusions exits $rc and printed: $(tr '\t' '|' <"$T/out")"
unrefused() {
  what=$1; shift
  [ "$rc" = 4 ] && [ ! -s "$T/out" ] || fail "units accepted $what ($rc)"
  for s in "$@"; do grep -F -- "$s" "$T/err" >/dev/null || fail "units refused $what, but not for: $s"; done
}
units "$(printf '%s\n' "$MAPS" | grep -v top.h)
usr-include-unit floor usr/include/readline usr/lib/libedit.3.dylib"
unrefused 'an unmapped usr/include header and a prefix reaching nothing' \
  'usr/include header usr/include/top.h matches no usr-include-unit and no header-exclusion' \
  'usr-include-unit floor usr/include/readline matches no header'
units "$(printf '%s\n' "$MAPS" | grep -v top.h)
header-exclusion floor usr/include/top.h not a library header"
[ "$rc" = 0 ] && ! grep -F top.h "$T/out" >/dev/null || fail "an excluded unmapped header exits $rc"
units "$MAPS
header-exclusion floor $UH/b.h r
header-exclusion floor $UH/b.h r"
unrefused 'a repeated header-exclusion' "repeated header-exclusion floor $UH/b.h r"
units "$MAPS
$(grep '^floor-image ' "$PLAIN" | head -1)"
unrefused 'a repeated floor-image' "repeated $(grep '^floor-image ' "$PLAIN" | head -1)"
units "$MAPS
header-exclusion floor usr/include/edit/e.h r"
unrefused 'a unit left with no header' 'unit usr/lib/libedit.3.dylib has no header to parse'
units "$MAPS
newer-parse-target arm64-apple-macos11.3"
unrefused 'a second parse target' 'repeated newer-parse-target'
units "$MAPS
usr-include-unit floor usr/include/sys usr/lib/libother.dylib"
unrefused 'a prefix mapped twice' 'repeated usr-include-unit floor usr/include/sys'
# spec: scripts/objc-reference-set.sh header -- unit-include names an SDK directory and unit-context another parsed
#       unit's header; neither changes what units prints, and each line that names anything else is refused.
units "$MAPS"; cp "$T/out" "$T/plain.out"
units "$MAPS
unit-include floor usr/lib/libedit.3.dylib usr/include/edit
unit-include floor usr/lib/libedit.3.dylib usr/include/sys
unit-context floor System/Library/Frameworks/Bare.framework $UH/A.h
unit-context floor System/Library/Frameworks/Bare.framework usr/include/top.h"
[ "$rc" = 0 ] && cmp -s "$T/out" "$T/plain.out" || fail "units with include dirs and context headers exits $rc and printed: $(tr '\t' '|' <"$T/out")"
units "$MAPS
unit-exclusion floor System/Library/Frameworks/Hid.framework r
header-exclusion floor $UH/b.h r
unit-include floor usr/lib/libedit.3.dylib usr/include/nosuch
unit-include floor usr/lib/libedit.3.dylib usr/include/top.h
unit-include floor usr/lib/libnone.dylib usr/include/sys
unit-include floor System/Library/Frameworks/Hid.framework usr/include/sys
unit-context floor System/Library/Frameworks/Bare.framework $BH/y.h
unit-context floor System/Library/Frameworks/Bare.framework usr/include/nosuch.h
unit-context floor System/Library/Frameworks/Bare.framework System/Library/Frameworks/Umb.framework/Versions/1.0/Headers/old.h
unit-context floor System/Library/Frameworks/Bare.framework $HH/hid.h
unit-context floor System/Library/Frameworks/Bare.framework $UH/b.h
unit-context floor System/Library/Frameworks/Hid.framework $UH/A.h
unit-context floor usr/lib/libnone.dylib $UH/A.h"
unrefused 'include dirs and context headers that name nothing they may' \
  'unit-include floor usr/lib/libedit.3.dylib names usr/include/nosuch, not a directory of this SDK' \
  'unit-include floor usr/lib/libedit.3.dylib names usr/include/top.h, not a directory of this SDK' \
  'unit-include floor usr/lib/libnone.dylib names no unit of this SDK' \
  'unit-include floor System/Library/Frameworks/Hid.framework names the excluded unit' \
  "unit-context floor System/Library/Frameworks/Bare.framework names $BH/y.h, its own header" \
  'unit-context floor System/Library/Frameworks/Bare.framework names usr/include/nosuch.h, a header no unit holds' \
  'unit-context floor System/Library/Frameworks/Bare.framework names System/Library/Frameworks/Umb.framework/Versions/1.0/Headers/old.h, a header no unit holds' \
  "unit-context floor System/Library/Frameworks/Bare.framework names $HH/hid.h, a header of the excluded unit System/Library/Frameworks/Hid.framework" \
  "unit-context floor System/Library/Frameworks/Bare.framework names $UH/b.h, which a header-exclusion removes" \
  'unit-context floor System/Library/Frameworks/Hid.framework names the excluded unit' \
  'unit-context floor usr/lib/libnone.dylib names no unit of this SDK'
ln -s ../.. "$U/usr/include/up"
units "$MAPS
unit-include floor usr/lib/libedit.3.dylib usr/include/up"
rm "$U/usr/include/up"
unrefused 'an include dir that resolves to the SDK itself' \
  'unit-include floor usr/lib/libedit.3.dylib names usr/include/up, not a directory of this SDK'
ln -s ../../../../usr/include "$UF/Umb.framework/Versions/A/Headers/inc"
units "$MAPS
unit-context floor System/Library/Frameworks/Bare.framework $UH/inc/top.h"
rm "$UF/Umb.framework/Versions/A/Headers/inc"
unrefused 'a context header named through a symlink' \
  "unit-context floor System/Library/Frameworks/Bare.framework names $UH/inc/top.h, a header no unit holds"
mkdir -p "$UF/Twin.framework/Versions/A"
ln -s ../../../Bare.framework/Versions/A/Headers "$UF/Twin.framework/Versions/A/Headers"
ln -s A "$UF/Twin.framework/Versions/Current"
units "$MAPS"
unrefused 'two units holding one header' \
  "header $BH/y.h belongs to both System/Library/Frameworks/Bare.framework and System/Library/Frameworks/Twin.framework"
units "$MAPS
unit-exclusion floor System/Library/Frameworks/Twin.framework shares Bare's headers"
grep -Fx "$(printf 'System/Library/Frameworks/Twin.framework\tframework\texcluded\tshares Bare'"'"'s headers')" "$T/out" >/dev/null ||
  fail "an excluded unit sharing another's headers exits $rc and printed: $(tr '\t' '|' <"$T/out")"
rm -rf "$UF/Twin.framework"
: >"$T/outside.h"
ln -s ../../System/Library/Frameworks/Umb.framework/Versions/1.0/Headers/old.h "$U/usr/include/stale.h"
ln -s nowhere.h "$U/usr/include/dangling.h"
ln -s "$T/outside.h" "$U/usr/include/out.h"
units "$MAPS"
rm "$U/usr/include/stale.h" "$U/usr/include/dangling.h" "$U/usr/include/out.h"
unrefused 'symlinks that reach no unit' \
  'symlink usr/include/stale.h reaches System/Library/Frameworks/Umb.framework/Versions/1.0/Headers/old.h, a header no unit holds' \
  'symlink usr/include/dangling.h does not resolve' 'outside.h is outside the SDK'
units "$MAPS
unit-headers floor usr/lib/libabsent.dylib usr/include/top.h
unit-headers floor System/Library/Frameworks/Bare.framework $BH/y.h $BH/y.h $BH/none.h $UH/A.h $BH/z.h
header-exclusion floor $BH/z.h r"
unrefused 'unit-headers it cannot use' 'unit-headers floor usr/lib/libabsent.dylib names no unit of this SDK' \
  "unit-headers floor System/Library/Frameworks/Bare.framework names $BH/y.h twice" \
  "unit-headers floor System/Library/Frameworks/Bare.framework names $BH/none.h, not a header of this SDK" \
  "unit-headers floor System/Library/Frameworks/Bare.framework names $UH/A.h, a header of System/Library/Frameworks/Umb.framework" \
  "unit-headers floor System/Library/Frameworks/Bare.framework names $BH/z.h, which a header-exclusion removes"
mkdir -p "$UF/Inner.framework/Headers"; : >"$UF/Inner.framework/Headers/x.h"
units "$MAPS"
rm -rf "$UF/Inner.framework"
unrefused 'two units with one bundle name' \
  'units System/Library/Frameworks/Inner.framework and System/Library/Frameworks/Umb.framework/Frameworks/Inner.framework share the bundle name Inner.framework'
units "$MAPS
usr-include-unit floor usr/include/sys$(printf '\t')junk usr/lib/libSystem.B.dylib"
unrefused 'a tab in a value' 'a control character in a usr-include-unit value'
ln -s Umb.framework/Versions/1.0 "$UF/Old.framework"
units "$MAPS"
rm "$UF/Old.framework"
unrefused 'a framework symlink to no unit' \
  'framework System/Library/Frameworks/Old.framework is a symlink to System/Library/Frameworks/Umb.framework/Versions/1.0, which is no unit'
units "$MAPS
header-exclusion floor System/Library/../x.h r
unit-headers floor usr/lib/libedit.3.dylib usr/include/edit/../top.h"
unrefused 'paths outside their form' "unexpected path System/Library/../x.h" 'unexpected path usr/include/edit/../top.h'
units "$MAPS
unit-exclusion floor System/Library/Frameworks/NoHeaders.framework none
header-exclusion floor $UH/none.h r"
unrefused 'what is not in the SDK' 'unit-exclusion floor System/Library/Frameworks/NoHeaders.framework names no unit' \
  "header-exclusion floor $UH/none.h names no header"
# spec: scripts/objc-reference-set.sh header -- every .h file in the tree is a unit's or under an out-of-scope prefix; a
#       prefix that matches nothing, or that holds a unit's header, is refused.
units "$(printf '%s\n' "$MAPS" | grep -v '^out-of-scope ')
out-of-scope floor System/Nowhere r
out-of-scope floor System/Library/Frameworks/Bare.framework r"
unrefused 'what the out-of-scope prefixes leave or overlap' \
  'header System/Library/Frameworks/Umb.framework/Versions/1.0/Headers/old.h is in no unit and under no out-of-scope prefix' \
  'out-of-scope floor System/Nowhere matches no header' \
  "out-of-scope floor System/Library/Frameworks/Bare.framework holds $BH/y.h, a header of System/Library/Frameworks/Bare.framework"
# spec: scripts/objc-reference-set.sh header -- every exclusion changes something: one naming a symlink, or a header
#       of an excluded unit, is refused, naming what it reaches.
units "$MAPS
unit-exclusion floor System/Library/Frameworks/Bare.framework r
header-exclusion floor $BH/y.h r
header-exclusion floor usr/include/readline/e.h r"
unrefused 'exclusions that do nothing' \
  "header-exclusion floor $BH/y.h names a header of the excluded unit System/Library/Frameworks/Bare.framework" \
  'header-exclusion floor usr/include/readline/e.h names a symlink to usr/include/edit/e.h, not a header'
# spec: scripts/objc-reference-set.sh header -- units takes --recipe and --owners in either order.
{ cat "$PLAIN"; printf '%s\n' "$MAPS"; } >"$T/units.recipe"
rc=0; sh "$REFSET" units --owners "$T/owners" --recipe "$T/units.recipe" "$U" floor >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] && grep -Fx "$(printf '%s\tusr/lib/libedit.3.dylib' usr/include/edit/e.h)" "$T/owners" >/dev/null ||
  fail "units with --owners before --recipe exits $rc"

# spec: tools/objc-runtime-inventory.m header -- the capture tool, over fixture classes loaded into it.
sh "$REFSET" capture-tool --output "$T/capture" 2>"$T/err" || fail 'capture tool did not build'
fixture() {  # $1 output, then -D flags
  out=$1; shift
  env -i PATH=/usr/bin:/bin "$HOST_CC" -O1 \
    -Wno-objc-protocol-method-implementation "$@" -dynamiclib "$FX/runtime-roots.m" -framework Foundation -lobjc -o "$out" 2>"$T/err" ||
    fail "fixture $out did not build"
}
# spec: tools/objc-runtime-inventory.m header -- a weak link to a library this host lacks: its image-dep is -absent.
: >"$T/empty.c"
env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib -install_name /usr/lib/libmgabsent.dylib "$T/empty.c" -o "$T/absent.dylib" 2>"$T/err" ||
  fail 'the absent stub did not build'
fixture "$T/roots.dylib" -Wl,-weak_library,"$T/absent.dylib"
fixture "$T/backfill.dylib" -DMG_BACKFILL
fixture "$T/activation.dylib" -DMG_BACKFILL -DMG_ACTIVATION_ROOT
fixture "$T/initcrash.dylib" -DMG_INIT_CRASH
fixture "$T/forkhang.dylib" -DMG_FORK_HANG
HOST="--os $(sw_vers -productVersion) --build $(sw_vers -buildVersion) --arch $(uname -m)"
BASE="--require /usr/lib/libobjc.A.dylib --require /System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
  --root-selector description --root-selector isKindOfClass: --root-selector respondsToSelector:"
PROBES="--behavior-selector description --behavior-selector isKindOfClass: --behavior-selector respondsToSelector:"
capture() {  # runs the tool with $HOST $BASE and the arguments; rc, $T/rt.tsv, $T/cl.json, $T/err
  rm -f "$T/rt.tsv" "$T/cl.json"; rc=0
  # shellcheck disable=SC2086  # HOST and BASE are option lists
  "$T/capture" $HOST $BASE "$@" --runtime-output "$T/rt.tsv" --cluster-output "$T/cl.json" 2>"$T/err" || rc=$?
}
refused() {  # $1 what, $2 a fixed string the reasons must contain
  [ "$rc" = 4 ] || fail "$1: exit $rc, want 4"
  [ ! -e "$T/rt.tsv" ] && [ ! -e "$T/cl.json" ] || fail "$1: a refused capture left output"
  grep -F "$2" "$T/err" >/dev/null || fail "$1: no reason '$2'"
}
row() {  # the exact TAB-joined row must be in $T/rt.tsv
  want=$(printf '%s\t' "$@"); want=${want%?}
  grep -Fx "$want" "$T/rt.tsv" >/dev/null || fail "missing runtime row: $*"
}

# spec: tools/objc-runtime-inventory.m header -- Fixture classes in --diagnostic mode, which a host
#       that is not clean still answers; production is exercised by the refusals below.
# shellcheck disable=SC2086  # PROBES is an option list
capture --diagnostic --allow-image "$T/roots.dylib" --behavior-class MGProxy --behavior-class NSProxy $PROBES \
  --absent NSObject - mavergreenFixtureBackfill
[ "$rc" = 0 ] || fail "fixture capture exits $rc"
[ "$(head -1 "$T/rt.tsv")" = '# objc-runtime 2' ] || fail 'missing schema line'
tail -n +2 "$T/rt.tsv" | awk -F '\t' 'NF != 7 {exit 1}' || fail 'a runtime row without seven columns'
tail -n +2 "$T/rt.tsv" >"$T/body"
LC_ALL=C sort -u "$T/body" | cmp -s - "$T/body" || fail 'runtime rows are not sorted and unique'
row check mode - - diagnostic - -
row check fixture-images - - present - -
row check absent - mavergreenFixtureBackfill absent - -NSObject
row image roots.dylib - - "$("$OTOOL" -arch "$(uname -m)" -l "$T/roots.dylib" | awk '$1 == "uuid" {print $2}')" fixture not-checked
# spec: tools/objc-runtime-inventory.m header -- R1: a root that is not NSObject answers nothing.
for k in + -; do for s in description isKindOfClass: respondsToSelector:; do
  row witness MGBareRoot "$k" "$s" - - roots.dylib
done; done
# spec: tools/objc-runtime-inventory.m header -- R1: a root lacking one selector; the gap is inherited, and a class message finds the root's instance method last.
row witness MGPartialChild - isKindOfClass: -MGPartialRoot roots.dylib roots.dylib
row witness MGPartialChild + isKindOfClass: -MGPartialRoot roots.dylib roots.dylib
row witness MGPartialChild + description +MGPartialRoot roots.dylib roots.dylib
row witness MGPartialChild - respondsToSelector: - - roots.dylib
row witness MGPartialChild + respondsToSelector: - - roots.dylib
# spec: tools/objc-runtime-inventory.m header -- R1: an NSProxy subclass resolves through NSProxy, and what that does is measured, not assumed.
# platform: which system image implements NSProxy and NSObject is the host's fact, not the fixture's.
awk -F '\t' '$1 == "witness" && $2 == "MGProxy" && $3 == "-" && $4 == "isKindOfClass:" && $5 == "-NSProxy" && $6 != "-" && $7 == "roots.dylib"' "$T/rt.tsv" | grep . >/dev/null ||
  fail 'MGProxy does not resolve isKindOfClass: through NSProxy'
awk -F '\t' '$1 == "witness" && $2 == "MGObject" && $3 == "-" && $4 == "respondsToSelector:" && $5 == "-NSObject" && $6 != "-" && $7 == "roots.dylib"' "$T/rt.tsv" | grep . >/dev/null ||
  fail 'MGObject does not resolve respondsToSelector: through NSObject'
row class MGProxy - NSProxy NSProxy roots.dylib -
row class MGPartialChild - MGPartialRoot MGPartialRoot roots.dylib -
for c in MGProxy NSProxy; do for s in description isKindOfClass: respondsToSelector:; do
  awk -F '\t' -v c="$c" -v s="$s" '$1 == "behavior" && $2 == c && $4 == s && ($5 == "returns" || $5 ~ /^raises:/) {ok=1} END {exit !ok}' "$T/rt.tsv" ||
    fail "behavior of -[$c $s] not measured"
done; done
# spec: tools/objc-runtime-inventory.m header -- Method rows: a category's replacement is active, the class's own entry shadowed.
row method MGObject - ping v16@0:8 roots.dylib active
row method MGObject - ping v16@0:8 roots.dylib shadowed
# platform: BOOL is signed char (c) in the x86_64 ABI and bool (B) in the arm64 one.
case "$(uname -m)" in x86_64) bool=c ;; *) bool=B ;; esac
row method MGPartialRoot - isKindOfClass: "${bool}24@0:8#16" roots.dylib active
awk -F '\t' '$1 == "class" && $6 == "Foundation" {f[$2] = 1} $1 == "method" && f[$2]' "$T/rt.tsv" | grep . >/dev/null || fail 'required image classes have no method rows'
# spec: tools/objc-runtime-inventory.m header -- image-dep rows: each dependency load command of each loaded image,
#       naming the image dyld loaded for it; a reexport is one; a weak link to nothing loaded is -absent, as recorded.
row image-dep roots.dylib - /System/Library/Frameworks/Foundation.framework/Versions/C/Foundation load - -
row image-dep roots.dylib - /usr/lib/libmgabsent.dylib weak-absent - -
row image-dep Foundation - /usr/lib/libobjc.A.dylib reexport - -
row image-dep Foundation - /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation reexport - -
awk -F '\t' '$1 == "image-dep" && $2 == "libSystem.B.dylib" && $4 ~ /^\/usr\/lib\/system\// && $5 == "reexport"' "$T/rt.tsv" | grep . >/dev/null ||
  fail 'libSystem has no reexport image-dep rows'
! awk -F '\t' '$1 == "image-dep" && $2 == "objc-runtime-inventory"' "$T/rt.tsv" | grep . >/dev/null || fail 'the tool recorded its own dependencies'
# spec: tools/objc-runtime-inventory.m header -- a class whose +initialize changes its superclass or its
#       method lists is measured as a program that messages it sees it: initialized, and recorded so.
row check initialize - MGReparented changes - -
row class MGReparented - MGLateParent NSObject roots.dylib -
row method MGLateParent + lateFactory @16@0:8 roots.dylib active
awk -F '\t' '$1 == "witness" && $2 == "MGReparented" && $3 == "-" && $4 == "isKindOfClass:" && $5 == "-NSObject" && $7 == "roots.dylib"' "$T/rt.tsv" | grep . >/dev/null ||
  fail 'the reparented class has no witness through its new chain'
! awk -F '\t' '$1 == "check" && $2 == "initialize" && $4 != "MGReparented" && $4 !~ /^NSURLSession/' "$T/rt.tsv" | grep . >/dev/null ||
  fail 'a class that +initialize leaves alone is recorded as changing'
# platform: on 10.9.5, +[NSURLSession initialize] and its siblings' move each class under CFNetwork's
#           __NSCFURLSession family, where their factory methods live.
if [ "$(sw_vers -productVersion)" = 10.9.5 ]; then
  for c in NSURLSession NSURLSessionConfiguration NSURLSessionDataTask NSURLSessionDownloadTask NSURLSessionTask NSURLSessionUploadTask; do
    row check initialize - "$c" changes - -
    row class "$c" - "__NSCF${c#NS}" NSObject Foundation -
  done
fi
awk -F '\t' '$1 == "witness" && $2 == "NSString" && $3 == "-" && $4 == "isKindOfClass:" && $7 == "Foundation"' "$T/rt.tsv" | grep . >/dev/null ||
  fail 'a framework class has no witness'
! grep -F "$T" "$T/rt.tsv" "$T/cl.json" >/dev/null || fail 'a host path leaked into the capture'
! grep -F "$HOME" "$T/rt.tsv" "$T/cl.json" >/dev/null || fail 'a home path leaked into the capture'
# spec: tools/objc-runtime-inventory.m header -- Cluster probes: the concrete receiver, its chain and what it implements below the public class.
for p in 'NSString +alloc' 'NSString +alloc -initWithUTF8String:' 'NSString +stringWithUTF8String:' \
         'NSMutableString +alloc' 'NSMutableString +alloc -initWithUTF8String:' 'NSMutableString +stringWithUTF8String:'; do
  grep -F "{\"id\": \"$p\", " "$T/cl.json" >/dev/null || fail "cluster probe $p missing"
done
grep -F '"id": "NSString +alloc", "class": "NSString", "construction": ["+alloc"], "concrete": "NSPlaceholderString"' "$T/cl.json" >/dev/null ||
  fail 'NSString +alloc is not measured as its placeholder'
# platform: the floor SDK declares -[NSString initWithBytes:length:encoding:] (objc-sdk-inventory-test.sh
#           asserts it), yet on 10.9.5 neither NSString nor NSObject implements it: the allocated
#           placeholder does. That is the missing-base-method case the witness must not call unsupported.
if [ "$(sw_vers -productVersion)" = 10.9.5 ]; then
  sed -n '/"id": "NSString +alloc",/p' "$T/cl.json" | grep -F '{"selector": "initWithBytes:length:encoding:", "owner": "NSPlaceholderString"}' >/dev/null ||
    fail 'the NSString placeholder witness lacks initWithBytes:length:encoding:'
  ! awk -F '\t' '$1 == "method" && ($2 == "NSString" || $2 == "NSObject") && $3 == "-" && $4 == "initWithBytes:length:encoding:"' "$T/rt.tsv" | grep . >/dev/null ||
    fail 'NSString itself implements initWithBytes:length:encoding: after all'
fi
cp "$T/rt.tsv" "$T/first.tsv"; cp "$T/cl.json" "$T/first.json"
# shellcheck disable=SC2086  # PROBES is an option list
capture --diagnostic --allow-image "$T/roots.dylib" --behavior-class MGProxy --behavior-class NSProxy $PROBES \
  --absent NSObject - mavergreenFixtureBackfill
cmp -s "$T/rt.tsv" "$T/first.tsv" && cmp -s "$T/cl.json" "$T/first.json" || fail 'captures vary across identical runs'
# spec: tools/objc-runtime-inventory.m header -- every root selector gets a witness, measured without a send;
#       behavior rows send only the --behavior-selector list, which must be root selectors safe to send.
# shellcheck disable=SC2086  # PROBES is an option list
capture --diagnostic --root-selector retain --root-selector performSelector: --behavior-class NSProxy $PROBES
[ "$rc" = 0 ] || fail "a capture with more root selectors than behavior selectors exits $rc"
awk -F '\t' '$1 == "class" && $2 == "NSProxy" {i = $6} $1 == "witness" && $2 == "NSProxy" && $3 == "-" && $4 == "performSelector:" && $7 == i' "$T/rt.tsv" | grep . >/dev/null ||
  fail 'performSelector: has no witness row'
! awk -F '\t' '$1 == "behavior" && ($4 == "retain" || $4 == "performSelector:")' "$T/rt.tsv" | grep . >/dev/null ||
  fail 'a root selector outside the behavior list was sent'
# spec: tools/objc-runtime-inventory.m header -- a class whose +initialize does not return in its probe
#       cannot be measured; the capture itself goes on, and the reason is a refusal.
capture --diagnostic --allow-image "$T/initcrash.dylib"
[ "$rc" = 0 ] || fail "a capture beside a crashing +initialize exits $rc"
grep -F "$(printf 'check\trefusal\t-\t-\tclass MGInitCrash: +initialize did not return in its probe')" "$T/rt.tsv" >/dev/null ||
  fail 'a crashing +initialize is not a refusal'
! awk -F '\t' '$1 == "check" && $2 == "initialize" && $4 == "MGInitCrash"' "$T/rt.tsv" | grep . >/dev/null || fail 'a crashing class was initialized'
# spec: tools/objc-runtime-inventory.m header -- a forked probe that never answers (MGForkHang's blocks every signal
#       and waits, as AppleScriptKit's fork on a held runtime lock did on 10.9.5) is ended, and probed again afresh:
#       MGForkHang changes only under --probe-class, so its recorded change is the re-probe's.
capture --diagnostic --allow-image "$T/forkhang.dylib"
[ "$rc" = 0 ] || fail "a capture whose forked probe hangs exits $rc"
row check initialize - MGForkHang changes - -
! awk -F '\t' '$1 == "check" && $2 == "refusal" && $5 !~ /^non-system image loaded: /' "$T/rt.tsv" | grep . >/dev/null ||
  fail 'a forked probe that hangs leaves a refusal'
# spec: tools/objc-runtime-inventory.m header -- classes are probed with each image alone and with every image loaded, and a
#       change either sees is one change: MGInitDep adds a class method when initmark.dylib is loaded, linked or not;
#       built with MG_CRASH it aborts there instead, a refusal though its own image alone probes cleanly.
printf 'int mg_initmark = 1;\n' >"$T/initmark.c"
printf '%s\n' '#import <Foundation/Foundation.h>' '#include <dlfcn.h>' '#include <objc/runtime.h>' \
  'static id mg_dep(id self, SEL _cmd) { (void)_cmd; return self; }' '@interface MGInitDep : NSObject' '@end' '@implementation MGInitDep' \
  '+ (void)initialize {' '  if (!dlsym(RTLD_DEFAULT, "mg_initmark")) return;' '#ifdef MG_CRASH' '  abort();' '#endif' \
  '  class_addMethod(object_getClass(self), sel_registerName("mgDep"), (IMP)mg_dep, "@16@0:8");' '}' '@end' >"$T/initdep.m"
env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib "$T/initmark.c" -o "$T/initmark.dylib" 2>"$T/err" &&
  env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib "$T/initdep.m" -framework Foundation -lobjc -o "$T/initdep.dylib" 2>"$T/err" &&
  env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib "$T/initdep.m" "$T/initmark.dylib" -framework Foundation -lobjc -o "$T/initdeplinked.dylib" 2>"$T/err" &&
  env -i PATH=/usr/bin:/bin "$HOST_CC" -DMG_CRASH -dynamiclib "$T/initdep.m" -framework Foundation -lobjc -o "$T/initdepcrash.dylib" 2>"$T/err" ||
  fail 'the probe context fixtures did not build'
initdep_changes() {  # the check initialize rows for MGInitDep, TAB-joined with |
  awk -F '\t' '$1 == "check" && $2 == "initialize" && $4 == "MGInitDep"' "$T/rt.tsv" | tr '\t' '|'
}
for dep in initdep initdeplinked; do
  capture --diagnostic --allow-image "$T/initmark.dylib" --allow-image "$T/$dep.dylib"
  [ "$rc" = 0 ] && [ "$(initdep_changes)" = 'check|initialize|-|MGInitDep|changes|-|-' ] ||
    fail "$dep.dylib beside initmark.dylib exits $rc and records the changes: $(initdep_changes)"
  row method MGInitDep + mgDep @16@0:8 "$dep.dylib" active
  ! awk -F '\t' '$1 == "check" && $2 == "refusal"' "$T/rt.tsv" | grep MGInitDep >/dev/null || fail "$dep.dylib's class was refused"
done
capture --diagnostic --allow-image "$T/initdepcrash.dylib"
[ "$rc" = 0 ] && ! awk -F '\t' '$1 == "check" && $2 == "refusal"' "$T/rt.tsv" | grep MGInitDep >/dev/null ||
  fail "a class that crashes only beside another image was refused alone ($rc)"
capture --diagnostic --allow-image "$T/initmark.dylib" --allow-image "$T/initdepcrash.dylib"
[ "$rc" = 0 ] && row check refusal - - 'class MGInitDep: +initialize did not return in its probe (signal 6)' - - ||
  fail "a class that crashes beside an image it does not link was not refused ($rc)"
# spec: tools/objc-runtime-inventory.m header -- a class whose forked probe ends by a signal is probed again in the tool
#       run afresh, unforked, and only that verdict counts: MGForkCrash and MGForkChange abort only in a fork of the
#       process that loaded them, and MGForkChange adds a class method when it initializes unforked.
printf '%s\n' '#import <Foundation/Foundation.h>' '#include <objc/runtime.h>' '#include <unistd.h>' \
  'static pid_t mg_loader;' '__attribute__((constructor)) static void mg_record(void) { mg_loader = getpid(); }' \
  'static id mg_made(id self, SEL _cmd) { (void)_cmd; return self; }' \
  '@interface MGForkCrash : NSObject' '@end' '@implementation MGForkCrash' '+ (void)initialize { if (getpid() != mg_loader) abort(); }' '@end' \
  '@interface MGForkChange : NSObject' '@end' '@implementation MGForkChange' \
  '+ (void)initialize { if (getpid() != mg_loader) abort(); class_addMethod(object_getClass(self), sel_registerName("mgMade"), (IMP)mg_made, "@16@0:8"); }' \
  '@end' >"$T/forkinit.m"
env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib "$T/forkinit.m" -framework Foundation -lobjc -o "$T/forkinit.dylib" 2>"$T/err" ||
  fail 'the fork-only +initialize fixture did not build'
capture --diagnostic --allow-image "$T/forkinit.dylib"
[ "$rc" = 0 ] || fail "a capture of fork-only +initialize crashes exits $rc"
! awk -F '\t' '$1 == "check" && $2 == "refusal"' "$T/rt.tsv" | grep MGFork >/dev/null || fail 'a class that crashes only in a fork was refused'
[ "$(awk -F '\t' '$1 == "check" && $2 == "initialize" && $4 ~ /^MGFork/' "$T/rt.tsv" | tr '\t' ' ')" = 'check initialize - MGForkChange changes - -' ] ||
  fail "the fork-only crashes record changes: $(awk -F '\t' '$1 == "check" && $2 == "initialize" && $4 ~ /^MGFork/' "$T/rt.tsv" | tr '\t' '|')"
row method MGForkChange + mgMade @16@0:8 forkinit.dylib active
# spec: tools/objc-runtime-inventory.m header -- a probe child that does not finish is a refusal naming its image:
#       seqneed.dylib loads after seqmark.dylib, as its preflight shows, but aborts loaded alone.
printf '#include <dlfcn.h>\n#include <stdlib.h>\n__attribute__((constructor)) static void mg_need(void) { if (!dlsym(RTLD_DEFAULT, "mg_seqmark")) abort(); }\n' >"$T/seqneed.c"
printf 'int mg_seqmark = 1;\n' >"$T/seqmark.c"
for f in seqmark seqneed; do
  env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib "$T/$f.c" -o "$T/$f.dylib" 2>"$T/err" || fail "fixture $f did not build"
done
capture --diagnostic --allow-image "$T/seqmark.dylib" --allow-image "$T/seqneed.dylib"
[ "$rc" = 0 ] && row check refusal - - "fixture image $T/seqneed.dylib: its +initialize probe did not finish (signal 6)" - - ||
  fail "a probe child that crashes loading its image is not a refusal ($rc)"
capture --allow-image "$T/seqmark.dylib" --allow-image "$T/seqneed.dylib"
refused 'a probe child that crashes in production' "fixture image $T/seqneed.dylib: its +initialize probe did not finish (signal 6)"
capture --diagnostic --behavior-class NSProxy
[ "$rc" = 2 ] || fail "a behavior class without behavior selectors exits $rc, want 2"
capture --diagnostic --root-selector release --behavior-class NSProxy --behavior-selector release
[ "$rc" = 2 ] || fail "release as a behavior selector exits $rc, want 2"
capture --diagnostic --behavior-class NSProxy --behavior-selector hash
[ "$rc" = 2 ] || fail "a behavior selector that is not a root selector exits $rc, want 2"

# spec: tools/objc-runtime-inventory.m header -- Refusals: exit 4, every reason named, nothing written.
capture --allow-image "$T/roots.dylib"
refused 'a fixture image in production' 'fixture image loaded outside --diagnostic'
DYLD_FALLBACK_LIBRARY_PATH=/usr/lib; export DYLD_FALLBACK_LIBRARY_PATH
capture
unset DYLD_FALLBACK_LIBRARY_PATH
refused 'a DYLD variable' 'dyld environment variable DYLD_FALLBACK_LIBRARY_PATH is set'
DYLD_INSERT_LIBRARIES="$T/roots.dylib"; export DYLD_INSERT_LIBRARIES
capture
unset DYLD_INSERT_LIBRARIES
refused 'an injected image' 'non-system image loaded:'
grep -F 'dyld environment variable DYLD_INSERT_LIBRARIES is set' "$T/err" >/dev/null || fail 'injection by DYLD_INSERT_LIBRARIES not named'
capture --allow-image "$T/backfill.dylib" --absent NSObject - mavergreenFixtureBackfill
refused 'a preexisting backfill' 'preexisting backfill: -[NSObject mavergreenFixtureBackfill] already resolves'
capture --diagnostic --allow-image "$T/activation.dylib"
[ "$rc" = 0 ] && row check recaulk - - present - - || fail 'diagnostic capture did not record the Recaulk root'
capture --allow-image "$T/activation.dylib"
refused 'a loaded Recaulk activation root' 'the Recaulk activation root __recaulk_objc_activate is loaded'
capture --require /System/Library/Frameworks/MavergreenNoSuch.framework/Versions/A/MavergreenNoSuch
refused 'a failed required framework load' 'required image /System/Library/Frameworks/MavergreenNoSuch.framework/Versions/A/MavergreenNoSuch failed to load in its preflight: dlopen failed: '
# spec: tools/objc-runtime-inventory.m header -- each image is first loaded in a child, the tool run afresh: one whose initializer
#       crashes, or does not return within 20 seconds, is named and never loaded by the capture, in every mode.
loader() {  # $1 output, $2 the constructor's body
  printf '#include <stdlib.h>\n#include <unistd.h>\n__attribute__((constructor)) static void mg_load(void) { %s }\n' "$2" >"$1.c"
  env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib "$1.c" -o "$1" 2>"$T/err" || fail "fixture $1 did not build"
}
loader "$T/abort.dylib" 'abort();'
loader "$T/hang.dylib" 'sleep(600);'
for m in '' --diagnostic; do
  capture $m --allow-image "$T/abort.dylib"
  refused "an image whose initializer aborts ${m:-in production}" "fixture image $T/abort.dylib failed to load in its preflight: signal 6"
done
loader "$T/exit.dylib" 'exit(0);'
capture --diagnostic --allow-image "$T/exit.dylib"
refused 'an image whose initializer exits' "fixture image $T/exit.dylib failed to load in its preflight: exit 0"
# spec: tools/objc-runtime-inventory.m header -- the preflight child is the tool run afresh, not a fork of the capture:
#       forkonly.dylib aborts in a process that forked after forkmark.dylib loaded, as 10.9.5's AppleScriptKit crashes.
printf '#include <pthread.h>\nint mg_forked;\nstatic void mg_child(void) { mg_forked = 1; }\n__attribute__((constructor)) static void mg_mark(void) { pthread_atfork(0, 0, mg_child); }\n' >"$T/forkmark.c"
printf '#include <stdlib.h>\nextern int mg_forked;\n__attribute__((constructor)) static void mg_check(void) { if (mg_forked) abort(); }\n' >"$T/forkonly.c"
env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib "$T/forkmark.c" -o "$T/forkmark.dylib" 2>"$T/err" &&
  env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib "$T/forkonly.c" "$T/forkmark.dylib" -o "$T/forkonly.dylib" 2>"$T/err" || fail 'the fork fixtures did not build'
capture --diagnostic --allow-image "$T/forkmark.dylib" --allow-image "$T/forkonly.dylib"
[ "$rc" = 0 ] && awk -F '\t' '$1 == "image" && $2 == "forkonly.dylib" && $6 == "fixture"' "$T/rt.tsv" | grep . >/dev/null ||
  fail "an image that loads in a process but not in a fork of one exits $rc"
# spec: tools/objc-runtime-inventory.m header -- the child loads the images already loaded here, in order, before its
#       candidate: seqonly.dylib, which does not link seqmark.dylib, aborts in a process where seqmark.dylib is loaded.
printf 'int mg_seqmark = 1;\n' >"$T/seqmark.c"
printf '#include <dlfcn.h>\n#include <stdlib.h>\n__attribute__((constructor)) static void mg_seq(void) { if (dlsym(RTLD_DEFAULT, "mg_seqmark")) abort(); }\n' >"$T/seqonly.c"
for f in seqmark seqonly; do
  env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib "$T/$f.c" -o "$T/$f.dylib" 2>"$T/err" || fail "fixture $f did not build"
done
capture --diagnostic --allow-image "$T/seqonly.dylib"
[ "$rc" = 0 ] || fail "seqonly.dylib alone exits $rc"
capture --diagnostic --allow-image "$T/seqmark.dylib" --allow-image "$T/seqonly.dylib"
refused 'an image that cannot load after the images before it' "fixture image $T/seqonly.dylib failed to load in its preflight: signal 6"
started=$(date +%s)
capture --diagnostic --allow-image "$T/hang.dylib"
took=$(($(date +%s) - started))
refused 'an image whose initializer hangs' "fixture image $T/hang.dylib failed to load in its preflight: no answer within 20 seconds"
[ "$took" -ge 20 ] && [ "$took" -le 35 ] || fail "the hanging image was given up on after ${took}s, not 20"
# spec: tools/objc-runtime-inventory.m header -- the image options have no fixed count: seventy images each preflight and load.
printf 'int mg_many(void) { return 1; }\n' >"$T/many.c"
env -i PATH=/usr/bin:/bin "$HOST_CC" -c "$T/many.c" -o "$T/many.o" 2>"$T/err" || fail 'the many-image object did not build'
MANY= n=0
while [ "$n" -lt 70 ]; do
  n=$((n + 1)); img="$T/many$n.dylib"
  env -i PATH=/usr/bin:/bin "$HOST_CC" -dynamiclib "$T/many.o" -install_name "$img" -o "$img" 2>"$T/err" || fail "fixture $img did not build"
  MANY="$MANY --allow-image $img"
done
capture --diagnostic $MANY
[ "$rc" = 0 ] || fail "a capture of seventy images exits $rc"
[ "$(awk -F '\t' '$1 == "image" && $2 ~ /^many[0-9]+\.dylib$/ && $6 == "fixture"' "$T/rt.tsv" | wc -l | tr -d ' ')" = 70 ] ||
  fail 'a capture of seventy images does not record each one'
capture --require "$T/roots.dylib"
refused 'a required image outside the system' 'is not a system path'
capture --absent MavergreenNoSuchClass - x
refused 'an absent-target class that is not loaded' 'class MavergreenNoSuchClass is not loaded'
rc=0; "$T/capture" --os 10.0.0 --build X --arch "$(uname -m)" $BASE --runtime-output "$T/rt.tsv" --cluster-output "$T/cl.json" 2>"$T/err" || rc=$?
refused 'an unexpected OS' 'OS version'
grep -F 'OS build' "$T/err" >/dev/null || fail 'an unexpected build is not named'
rc=0; "$T/capture" --os "$(sw_vers -productVersion)" --build "$(sw_vers -buildVersion)" --arch i386 $BASE --runtime-output "$T/rt.tsv" --cluster-output "$T/cl.json" 2>"$T/err" || rc=$?
refused 'an unexpected architecture' 'architecture'
printf 'keep\n' >"$T/rt.tsv"
rc=0; "$T/capture" $HOST $BASE --runtime-output "$T/rt.tsv" --cluster-output "$T/cl.json" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && [ "$(cat "$T/rt.tsv")" = keep ] && [ ! -e "$T/cl.json" ] || fail 'an existing output was not refused untouched'
rm -f "$T/rt.tsv"
rc=0; "$T/capture" $HOST --runtime-output "$T/rt.tsv" --cluster-output "$T/cl.json" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] || fail "missing required options exit $rc, want 2"
# spec: tools/objc-runtime-inventory.m header -- --override: DYLD_FRAMEWORK_PATH is accepted only as the
#       declared override directory, alone, and the framework must then load from there and nowhere else.
ZERO=0000000000000000000000000000000000000000000000000000000000000000
SECSYS=/System/Library/Frameworks/Security.framework/Versions/A/Security
mkdir "$T/fw" "$T/fw-other"
DYLD_FRAMEWORK_PATH="$T/fw"; export DYLD_FRAMEWORK_PATH
capture --override Security "$T/fw" "$ZERO" "$SECSYS" 'fixture reason'
refused 'an override that does not load' 'override Security did not load from'
grep -F "Security is loaded from the system ($SECSYS)" "$T/err" >/dev/null || fail 'a system Security beside an override is not named'
capture
refused 'DYLD_FRAMEWORK_PATH without an override' 'dyld environment variable DYLD_FRAMEWORK_PATH is set'
DYLD_FALLBACK_LIBRARY_PATH=/usr/lib; export DYLD_FALLBACK_LIBRARY_PATH
capture --override Security "$T/fw" "$ZERO" "$SECSYS" 'fixture reason'
unset DYLD_FALLBACK_LIBRARY_PATH
refused 'a stray dyld variable beside an override' 'dyld environment variable DYLD_FALLBACK_LIBRARY_PATH is set'
! grep -F 'dyld environment variable DYLD_FRAMEWORK_PATH is set' "$T/err" >/dev/null || fail 'the declared override directory was itself refused'
DYLD_INSERT_LIBRARIES="$T/roots.dylib"; export DYLD_INSERT_LIBRARIES
capture --override Security "$T/fw" "$ZERO" "$SECSYS" 'fixture reason'
unset DYLD_INSERT_LIBRARIES
refused 'an injected image beside an override' 'non-system image loaded:'
DYLD_FRAMEWORK_PATH="$T/fw-other"
capture --override Security "$T/fw" "$ZERO" "$SECSYS" 'fixture reason'
refused 'a DYLD_FRAMEWORK_PATH other than the override' 'dyld environment variable DYLD_FRAMEWORK_PATH is set'
unset DYLD_FRAMEWORK_PATH
# platform: on the floor host AquaTransport's Security is unsigned and loads its own dylibs; overriding
#           Security with that very binary must still refuse the images it brings in.
if [ -f /usr/share/aquatransport/aquatransport.dylib ] && [ -f "$SECSYS" ]; then
  mkdir -p "$T/fw-aqua/Security.framework/Versions/A"
  cp "$SECSYS" "$T/fw-aqua/Security.framework/Versions/A/Security"
  DYLD_FRAMEWORK_PATH="$T/fw-aqua"; export DYLD_FRAMEWORK_PATH
  capture --require-signed --override Security "$T/fw-aqua" "$(shasum -a 256 "$SECSYS" | cut -c1-64)" "$SECSYS" 'fixture reason'
  unset DYLD_FRAMEWORK_PATH
  refused 'an override that still brings in an injected image' 'non-system image loaded: /usr/share/aquatransport/aquatransport.dylib'
  grep -F 'image Security is invalid, not anchor-apple' "$T/err" >/dev/null || fail 'an unsigned override binary was not refused'
fi
# spec: scripts/objc-reference-set.sh header -- capture refuses a DYLD_* environment before building anything.
# platform: with SIP on, the kernel strips DYLD_* when it execs a protected binary such as /bin/sh, so
#           the wrapper can only be shown a dyld variable where one survives that exec. dyld-check is
#           the same refusal fed an environment on stdin, which every host can exercise.
printf 'PATH=/bin\nDYLD_FALLBACK_LIBRARY_PATH=/usr/lib\n' >"$T/env"
rc=0; sh "$REFSET" dyld-check <"$T/env" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F 'dyld variables set: DYLD_FALLBACK_LIBRARY_PATH' "$T/err" >/dev/null || fail "dyld-check did not refuse a dyld variable ($rc)"
printf 'PATH=/bin\nNOT_DYLD_X=1\nX=DYLD_Y=1\n' | sh "$REFSET" dyld-check >"$T/out" 2>"$T/err" || fail 'dyld-check refused an environment without dyld variables'
# spec: scripts/objc-reference-set.sh header -- --floor-framework-override: the source must verify as
#       Apple-signed code in its private bundle copy, a reason is required, and nothing is left behind.
rc=0; sh "$REFSET" capture --recipe "$PLAIN" --floor-framework-override "Security=$T/roots.dylib" --override-reason 'fixture reason' --output "$T/ov1" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && [ ! -e "$T/ov1" ] && grep -F 'is not Apple-signed code' "$T/err" >/dev/null || fail "an unsigned override source was not refused ($rc)"
[ -z "$(ls -A "$T" | grep '^\.objc-reference')" ] || fail 'a refused override left its work directory'
rc=0; sh "$REFSET" capture --recipe "$PLAIN" --floor-framework-override "Security=$T/roots.dylib" --output "$T/ov1" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] || fail "an override without a reason exits $rc, want 2"
rc=0; sh "$REFSET" capture --recipe "$OVRECIPE" --output "$T/ov1" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] && [ ! -e "$T/ov1" ] || fail "a recipe's override without a reason exits $rc, want 2"
rc=0; sh "$REFSET" capture --recipe "$PLAIN" --floor-framework-override "../Security=$T/roots.dylib" --override-reason x --output "$T/ov1" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] || fail "a malformed override name exits $rc, want 2"
UNEXERCISED=
if DYLD_FALLBACK_LIBRARY_PATH=/usr/lib sh -c env | grep '^DYLD_FALLBACK_LIBRARY_PATH=' >/dev/null; then
  DYLD_FALLBACK_LIBRARY_PATH=/usr/lib; export DYLD_FALLBACK_LIBRARY_PATH
  rc=0; sh "$REFSET" capture --recipe "$PLAIN" --output "$T/cap" 2>"$T/err" || rc=$?
  unset DYLD_FALLBACK_LIBRARY_PATH
  [ "$rc" = 4 ] && [ ! -e "$T/cap" ] && grep -F 'dyld variables set: DYLD_FALLBACK_LIBRARY_PATH' "$T/err" >/dev/null ||
    fail "capture wrapper did not refuse a dyld environment ($rc)"
  DYLD_FALLBACK_LIBRARY_PATH=/usr/lib; export DYLD_FALLBACK_LIBRARY_PATH
  rc=0; sh "$REFSET" capture --recipe "$PLAIN" --floor-framework-override "Security=$T/roots.dylib" --override-reason x --output "$T/cap" 2>"$T/err" || rc=$?
  unset DYLD_FALLBACK_LIBRARY_PATH
  [ "$rc" = 4 ] && [ ! -e "$T/cap" ] && grep -F 'dyld variables set: DYLD_FALLBACK_LIBRARY_PATH' "$T/err" >/dev/null ||
    fail "capture wrapper did not refuse a dyld environment beside an override ($rc)"
else
  UNEXERCISED="the wrapper's live DYLD_* refusal: this host strips DYLD_* when it execs /bin/sh"
fi
# spec: scripts/objc-reference-set.sh header -- capture --diagnostic runs the reviewed floor closure on
#       any host, keeps whatever it refused as rows and records the wrapper's identities; build
#       refuses the result.
# spec: scripts/objc-reference-set.sh header -- a floor-image that does not load fails the capture by name; with a
#       floor-image-exclusion it is never passed to the tool.
ABORT="$(CDPATH= cd -P -- "$T" && pwd -P)/abort.dylib"
{ cat "$PLAIN"; printf 'floor-image %s\n' "$ABORT"; } >"$T/abort.recipe"
rc=0; sh "$REFSET" capture --recipe "$T/abort.recipe" --diagnostic --output "$T/diag" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && [ ! -e "$T/diag" ] && grep -F "required image $ABORT failed to load in its preflight: signal 6" "$T/err" >/dev/null ||
  fail "a capture whose floor-image aborts exits $rc"
printf 'floor-image-exclusion %s an initializer that aborts\n' "$ABORT" >>"$T/abort.recipe"
rc=0; sh "$REFSET" capture --recipe "$T/abort.recipe" --diagnostic --output "$T/diag" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] && [ -f "$T/diag/floor-runtime.tsv" ] && [ -f "$T/diag/cluster-witnesses.json" ] ||
  fail "a diagnostic capture through the wrapper exits $rc"
! grep -F abort.dylib "$T/diag/floor-runtime.tsv" "$T/err" >/dev/null || fail 'the capture was given an excluded floor-image'
# spec: scripts/objc-reference-set.sh header -- capture --tool uses a tool capture-tool built, with the identity
#       written beside it, and captures exactly what a capture that builds its own tool does.
[ -x "$T/capture" ] && [ -f "$T/capture.identity" ] || fail 'capture-tool wrote no tool and identity'
rc=0; sh "$REFSET" capture --recipe "$T/abort.recipe" --diagnostic --tool "$T/capture" --output "$T/diagt" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] && cmp -s "$T/diag/floor-runtime.tsv" "$T/diagt/floor-runtime.tsv" && cmp -s "$T/diag/cluster-witnesses.json" "$T/diagt/cluster-witnesses.json" ||
  fail "a capture with --tool differs from one without ($rc)"
[ "$(ls "$T/diagt")" = "$(printf 'cluster-witnesses.json\nfloor-runtime.tsv')" ] || fail 'a --tool capture kept more than its two files'
cp "$T/capture" "$T/noexec"; cp "$T/capture.identity" "$T/noexec.identity"; chmod a-x "$T/noexec"
cp "$T/capture" "$T/noid"
cp "$T/capture" "$T/badsrc"; sed 's/^tool-source-sha256 .*/tool-source-sha256 0000000000000000000000000000000000000000000000000000000000000000/' "$T/capture.identity" >"$T/badsrc.identity"
cp "$T/capture" "$T/short"; grep -v '^tool-compiler ' "$T/capture.identity" >"$T/short.identity"
for t in "nosuch:the capture tool $T/nosuch is missing or not executable" "noexec:the capture tool $T/noexec is missing or not executable" \
  "noid:the capture tool $T/noid has no $T/noid.identity" "badsrc:the capture tool $T/badsrc was built from another tool source" \
  "short:$T/short.identity does not name exactly"; do
  rc=0; sh "$REFSET" capture --recipe "$T/abort.recipe" --diagnostic --tool "$T/${t%%:*}" --output "$T/diagx" >"$T/out" 2>"$T/err" || rc=$?
  [ "$rc" = 4 ] && [ ! -e "$T/diagx" ] && grep -F "${t#*:}" "$T/err" >/dev/null || fail "capture --tool ${t%%:*} was not refused ($rc)"
done
awk -F '\t' -v tool="$(shasum -a 256 "$ROOT/tools/objc-runtime-inventory.m" | cut -c1-64)" '
  $1 == "identity" && $2 == "tool-source-sha256" && $5 == tool {a = 1}
  $1 == "identity" && $2 == "tool-compiler" && $5 != "-" && $5 != "" {b = 1}
  $1 == "identity" && $2 == "host-sdk-sha256" && length($5) == 64 && $5 !~ /[^0-9a-f]/ {c = 1}
  $1 == "check" && $2 == "mode" && $5 == "diagnostic" {d = 1}
  $1 == "image" && $4 == "/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" && $6 == "required" {e = 1}
  $1 == "check" && $2 == "absent" && $4 == "openURLs:withApplicationAtURL:options:configuration:error:" && $7 == "-NSWorkspace" {f = 1}
  $1 == "image" && $4 == "/System/Library/Frameworks/CFNetwork.framework/Versions/A/CFNetwork" && $6 == "required" {g = 1}
  END {exit !(a && b && c && d && e && f && g)}' "$T/diag/floor-runtime.tsv" ||
  fail 'the wrapper capture lacks its identities, closure or absent target'
if [ "$(sw_vers -productVersion)" = 10.9.5 ]; then
  awk -F '\t' '$1 == "method" && $2 == "__NSCFURLSessionConfiguration" && $3 == "+" && $4 == "defaultSessionConfiguration" && $6 == "CFNetwork" && $7 == "active"' \
    "$T/diag/floor-runtime.tsv" | grep . >/dev/null || fail 'the wrapper capture lacks the CFNetwork methods NSURLSessionConfiguration dispatches to'
  # platform: with CFNetwork required, its three in-memory stores move under Foundation's public classes too.
  [ "$(awk -F '\t' '$1 == "check" && $2 == "initialize" {print $4}' "$T/diag/floor-runtime.tsv" | tr '\n' ' ')" = "NSURLSession NSURLSessionConfiguration NSURLSessionDataTask NSURLSessionDownloadTask NSURLSessionTask NSURLSessionUploadTask __NSCFMemoryHTTPCookieStorage __NSCFMemoryURLCache __NSCFMemoryURLCredentialStorage " ] ||
    fail 'the wrapper capture does not record the nine classes +initialize changes on 10.9.5'
fi

# spec: scripts/objc-reference-set.sh header -- the builder. A capture shaped as production would be,
#       from the floor identity and the current tool source: build can only check content; provenance
#       is the review of a real capture (tools/objc-runtime-inventory.m).
synthetic() {  # $1 dir
  mkdir "$1"
  {
    printf 'identity\tos\t-\t-\t10.9.5\t-\t-\nidentity\tbuild\t-\t-\t13F1911\t-\t-\nidentity\tarch\t-\t-\tx86_64\t-\t-\n'
    printf 'identity\ttool-source-sha256\t-\t-\t%s\t-\t-\n' "$(shasum -a 256 "$ROOT/tools/objc-runtime-inventory.m" | cut -c1-64)"
    printf 'identity\ttool-compiler\t-\t-\tfixture\t-\t-\nidentity\thost-sdk-sha256\t-\t-\tfixture\t-\t-\n'
    for c in dyld-environment:none nonsystem-images:none fixture-images:none recaulk:absent signatures:required mode:production; do
      printf 'check\t%s\t-\t-\t%s\t-\t-\n' "${c%%:*}" "${c#*:}"
    done
    for s in description isKindOfClass: respondsToSelector:; do
      printf 'behavior\tNSProxy\t-\t%s\treturns\t-\tinstance\n' "$s"
    done
    for s in autorelease class conformsToProtocol: description hash isEqual: isKindOfClass: isMemberOfClass: performSelector: \
      release respondsToSelector: retain self; do
      printf 'check\troot-selector\t-\t%s\treviewed\t-\t-\n' "$s"
      # spec: src/objc/reference.c root_exceptions -- the reviewed non-implementing classes, exactly: the R1 amendment's accepted residual risk;
      #       retain, release and autorelease as measured on the floor, each its own strict subset
      for c in NSLeafProxy Object _NSZombie_ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder; do
        case "$s:$c" in
          retain:NSLeafProxy | retain:Object | release:NSLeafProxy | release:Object | release:__NSGenericDeallocHandler | \
            retain:__NSGenericDeallocHandler | autorelease:NSLeafProxy | autorelease:Object)
            printf 'witness\t%s\t-\t%s\t-%s\tFoundation\tFoundation\n' "$c" "$s" "$c" ;;
          *) printf 'witness\t%s\t-\t%s\t-\t-\tFoundation\n' "$c" "$s" ;;
        esac
      done
      printf 'witness\tRefRoot\t-\t%s\t-RefRoot\tFoundation\tFoundation\n' "$s"
    done
    # spec: src/objc/reference.c root_exceptions -- +class: Object resolves it, so its set is the six but Object; -class above is the six, held to them
    for c in NSLeafProxy Object _NSZombie_ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder; do
      printf 'class\t%s\t-\t-\t%s\tFoundation\t-\n' "$c" "$c"
      if [ "$c" = Object ]; then printf 'witness\tObject\t+\tclass\t+Object\tFoundation\tFoundation\n'
      else printf 'witness\t%s\t+\tclass\t-\t-\tFoundation\n' "$c"; fi
    done
    printf 'witness\tRefRoot\t+\tclass\t-RefRoot\tFoundation\tFoundation\n'
    printf 'check\tabsent\t-\t%s\tabsent\t-\t-NSWorkspace\n' "$OPEN"
    for c in NSURLSession NSURLSessionConfiguration NSURLSessionDataTask NSURLSessionDownloadTask NSURLSessionTask NSURLSessionUploadTask __NSCFMemoryHTTPCookieStorage __NSCFMemoryURLCache __NSCFMemoryURLCredentialStorage; do
      printf 'check\tinitialize\t-\t%s\tchanges\t-\t-\n' "$c"
    done
    printf 'image\tobjc-runtime-inventory\t-\t-\t-\tself\tnot-checked\n'
    n=0
    for i in /usr/lib/libobjc.A.dylib /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation \
      /System/Library/Frameworks/Foundation.framework/Versions/C/Foundation /System/Library/Frameworks/AppKit.framework/Versions/C/AppKit \
      /System/Library/Frameworks/Carbon.framework/Versions/A/Carbon /System/Library/Frameworks/CoreData.framework/Versions/A/CoreData /System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore \
      /System/Library/Frameworks/QuartzCore.framework/Versions/A/Frameworks/CoreImage.framework/Versions/A/CoreImage \
      /System/Library/Frameworks/CFNetwork.framework/Versions/A/CFNetwork; do
      n=$((n + 1))
      printf 'image\t%s\t-\t%s\t00000000-0000-0000-0000-00000000000%s\trequired\tanchor-apple\n' "$(basename "$i")" "$i" "$n"
    done
    printf 'class\tRefRoot\t-\t-\tRefRoot\tFoundation\t-\nclass\tRefOld\t-\tRefRoot\tRefRoot\tFoundation\t-\n'
    printf 'image-dep\tFoundation\t-\t/usr/lib/libobjc.A.dylib\tload\t-\t-\n'
    printf 'image-dep\tAppKit\t-\t/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation\tload\t-\t-\n'
    printf 'image-dep\tAppKit\t-\t/usr/lib/libmgabsent.dylib\tweak-absent\t-\t-\n'
    printf 'method\tRefRoot\t-\trootMethod\tv16@0:8\tFoundation\tactive\nmethod\tRefOld\t-\toldMethod\tv16@0:8\tFoundation\tactive\n'
  } | LC_ALL=C sort -u >"$1/body"
  { printf '# objc-runtime 2\n'; cat "$1/body"; } >"$1/floor-runtime.tsv"
  rm "$1/body"
  printf '{\n  "schema": 1,\n  "argument": "fixture",\n  "probes": [\n    {"id": "fixture"}\n  ]\n}\n' >"$1/cluster-witnesses.json"
}
synthetic "$T/runtime"
# spec: scripts/objc-reference-set.sh header -- build accepts an override only when it is recorded,
#       Apple-signed, reasoned, and the only Security loaded.
TAB=$(printf '\t')
OVSHA=1111111111111111111111111111111111111111111111111111111111111111
mkdir "$T/runtime-ov"; cp "$T/runtime/cluster-witnesses.json" "$T/runtime-ov/"
{ echo '# objc-runtime 2'
  { tail -n +2 "$T/runtime/floor-runtime.tsv" | sed "s/^check${TAB}dyld-environment${TAB}-${TAB}-${TAB}none/check${TAB}dyld-environment${TAB}-${TAB}-${TAB}framework-override/"
    # spec: scripts/objc-reference-set.sh header -- an override's dependents name the system path it stands in for.
    printf 'image-dep\tAppKit\t-\t/System/Library/Frameworks/Security.framework/Versions/A/Security\tload\t-\t-\n'
    printf 'image\tSecurity\t-\t-\t00000000-0000-0000-0000-0000000000AA\toverride\tanchor-apple\n'
    printf 'override\tSecurity\t-\t/System/Library/Frameworks/Security.framework/Versions/A/Security.original\t%s\tSecurity\tanchor-apple\n' "$OVSHA"
    printf 'check\toverride-reason\t-\tSecurity\tsystem Security replaced by AquaTransport; original binary used\t-\t-\n'
  } | LC_ALL=C sort -u; } >"$T/runtime-ov/floor-runtime.tsv"
build() {  # PLAIN unless a --recipe is given
  case " $* " in *" --recipe "*) ;; *) set -- --recipe "$PLAIN" "$@" ;; esac
  rc=0; sh "$REFSET" build --clang-prefix "$PREFIX" "$@" >"$T/out" 2>"$T/err" || rc=$?
}
FIXTURES="--floor-header $FX/reference-floor.h --newer-header $FX/reference-newer.h"
# shellcheck disable=SC2086  # option list
build --output "$T/ref" --runtime "$T/runtime" $FIXTURES
[ "$rc" = 0 ] || fail "fixture reference build exits $rc"
for f in manifest.json floor-sdk.tsv floor-signatures.tsv floor-functions.tsv floor-functions-builtin.tsv newer-sdk.tsv newer-signatures.tsv floor-runtime.tsv cluster-witnesses.json; do
  [ -f "$T/ref/$f" ] || fail "reference lacks $f"
done
[ "$(ls -A "$T/ref" | wc -l | tr -d ' ')" = 9 ] || fail 'reference has unexpected files'
sh "$REFSET" verify "$T/ref" >"$T/out" 2>"$T/err" || fail 'a fresh reference does not verify'
# spec: scripts/objc-reference-set.sh header -- a recipe is data: PLAIN with the fixture headers in place of its
#       own builds exactly what the --*-header options build over PLAIN, but for the recipe the manifest names.
recipe() {  # $1 output, $2 a sed expression over PLAIN's lines but its headers; the fixture headers follow
  grep -Ev '^(floor|newer)-header ' "$PLAIN" | sed -e "${2:-}" >"$1"
  printf 'floor-header %s\nnewer-header %s\n' "$FX/reference-floor.h" "$FX/reference-newer.h" >>"$1"
}
recipe "$T/fx.recipe"
build --output "$T/refr" --runtime "$T/runtime" --recipe "$T/fx.recipe"
[ "$rc" = 0 ] || fail "a build from a fixture recipe exits $rc"
for f in "$T/ref/"* "$T/refr/"*; do
  [ "$(basename "$f")" = manifest.json ] && continue
  cmp -s "$T/ref/$(basename "$f")" "$T/refr/$(basename "$f")" || fail "the recipe build's $(basename "$f") differs from the --*-header build's"
done
grep -v '^  "recipe": ' "$T/ref/manifest.json" >"$T/m1"; grep -v '^  "recipe": ' "$T/refr/manifest.json" >"$T/m2"
cmp -s "$T/m1" "$T/m2" || fail "the recipe build's manifest differs from the --*-header build's beyond its recipe"
# spec: scripts/objc-reference-set.sh header -- the manifest names the recipe it was built from, by name and SHA-256.
grep -Fx "  \"recipe\": {\"name\": \"mavericks-10.9\", \"sha256\": \"$(shasum -a 256 "$T/fx.recipe" | cut -c1-64)\"}," "$T/refr/manifest.json" >/dev/null ||
  fail 'the fixture build does not name its recipe'
grep -Fx "  \"recipe\": {\"name\": \"mavericks-10.9\", \"sha256\": \"$(shasum -a 256 "$PLAIN" | cut -c1-64)\"}," "$T/ref/manifest.json" >/dev/null ||
  fail 'the --*-header build does not name the recipe it ran under'
sh "$REFSET" verify --recipe "$T/fx.recipe" "$T/refr" >"$T/out" 2>"$T/err" || fail 'verify --recipe refused a good recipe'
# spec: scripts/objc-reference-set.sh header -- verify --recipe refuses a map built from another recipe.
rc=0; sh "$REFSET" verify --recipe "$PLAIN" "$T/refr" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F "was built from recipe mavericks-10.9 $(shasum -a 256 "$T/fx.recipe" | cut -c1-64), not $PLAIN ($(shasum -a 256 "$PLAIN" | cut -c1-64))" "$T/err" >/dev/null ||
  fail "verify --recipe accepted a map built from another recipe ($rc)"
# spec: scripts/objc-reference-set.sh header -- reached_headers: every SDK header each side's parse entered,
#       SDK-relative and sorted. Availability.h includes only AvailabilityInternal.h in 10.9, and
#       AvailabilityVersions.h too in 11.3; fixtures outside the SDK and compiler headers are not listed.
recipe "$T/reach.recipe"
printf 'floor-header usr/include/Availability.h\nnewer-header usr/include/Availability.h\n' >>"$T/reach.recipe"
build --output "$T/reach" --recipe "$T/reach.recipe"
[ "$rc" = 0 ] || fail "a build reaching SDK headers exits $rc"
reached() {  # $1 manifest $2 side: its reached_headers, one per line
  awk -v side="$2" '$0 == "  \"" side "_sdk\": {" {b = 1} b && (/^    \]/ || $0 == "  },") {exit} b && r {gsub(/[ ",]/, ""); print} b && $0 == "    \"reached_headers\": [" {r = 1}' "$1"
}
[ "$(reached "$T/reach/manifest.json" floor)" = "$(printf 'usr/include/Availability.h\nusr/include/AvailabilityInternal.h')" ] ||
  fail "the floor side's reached headers are $(reached "$T/reach/manifest.json" floor | tr '\n' ' ')"
[ "$(reached "$T/reach/manifest.json" newer)" = "$(printf 'usr/include/Availability.h\nusr/include/AvailabilityInternal.h\nusr/include/AvailabilityVersions.h')" ] ||
  fail "the newer side's reached headers are $(reached "$T/reach/manifest.json" newer | tr '\n' ' ')"
grep -Fx '    "reached_headers": [],' "$T/ref/manifest.json" >/dev/null || fail 'a fixture-only build reaches SDK headers'
# spec: scripts/objc-reference-set.sh header -- coverage: per framework or usr/include directory, the SDK
#       tree's headers, how many the side's parse reached and the first it did not.
mkdir -p "$T/sdks/MacOSX10.9.sdk/System/Library/Frameworks/Full.framework/Versions/A/Headers" \
  "$T/sdks/MacOSX10.9.sdk/System/Library/Frameworks/Half.framework/Versions/A/Headers"
for h in Full/a Full/b Half/c Half/d; do : >"$T/sdks/MacOSX10.9.sdk/System/Library/Frameworks/${h%/*}.framework/Versions/A/Headers/${h#*/}.h"; done
ln -s Versions/A/Headers "$T/sdks/MacOSX10.9.sdk/System/Library/Frameworks/Full.framework/Headers"
cp -R "$T/reach" "$T/cov"
awk 'f && /^    \]/ {f = 0; s = 1} f {next} {print}
  !s && $0 == "    \"reached_headers\": [" {f = 1
    print "      \"System/Library/Frameworks/Full.framework/Versions/A/Headers/a.h\","
    print "      \"System/Library/Frameworks/Full.framework/Versions/A/Headers/b.h\","
    print "      \"System/Library/Frameworks/Half.framework/Versions/A/Headers/c.h\""}' "$T/reach/manifest.json" >"$T/cov/manifest.json"
[ "$(reached "$T/cov/manifest.json" floor | wc -l | tr -d ' ')" = 3 ] || fail 'the coverage fixture manifest was not rewritten'
rc=0; sh "$REFSET" coverage "$T/cov" "$T/sdks" floor >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] || fail "coverage exits $rc"
printf 'System/Library/Frameworks/Full.framework\t2\t2\t-\nSystem/Library/Frameworks/Half.framework\t2\t1\tSystem/Library/Frameworks/Half.framework/Versions/A/Headers/d.h\n' >"$T/want"
cmp -s "$T/out" "$T/want" || fail "coverage printed: $(cat "$T/out")"
rc=0; sh "$REFSET" coverage "$T/ref" "$T/sdks" floor >"$T/out" 2>"$T/err" || rc=$?
printf 'System/Library/Frameworks/Full.framework\t2\t0\tSystem/Library/Frameworks/Full.framework/Versions/A/Headers/a.h\nSystem/Library/Frameworks/Half.framework\t2\t0\tSystem/Library/Frameworks/Half.framework/Versions/A/Headers/c.h\n' >"$T/want"
[ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" || fail "coverage of a side that reached nothing exits $rc and printed: $(cat "$T/out")"
rc=0; sh "$REFSET" coverage "$T/reach" "$T/sdks" floor >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F 'usr/include/Availability.h is not in' "$T/err" >/dev/null || fail "coverage over the wrong SDK tree exits $rc"
# spec: scripts/objc-reference-set.sh header -- units mode: without a header list, each unit units lists parses on
#       its own, in units order, and the sides' facts are the units' merged; coverage.tsv attributes every SDK
#       header a parse reached to the unit holding it and lists each exclusion with its reason.
FS="$T/fx-sdk"; FF="$FS/System/Library/Frameworks"
for f in Shared A B Bad Ex; do mkdir -p "$FF/$f.framework/Headers"; done
mkdir -p "$FF/NoHdr.framework/Resources" "$FS/usr/include" "$FS/System/Library/Loose" "$FS/Library" "$T/outside"
printf 'void FxCall(int value);\nvoid FxDup(int value);\n' >"$FS/usr/include/fxlib.h"
fxdup() { printf 'void FxDup(int value);\n%s' "${1:-}" >"$FS/usr/include/fxdup.h"; }
fxdup
printf 'typedef int FxLoose;\n' >"$FS/System/Library/Loose/loose.h"
printf '%s\n' '__attribute__((objc_root_class))' '@interface SharedThing' '#ifdef FX_ALT' '- (long)m;' '#else' '- (int)m;' '#endif' \
  '#ifdef FX_SIG' '#define FX_MADE instancetype' '#else' '#define FX_MADE id' '#endif' '- (FX_MADE)make;' '- (void)twice;' \
  '- (void)twice __attribute__((availability(macos,introduced=10.8)));' '@end' >"$FF/Shared.framework/Headers/Shared.h"
printf 'typedef int FxExtra;\n' >"$FF/A.framework/Headers/extra.h"
: >"$FF/A.framework/Headers/A.modulemap"; : >"$FS/usr/include/fxcpp"
printf '#import <Shared/Shared.h>\n#include <fxlib.h>\n@interface AThing : SharedThing\n@end\n#if __arm64__\n@interface ArmOnly : SharedThing\n@end\n#endif\n' >"$FF/A.framework/Headers/A.h"
fxb() { printf '%s#import <Shared/Shared.h>\n#include <fxdup.h>\n%s@interface BThing : SharedThing\n@end\n' "${1:-}" "${2:-}" >"$FF/B.framework/Headers/B.h"; }
fxb
: >"$FF/Bad.framework/Headers/Bad.h"
printf '#error fixture header is broken\n' >"$FF/Bad.framework/Headers/broken.h"
printf '#error an excluded unit is never parsed\n' >"$FF/Ex.framework/Headers/Ex.h"
printf 'typedef int FxEscape;\n' >"$T/outside/escape.h"
ln -s "$T/outside/escape.h" "$FS/Library/escape.h"
grep -Ev '^(floor|newer)-header ' "$PLAIN" >"$T/units-base.recipe"
for s in floor newer; do
  printf 'usr-include-unit %s usr/include/fxlib.h usr/lib/libfx.dylib\nusr-include-unit %s usr/include/fxdup.h usr/lib/libfx.dylib\n' "$s" "$s"
  printf 'unit-exclusion %s System/Library/Frameworks/Ex.framework a fixture unit left out\n' "$s"
done >>"$T/units-base.recipe"
printf 'newer-parse-target arm64-apple-macos11.0\n' >>"$T/units-base.recipe"
cp "$T/units-base.recipe" "$T/no-scope.recipe"
for s in floor newer; do printf 'out-of-scope %s System/Library/Loose loose fixture headers\n' "$s"; done >>"$T/units-base.recipe"
EXCL='a fixture that cannot parse'
ubuild() {  # $1 output, then recipe lines
  uout=$1; shift
  { cat "$T/units-base.recipe"; for l in "$@"; do printf '%s\n' "$l"; done; } >"$T/units-build.recipe"
  build --output "$uout" --recipe "$T/units-build.recipe" --floor-sdk "$FS" --newer-sdk "${NEWER_FS:-$FS}"
}
xbuild() { xout=$1; shift; ubuild "$xout" "header-exclusion floor System/Library/Frameworks/Bad.framework/Headers/broken.h $EXCL" \
  "header-exclusion newer ${NEWER_BAD:-System/Library/Frameworks/Bad.framework}/Headers/broken.h $EXCL" "$@"; }
FW=System/Library/Frameworks
# spec: scripts/objc-reference-set.sh header -- units names each framework with no headers on stderr, and build passes it on.
noted() { grep -Fx "objc-reference-set: no headers: $FW/NoHdr.framework" "$T/err" >/dev/null || fail "the $1 build does not name the framework with no headers"; }
ubuild "$T/u1"
[ "$rc" = 4 ] && [ ! -e "$T/u1" ] || fail "a unit whose header errors built ($rc)"
grep -F "the floor unit $FW/Bad.framework does not parse: error-level parser diagnostic in $FW/Bad.framework/Headers/broken.h: fixture header is broken" "$T/err" >/dev/null ||
  fail 'the parse failure does not name its unit, header and diagnostic'
noted failed
build --output "$T/u1" --recipe "$T/no-scope.recipe" --floor-sdk "$FS" --newer-sdk "$FS"
[ "$rc" = 4 ] && [ ! -e "$T/u1" ] && grep -F 'header System/Library/Loose/loose.h is in no unit and under no out-of-scope prefix' "$T/err" >/dev/null ||
  fail "a build over a header no unit or prefix covers exits $rc"
xbuild "$T/u1"
[ "$rc" = 0 ] || fail "a units-mode build exits $rc"
noted successful
# spec: scripts/objc-reference-set.sh header -- build --runtime over a units-mode floor: every parsed floor unit's image
#       (a framework's Versions/Current binary resolved on this host, a dylib's path) is a required image or has a
#       floor-image-exclusion, a binary this host lacks is refused by unit, and so is a floor-image no parsed unit holds.
{ cat "$T/units-base.recipe"; for s in floor newer; do printf 'header-exclusion %s %s/Bad.framework/Headers/broken.h %s\n' "$s" "$FW" "$EXCL"; done; } >"$T/units-rt.recipe"
build --output "$T/u6" --recipe "$T/units-rt.recipe" --floor-sdk "$FS" --newer-sdk "$FS" --runtime "$T/runtime"
[ "$rc" = 4 ] && [ ! -e "$T/u6" ] || fail "a units-mode build whose units have no images exits $rc"
for u in A B Bad Shared; do
  grep -Fx "objc-reference-set: the floor unit $FW/$u.framework has no binary on this host: /$FW/$u.framework/Versions/Current/$u" "$T/err" >/dev/null ||
    fail "the floor unit $u without a binary is not named"
done
grep -Fx 'objc-reference-set: the floor unit usr/lib/libfx.dylib has no binary on this host: /usr/lib/libfx.dylib' "$T/err" >/dev/null ||
  fail 'the dylib unit without a binary is not named'
grep -Fx 'objc-reference-set: the floor-image /usr/lib/libobjc.A.dylib belongs to no parsed floor unit' "$T/err" >/dev/null ||
  fail 'a floor-image outside every unit is not named'
! grep -F "$FW/Ex.framework" "$T/err" >/dev/null || fail 'an excluded unit was held to an image'
# platform: the units' images are the floor host's own binaries, resolved there.
if [ "$(sw_vers -productVersion)" = 10.9.5 ]; then
  RS="$T/rs-sdk"
  for f in CoreFoundation Foundation AppKit Carbon CoreData QuartzCore QuartzCore.framework/Frameworks/CoreImage CFNetwork Cocoa MavergreenHeadersOnly Security; do
    n=${f##*/}; mkdir -p "$RS/$FW/$f.framework/Headers"; printf 'typedef int Rs%s;\n' "$n" >"$RS/$FW/$f.framework/Headers/$n.h"
  done
  mkdir -p "$RS/usr/include"; printf 'typedef int RsObjc;\n' >"$RS/usr/include/rsobjc.h"
  HO=/$FW/MavergreenHeadersOnly.framework/Versions/Current/MavergreenHeadersOnly
  rsbuild() {  # $1 output, then recipe lines
    rsout=$1; shift
    { grep -Ev '^(floor|newer)-header ' "$PLAIN"
      printf 'usr-include-unit %s usr/include/rsobjc.h usr/lib/libobjc.A.dylib\n' floor newer
      printf 'floor-image %s\nfloor-image-exclusion %s headers only, no binary\n' "$HO" "$HO"
      for l in "$@"; do printf '%s\n' "$l"; done; } >"$T/rs.recipe"
    build --output "$rsout" --recipe "$T/rs.recipe" --floor-sdk "$RS" --newer-sdk "$RS" --runtime "${RSRUNTIME:-$T/runtime-ov}"
  }
  OVLINE=$(grep '^floor-framework-override ' "$OVRECIPE")
  # spec: scripts/objc-reference-set.sh header -- a recorded framework override stands in for the image of the unit it overrides.
  rsbuild "$T/rs1" "unit-exclusion floor $FW/Cocoa.framework a fixture unit with no floor-image" "$OVLINE"
  [ "$rc" = 0 ] || fail "a units-mode build whose units each have an image exits $rc"
  grep -Fx "      {\"path\": \"$HO\", \"reason\": \"headers only, no binary\"}" "$T/rs1/manifest.json" >/dev/null ||
    fail 'the units-mode manifest does not record its image exclusion'
  RSRUNTIME="$T/runtime"; rsbuild "$T/rs4" "unit-exclusion floor $FW/Cocoa.framework x"; RSRUNTIME=
  [ "$rc" = 4 ] && [ ! -e "$T/rs4" ] &&
    grep -Fx "objc-reference-set: the floor unit $FW/Security.framework has no required image or floor-image-exclusion: /$FW/Security.framework/Versions/A/Security" "$T/err" >/dev/null ||
    fail "a Security unit without an override or image was not refused by name ($rc)"
  rsbuild "$T/rs2" "$OVLINE"
  [ "$rc" = 4 ] && [ ! -e "$T/rs2" ] &&
    grep -Fx "objc-reference-set: the floor unit $FW/Cocoa.framework has no required image or floor-image-exclusion: /$FW/Cocoa.framework/Versions/A/Cocoa" "$T/err" >/dev/null ||
    fail "a parsed floor unit without an image was not refused by name ($rc)"
  rsbuild "$T/rs3" "unit-exclusion floor $FW/Cocoa.framework x" "unit-exclusion floor $FW/CFNetwork.framework x" "$OVLINE"
  [ "$rc" = 4 ] && [ ! -e "$T/rs3" ] &&
    grep -Fx "objc-reference-set: the floor-image /$FW/CFNetwork.framework/Versions/A/CFNetwork belongs to no parsed floor unit" "$T/err" >/dev/null ||
    fail "a required image of no parsed unit was not refused by name ($rc)"
fi
sh "$REFSET" verify "$T/u1" >"$T/out" 2>"$T/err" || fail 'a units-mode build does not verify'
# spec: scripts/objc-reference-set.sh header -- coverage.tsv: SIDE, UNIT, HEADER, STATUS, REASON for every header a
#       parse reached, every header-exclusion and every unit-exclusion, sorted under its schema line.
for s in floor newer; do
  printf '%s\n' "$FW/A.framework	$FW/A.framework/Headers/A.h	reached	-" "$FW/A.framework	$FW/A.framework/Headers/extra.h	reached	-" \
    "$FW/B.framework	$FW/B.framework/Headers/B.h	reached	-" "$FW/Bad.framework	$FW/Bad.framework/Headers/Bad.h	reached	-" \
    "$FW/Bad.framework	$FW/Bad.framework/Headers/broken.h	excluded	$EXCL" "$FW/Ex.framework	-	unit-excluded	a fixture unit left out" \
    "$FW/Shared.framework	$FW/Shared.framework/Headers/Shared.h	reached	-" \
    "usr/lib/libfx.dylib	usr/include/fxdup.h	reached	-" "usr/lib/libfx.dylib	usr/include/fxlib.h	reached	-" \
    "-	System/Library/Loose	out-of-scope	loose fixture headers" | sed "s/^/$s	/"
done | LC_ALL=C sort >"$T/want.body"
{ printf '# objc-coverage 1\n'; cat "$T/want.body"; } >"$T/want"
cmp -s "$T/u1/coverage.tsv" "$T/want" || fail "the coverage is: $(diff "$T/want" "$T/u1/coverage.tsv" | tr '\t' '|' | head -6)"
# spec: scripts/objc-reference-set.sh header -- a units-mode side's manifest counts its units, reached and excluded
#       headers and non-.h headers in place of reached_headers; the covered set is counted across sides.
! grep -F reached_headers "$T/u1/manifest.json" >/dev/null || fail 'a units-mode manifest lists reached_headers'
! grep -F '"headers": ' "$T/u1/manifest.json" >/dev/null || fail 'a units-mode manifest lists its headers'
for kv in units:6 headers_reached:7 headers_excluded:1 out_of_scope_headers:1 non_h_headers:2; do
  [ "$(grep -cFx "    \"${kv%%:*}\": ${kv#*:}," "$T/u1/manifest.json")" = 2 ] || fail "the sides do not both record ${kv%%:*} ${kv#*:}"
done
for kv in covered_units:5 floor_only_units:0 newer_only_units:0 both_units:5; do
  grep -Fx "  \"${kv%%:*}\": ${kv#*:}," "$T/u1/manifest.json" >/dev/null || fail "the manifest does not record ${kv%%:*} ${kv#*:}"
done
grep -F '{"name": "coverage.tsv", ' "$T/u1/manifest.json" >/dev/null || fail 'the manifest does not list coverage.tsv'
for s in floor newer; do
  [ "$(grep -c "$(printf '^method\tShared\tSharedThing\t-\tm\t')" "$T/u1/$s-sdk.tsv")" = 1 ] ||
    fail "the shared header's method is not in the $s facts once: $(grep -c SharedThing "$T/u1/$s-sdk.tsv")"
  [ "$(grep -c "$(printf '^method\tSharedThing\t-\tm\t')" "$T/u1/$s-signatures.tsv")" = 1 ] || fail "the shared header's signature is not in the $s signatures once"
  # spec: scripts/objc-reference-set.sh header -- rows sharing a KEY compare as a group: one selector declared twice
  #       in one interface (AppKit's NSFormCell) is two rows every unit agrees on, never a conflict.
  [ "$(grep -c "$(printf '^method\tShared\tSharedThing\t-\ttwice\t')" "$T/u1/$s-sdk.tsv")" = 2 ] || fail "the twice-declared method is not two $s facts rows"
  [ "$(grep -c "$(printf '^method\tSharedThing\t-\ttwice\t')" "$T/u1/$s-signatures.tsv")" = 2 ] || fail "the twice-declared method is not two $s signature rows"
done
[ "$(grep -c '^FxCall	' "$T/u1/floor-functions.tsv")" = 1 ] || fail 'the usr/include function is not catalogued once'
# spec: scripts/objc-reference-set.sh header -- a function two units reach through different redeclaring headers merges
#       to the least source: A reaches FxDup in fxlib.h, B in fxdup.h.
grep -Fx "$(printf 'FxDup\t1\t0\t0\tusr/include/fxdup.h:1')" "$T/u1/floor-functions.tsv" >/dev/null ||
  fail "the redeclared function is $(grep '^FxDup' "$T/u1/floor-functions.tsv" | tr '\t' '|')"
# spec: scripts/objc-reference-set.sh header -- each side's parse target is its recipe key, x86_64-apple-macos10.9
#       when absent, recorded as its parsed_target.
grep -F "$(printf 'class\tA\tArmOnly\t')" "$T/u1/newer-sdk.tsv" >/dev/null || fail 'the arm64 parse of the newer side lost an __arm64__ declaration'
! grep -F 'ArmOnly' "$T/u1/floor-sdk.tsv" >/dev/null || fail 'the floor side was not parsed for x86_64'
[ "$(sed -n 's/^    "parsed_target": "\(.*\)",$/\1/p' "$T/u1/manifest.json" | tr '\n' ' ')" = 'x86_64-apple-macos10.9 arm64-apple-macos11.0 ' ] ||
  fail "the manifest's parsed targets are $(grep parsed_target "$T/u1/manifest.json" | tr '\n' ' ')"
# spec: scripts/objc-reference-set.sh header -- verify holds coverage.tsv to its row shape (a reached row's REASON is -)
#       and to each side's counts in the manifest.
covtamper() {  # $1 sed over coverage.tsv, $2 the floor headers_reached to record (the build's by default)
  rm -rf "$T/ut"; cp -R "$T/u1" "$T/ut"
  { head -1 "$T/u1/coverage.tsv"; tail -n +2 "$T/u1/coverage.tsv" | sed "$1" | LC_ALL=C sort; } >"$T/ut/coverage.tsv"
  cmp -s "$T/u1/coverage.tsv" "$T/ut/coverage.tsv" && fail "coverage mutation '$1' changed nothing"
  sed "s/$(shasum -a 256 "$T/u1/coverage.tsv" | cut -c1-64)/$(shasum -a 256 "$T/ut/coverage.tsv" | cut -c1-64)/" "$T/u1/manifest.json" |
    awk -v n="${2:-}" -v rows="$(($(wc -l <"$T/ut/coverage.tsv") - 1))" '
      /"name": "coverage.tsv"/ { sub(/"rows": [0-9]*/, "\"rows\": " rows) }
      n != "" && !done && /^    "headers_reached": / { print "    \"headers_reached\": " n ","; done = 1; next } { print }' >"$T/ut/manifest.json"
  rc=0; sh "$REFSET" verify "$T/ut" >"$T/out" 2>"$T/err" || rc=$?
}
covtamper "s|^\\(floor${TAB}.*/extra.h${TAB}reached${TAB}\\)-\$|\\1x|"
[ "$rc" = 4 ] && grep -F "line 4 is not a coverage row: floor${TAB}$FW/A.framework${TAB}$FW/A.framework/Headers/extra.h${TAB}reached${TAB}x" "$T/err" >/dev/null ||
  fail "a reached row with a reason verified ($rc)"
covtamper "s|^\\(floor${TAB}.*/extra.h${TAB}\\)reached${TAB}-\$|\\1excluded${TAB}moved|"
[ "$rc" = 4 ] && grep -F 'coverage.tsv has 6 floor reached headers, the manifest says 7' "$T/err" >/dev/null ||
  fail "a coverage.tsv disagreeing with the manifest's counts verified ($rc)"
# spec: scripts/objc-reference-set.sh header, diff -- coverage.tsv rows are keyed by side, unit and header; a file
#       only one manifest lists reads as all ADDED (or all REMOVED).
rm -rf "$T/d1" "$T/d2"; cp -R "$T/u1" "$T/d1"; cp -R "$T/u1" "$T/d2"
sed "s|^\\(floor${TAB}.*/extra.h${TAB}\\)reached${TAB}-\$|\\1excluded${TAB}moved|" "$T/u1/coverage.tsv" >"$T/d2/coverage.tsv"
printf '%s\n' "CHANGED${TAB}coverage.tsv${TAB}floor $FW/A.framework $FW/A.framework/Headers/extra.h${TAB}status reached -> excluded; reason - -> moved" \
  "coverage.tsv${TAB}+0${TAB}-0${TAB}~1" >"$T/diff.want"
sh "$REFSET" diff "$T/d1" "$T/d2" >"$T/diff.out" 2>"$T/err" || fail 'diff of two units-mode maps failed'
cmp -s "$T/diff.want" "$T/diff.out" || fail "diff of maps differing in coverage.tsv: $(tr '\t' '|' <"$T/diff.out" | head -4)"
rm "$T/d1/coverage.tsv"; grep -v '"name": "coverage.tsv"' "$T/u1/manifest.json" >"$T/d1/manifest.json"
sh "$REFSET" diff "$T/d1" "$T/u1" >"$T/diff.out" 2>"$T/err" || fail 'diff against a map with a new file failed'
[ "$(grep -c "^ADDED${TAB}coverage.tsv${TAB}" "$T/diff.out")" = 21 ] && grep -Fx "coverage.tsv${TAB}+21${TAB}-0${TAB}~0" "$T/diff.out" >/dev/null &&
  grep "^ADDED${TAB}manifest.json${TAB}files coverage.tsv${TAB}" "$T/diff.out" >/dev/null || fail "a newly listed file is not all ADDED: $(tr '\t' '|' <"$T/diff.out" | tail -3)"
# spec: scripts/objc-reference-set.sh header -- coverage over a units-mode map reads coverage.tsv; a header the SDK tree's
#       units hold that coverage.tsv lacks, or a unit it lacks, is refused by name; so is another recipe.
rc=0; sh "$REFSET" coverage --recipe "$T/units-build.recipe" "$T/u1" "$FS" floor >"$T/out" 2>"$T/err" || rc=$?
printf '%s\t%s\t%s\t%s\n' "$FW/A.framework" 2 2 - "$FW/B.framework" 1 1 - "$FW/Bad.framework" 2 1 "$FW/Bad.framework/Headers/broken.h" \
  "$FW/Ex.framework" 1 0 "$FW/Ex.framework/Headers/Ex.h" "$FW/Shared.framework" 1 1 - System/Library/Loose 1 0 System/Library/Loose/loose.h \
  usr/include 2 2 - >"$T/want"
[ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" || fail "coverage of a units-mode map exits $rc and printed: $(tr '\t' '|' <"$T/out" | tr '\n' ' ')"
: >"$FF/A.framework/Headers/late.h"; mkdir -p "$FF/Late.framework/Headers"; : >"$FF/Late.framework/Headers/Late.h"
rc=0; sh "$REFSET" coverage --recipe "$T/units-build.recipe" "$T/u1" "$FS" floor >"$T/out" 2>"$T/err" || rc=$?
rm -rf "$FF/Late.framework" "$FF/A.framework/Headers/late.h"
[ "$rc" = 4 ] && grep -F "the floor header $FW/A.framework/Headers/late.h is not in coverage.tsv" "$T/err" >/dev/null &&
  grep -F "the floor unit $FW/Late.framework is not in coverage.tsv" "$T/err" >/dev/null || fail "coverage over a grown tree exits $rc"
rc=0; sh "$REFSET" coverage --recipe "$PLAIN" "$T/u1" "$FS" floor >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F "was built from recipe mavericks-10.9 $(shasum -a 256 "$T/units-build.recipe" | cut -c1-64), not $PLAIN" "$T/err" >/dev/null ||
  fail "coverage under another recipe exits $rc"
# spec: scripts/objc-reference-set.sh header -- verify refuses a units-mode map without its coverage.tsv.
rc=0; sh "$REFSET" verify "$T/d1" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F 'does not list coverage.tsv for its units-mode sides: floor newer' "$T/err" >/dev/null || fail "a units-mode map without coverage.tsv verified ($rc)"
# spec: scripts/objc-reference-set.sh header -- coverage holds every row to a fresh units run: a header no unit or prefix
#       covers, a unit-excluded row units does not give, and a header under another unit are refused by name.
mkdir -p "$FS/System/Library/Stray"; : >"$FS/System/Library/Stray/s.h"
rc=0; sh "$REFSET" coverage --recipe "$T/units-build.recipe" "$T/u1" "$FS" floor >"$T/out" 2>"$T/err" || rc=$?
rm -rf "$FS/System/Library/Stray"
[ "$rc" = 4 ] && grep -F 'header System/Library/Stray/s.h is in no unit and under no out-of-scope prefix' "$T/err" >/dev/null || fail "coverage over a tree with a stray header exits $rc"
covtamper "s|^floor${TAB}$FW/B.framework${TAB}$FW/B.framework/Headers/B.h${TAB}reached${TAB}-\$|floor${TAB}$FW/B.framework${TAB}-${TAB}unit-excluded${TAB}not really|" 6
[ "$rc" = 0 ] || fail "the fake unit-excluded row does not verify ($rc)"
rc=0; sh "$REFSET" coverage --recipe "$T/units-build.recipe" "$T/ut" "$FS" floor >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F "the floor row $FW/B.framework - unit-excluded is not what units and the recipe give" "$T/err" >/dev/null &&
  grep -F "the floor header $FW/B.framework/Headers/B.h is not in coverage.tsv" "$T/err" >/dev/null || fail "coverage accepted a unit-excluded row units does not give ($rc)"
covtamper "s|^floor${TAB}$FW/B.framework${TAB}\($FW/B.framework/Headers/B.h\)|floor${TAB}$FW/A.framework${TAB}\1|"
[ "$rc" = 0 ] || fail "the misattributed row does not verify ($rc)"
rc=0; sh "$REFSET" coverage --recipe "$T/units-build.recipe" "$T/ut" "$FS" floor >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F "the floor row $FW/A.framework $FW/B.framework/Headers/B.h reached names the wrong unit: units says $FW/B.framework" "$T/err" >/dev/null ||
  fail "coverage accepted a header under another unit ($rc)"
covtamper "\\|^floor${TAB}$FW/Ex.framework${TAB}-${TAB}unit-excluded|d"
rc=0; sh "$REFSET" coverage --recipe "$T/units-build.recipe" "$T/ut" "$FS" floor >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F "the floor row $FW/Ex.framework - unit-excluded is missing from coverage.tsv" "$T/err" >/dev/null ||
  fail "coverage accepted a coverage.tsv without its unit-excluded row ($rc)"
covtamper "\$a\\
floor${TAB}$FW/A.framework${TAB}System/Library/Loose/loose.h${TAB}reached${TAB}-
" 8
rc=0; sh "$REFSET" coverage --recipe "$T/units-build.recipe" "$T/ut" "$FS" floor >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F "the floor row $FW/A.framework System/Library/Loose/loose.h reached names a header units would not have reached" "$T/err" >/dev/null ||
  fail "coverage accepted a reached row for a header no unit holds ($rc)"
# spec: scripts/objc-reference-set.sh header -- coverage is a proof: a reached header no unit holds, a held header neither
#       reached nor excluded, and an exclusion of a header a parse reaches are each refused by name.
fxb '' "#include \"$FS/System/Library/Loose/loose.h\"
"
xbuild "$T/u5"
fxb
[ "$rc" = 4 ] && [ ! -e "$T/u5" ] && grep -F 'the floor parse reached System/Library/Loose/loose.h, a header no unit holds' "$T/err" >/dev/null ||
  fail "a build reaching a header no unit holds exits $rc"
xbuild "$T/u5" "unit-headers floor $FW/A.framework $FW/A.framework/Headers/A.h"
[ "$rc" = 4 ] && [ ! -e "$T/u5" ] && grep -F "the floor header $FW/A.framework/Headers/extra.h of $FW/A.framework is neither reached nor excluded" "$T/err" >/dev/null ||
  fail "a build leaving a held header unaccounted exits $rc"
xbuild "$T/u5" 'header-exclusion floor usr/include/fxlib.h r'
[ "$rc" = 4 ] && [ ! -e "$T/u5" ] && grep -F 'the floor header-exclusion usr/include/fxlib.h does nothing: a parse reaches it' "$T/err" >/dev/null ||
  fail "a build excluding a reached header exits $rc"
mkdir -p "$T/cdir"
build --output "$T/u5" --recipe "$T/units-build.recipe" --floor-sdk "$FS" --newer-sdk "$FS" --coverage-dir "$T/cdir"
[ "$rc" = 2 ] && [ ! -e "$T/u5" ] || fail "build accepted --coverage-dir ($rc)"
# spec: scripts/objc-reference-set.sh header -- the covered set counts a framework by its bundle name across sides, so one
#       that moved counts once, and a dylib by its path.
NFS="$T/fx-newer"; cp -R "$FS" "$NFS"
rm -rf "$NFS/$FW/B.framework"; mkdir "$NFS/$FW/A.framework/Frameworks"; mv "$NFS/$FW/Bad.framework" "$NFS/$FW/A.framework/Frameworks/"
mkdir -p "$NFS/$FW/New.framework/Headers"; printf 'typedef int FxNew;\n' >"$NFS/$FW/New.framework/Headers/New.h"
NEWER_FS=$NFS; NEWER_BAD=$FW/A.framework/Frameworks/Bad.framework
xbuild "$T/u6"
unset NEWER_FS NEWER_BAD
[ "$rc" = 0 ] || fail "a build over two different SDK trees exits $rc"
for kv in covered_units:6 floor_only_units:1 newer_only_units:1 both_units:4; do
  grep -Fx "  \"${kv%%:*}\": ${kv#*:}," "$T/u6/manifest.json" >/dev/null || fail "the two-tree manifest does not record ${kv%%:*} ${kv#*:}"
done
grep -Fx "newer${TAB}$FW/A.framework/Frameworks/Bad.framework${TAB}$FW/A.framework/Frameworks/Bad.framework/Headers/Bad.h${TAB}reached${TAB}-" "$T/u6/coverage.tsv" >/dev/null ||
  fail 'the moved framework is not under its newer path in coverage.tsv'
# spec: scripts/objc-reference-set.sh header -- unit-include adds an SDK directory to one unit's translation unit only;
#       unit-context imports another unit's headers first, in recipe order, and coverage.tsv keeps them their owner's.
CX="$T/cx-sdk"
mkdir -p "$CX/usr/include/libfx2/fx2" "$CX/$FW/Ctx.framework/Headers" "$CX/$FW/Ctx2.framework/Headers" "$CX/$FW/Uses.framework/Headers"
printf 'typedef int Fx2Core;\n' >"$CX/usr/include/libfx2/fx2/core.h"
printf '#include <fx2/core.h>\nFx2Core Fx2Api(void);\n' >"$CX/usr/include/libfx2/fx2/api.h"
printf 'typedef int CtxBase;\n' >"$CX/$FW/Ctx.framework/Headers/Ctx.h"
printf 'typedef CtxBase CtxMore;\n' >"$CX/$FW/Ctx2.framework/Headers/Ctx2.h"
printf 'CtxMore UsesThing(CtxBase value);\n' >"$CX/$FW/Uses.framework/Headers/Uses.h"
CXLINES="unit-include SIDE usr/lib/libfx2.dylib usr/include/libfx2
unit-context SIDE $FW/Ctx2.framework $FW/Ctx.framework/Headers/Ctx.h
unit-context SIDE $FW/Uses.framework $FW/Ctx.framework/Headers/Ctx.h
unit-context SIDE $FW/Uses.framework $FW/Ctx2.framework/Headers/Ctx2.h"
cxbuild() {  # $1 output, $2 the recipe lines in place of CXLINES (SIDE becoming each side)
  { grep -Ev '^(floor|newer)-header ' "$PLAIN"; printf 'newer-parse-target arm64-apple-macos11.0\n'
    for s in floor newer; do
      printf 'usr-include-unit %s usr/include/libfx2 usr/lib/libfx2.dylib\n' "$s"
      [ ! -f "$CX/usr/include/fx3.h" ] || printf 'usr-include-unit %s usr/include/fx3.h usr/lib/libfx3.dylib\n' "$s"
      printf '%s\n' "$2" | sed "s/^\\([a-z-]*\\) SIDE /\\1 $s /" | grep .
    done; } >"$T/cx.recipe"
  build --output "$1" --recipe "$T/cx.recipe" --floor-sdk "$CX" --newer-sdk "$CX"
}
cxbuild "$T/cx1" "$CXLINES"
[ "$rc" = 0 ] || fail "a build with include dirs and context headers exits $rc"
for s in floor newer; do
  grep -Fx "$s${TAB}$FW/Ctx.framework${TAB}$FW/Ctx.framework/Headers/Ctx.h${TAB}reached${TAB}-" "$T/cx1/coverage.tsv" >/dev/null &&
    grep -Fx "$s${TAB}$FW/Ctx2.framework${TAB}$FW/Ctx2.framework/Headers/Ctx2.h${TAB}reached${TAB}-" "$T/cx1/coverage.tsv" >/dev/null &&
    grep -Fx "$s${TAB}usr/lib/libfx2.dylib${TAB}usr/include/libfx2/fx2/core.h${TAB}reached${TAB}-" "$T/cx1/coverage.tsv" >/dev/null ||
    fail "the $s context headers are not their owners' in coverage.tsv: $(tr '\t' '|' <"$T/cx1/coverage.tsv" | tr '\n' ' ')"
done
[ "$(grep -c "${TAB}$FW/Uses.framework${TAB}" "$T/cx1/coverage.tsv")" = 2 ] || fail 'the unit with context headers owns more than its own header'
grep '^UsesThing	' "$T/cx1/floor-functions.tsv" >/dev/null && grep '^Fx2Api	' "$T/cx1/floor-functions.tsv" >/dev/null ||
  fail 'the units needing an include dir or context headers declared nothing'
cxbuild "$T/cx2" "$(printf '%s\n' "$CXLINES" | grep -v '^unit-include ')"
[ "$rc" = 4 ] && [ ! -e "$T/cx2" ] &&
  grep -F "the floor unit usr/lib/libfx2.dylib does not parse: error-level parser diagnostic in usr/include/libfx2/fx2/api.h: 'fx2/core.h' file not found" "$T/err" >/dev/null ||
  fail "a unit needing an include dir built without one ($rc)"
cxbuild "$T/cx2" "$(printf '%s\n' "$CXLINES" | grep -v "^unit-context SIDE $FW/Uses")"
[ "$rc" = 4 ] && [ ! -e "$T/cx2" ] &&
  grep -F "the floor unit $FW/Uses.framework does not parse: error-level parser diagnostic in $FW/Uses.framework/Headers/Uses.h: unknown type name 'CtxMore'" "$T/err" >/dev/null ||
  fail "a unit needing context headers built without them ($rc)"
cxbuild "$T/cx2" "$(printf '%s\n' "$CXLINES" | awk 'NR == 3 {h = $0; next} {print} END {print h}')"
[ "$rc" = 4 ] && [ ! -e "$T/cx2" ] &&
  grep -F "the floor unit $FW/Uses.framework does not parse: error-level parser diagnostic in $FW/Ctx2.framework/Headers/Ctx2.h: unknown type name 'CtxBase'" "$T/err" >/dev/null ||
  fail "context headers were not imported in recipe order ($rc)"
printf '#include <fx2/core.h>\nFx2Core Fx3Api(void);\n' >"$CX/usr/include/fx3.h"
cxbuild "$T/cx2" "$CXLINES"
rm "$CX/usr/include/fx3.h"
[ "$rc" = 4 ] && [ ! -e "$T/cx2" ] &&
  grep -F "the floor unit usr/lib/libfx3.dylib does not parse: error-level parser diagnostic in usr/include/fx3.h: 'fx2/core.h' file not found" "$T/err" >/dev/null ||
  fail "one unit's include dir reached another unit ($rc)"
# spec: scripts/objc-reference-set.sh header -- one identity declared differently by two units is refused in every
#       merged file, naming the file, its key and both units, never kept from either.
conflict() {  # $1 output, $2 the file and key the refusal names
  xbuild "$1"
  [ "$rc" = 4 ] && [ ! -e "$1" ] || fail "units declaring $2 differently built ($rc)"
  grep -F "the floor units $FW/A.framework and $FW/B.framework declare $2 differently" "$T/err" >/dev/null ||
    fail "the conflict on $2 does not name its file, key and both units"
}
fxb '#define FX_ALT 1
'
conflict "$T/u2" 'floor-sdk.tsv key method Shared SharedThing - m interface'
fxb '#define FX_SIG 1
'
conflict "$T/u2" 'floor-signatures.tsv key method SharedThing - make interface'
! grep -F 'floor-sdk.tsv key' "$T/err" >/dev/null || fail 'id and instancetype differ in the facts, not only in the signatures'
fxb
fxdup 'void FxCall(int value) __attribute__((noreturn));
'
conflict "$T/u2" 'floor-functions.tsv key FxCall'
fxdup
# spec: tools/objc-sdk-inventory.c header -- an inclusion through a symlink that leaves the SDK is refused by name.
fxb '' "#include \"$FS/Library/escape.h\"
"
xbuild "$T/u3"
[ "$rc" = 4 ] && [ ! -e "$T/u3" ] || fail "a unit including a file outside the SDK built ($rc)"
grep -F "the floor unit $FW/B.framework does not parse: included file $FS/Library/escape.h resolves to " "$T/err" >/dev/null ||
  fail 'the escaping inclusion is not refused by name'
fxb
# spec: scripts/objc-reference-set.sh header -- a held header whose path a header list cannot carry is refused by units, by name.
mkdir -p "$FF/Sp.framework/Headers"
: >"$FF/Sp.framework/Headers/Sp.h"; : >"$FF/Sp.framework/Headers/a b.h"; : >"$FF/Sp.framework/Headers/g*.h"
xbuild "$T/u4"
[ "$rc" = 4 ] && [ ! -e "$T/u4" ] || fail "a unit holding a header with a space built ($rc)"
for h in 'a b.h' 'g*.h'; do
  grep -Fx "objc-reference-set: header $FW/Sp.framework/Headers/$h has a character a header list cannot carry" "$T/err" >/dev/null ||
    fail "units does not refuse $h by name"
done
! grep -F 'unreadable header' "$T/err" >/dev/null || fail 'the build reached the producer with a split header'
rm -rf "$FF/Sp.framework"
# spec: scripts/objc-reference-set.sh header -- an unknown, missing or repeated key, or a value outside its key's
#       form, is refused by name before anything is measured; a value is never evaluated.
badrecipe() {  # $1 what, $2 sed expression, $3 the fixed string the refusal must contain
  recipe "$T/bad.recipe" "$2"
  cmp -s "$T/bad.recipe" "$T/fx.recipe" && fail "recipe mutation '$1' changed nothing"
  rm -rf "$T/inj"; mkdir "$T/inj"; : >"$T/inj/x"
  rc=0; (cd "$T/inj" && sh "$REFSET" build --clang-prefix "$PREFIX" --output "$T/refb" --recipe "$T/bad.recipe") >"$T/out" 2>"$T/err" || rc=$?
  [ "$rc" = 4 ] && [ ! -e "$T/refb" ] || fail "build accepted a recipe with $1 ($rc)"
  grep -F -- "$3" "$T/err" >/dev/null || fail "a recipe with $1 was refused, but not for: $3"
  [ -e "$T/inj/x" ] || fail "a recipe with $1 ran its value"
  for c in capture verify; do
    rc=0
    if [ "$c" = verify ]; then sh "$REFSET" verify --recipe "$T/bad.recipe" "$T/ref" >"$T/out" 2>"$T/err" || rc=$?
    else sh "$REFSET" capture --recipe "$T/bad.recipe" --output "$T/refb" >"$T/out" 2>"$T/err" || rc=$?; fi
    [ "$rc" = 4 ] && [ ! -e "$T/refb" ] && grep -F -- "$3" "$T/err" >/dev/null || fail "$c accepted a recipe with $1 ($rc)"
  done
}
badrecipe 'an unknown key' 's/^floor-os /floor-osx /' 'unknown key floor-osx'
badrecipe 'no floor build' '/^floor-build /d' 'missing floor-build'
badrecipe 'a repeated floor build' 's/^floor-build \(.*\)/floor-build \1\
floor-build \1/' 'repeated floor-build'
badrecipe 'a command in a value' 's/^floor-os .*/floor-os 10.9.5; rm -rf x/' 'floor-os 10.9.5; rm -rf x'
badrecipe 'a relative image' 's|^floor-image /usr/lib/|floor-image usr/lib/|' 'floor-image usr/lib/libobjc.A.dylib'
badrecipe 'an escaping header' 's|^name .*|name x\
floor-header ../etc/passwd|' 'floor-header ../etc/passwd'
badrecipe 'an exclusion of no floor-image' 's|^name .*|&\
floor-image-exclusion /usr/lib/libz.1.dylib not in the closure|' 'floor-image-exclusion /usr/lib/libz.1.dylib names no floor-image'
badrecipe 'an escaping exclusion' 's|^name .*|&\
floor-image-exclusion /usr/lib/../x r|' 'unexpected path /usr/lib/../x'
badrecipe 'a repeated exclusion' 's|^floor-image /usr/lib/libobjc.A.dylib$|&\
floor-image-exclusion /usr/lib/libobjc.A.dylib one\
floor-image-exclusion /usr/lib/libobjc.A.dylib two|' 'repeated floor-image-exclusion /usr/lib/libobjc.A.dylib'
# spec: scripts/objc-reference-set.sh header -- build holds a capture to the recipe's floor identity, not to a constant.
recipe "$T/other.recipe" 's/^floor-build .*/floor-build 13F34/'
build --output "$T/refb" --runtime "$T/runtime" --recipe "$T/other.recipe"
[ "$rc" = 4 ] && [ ! -e "$T/refb" ] && grep -F 'floor is 10.9.5 13F34 x86_64' "$T/err" >/dev/null ||
  fail "build accepted a 13F1911 capture for a 13F34 recipe ($rc)"
# spec: scripts/objc-reference-set.sh header -- a floor-image-exclusion keeps its image from the capture and goes into
#       the manifest with its reason; a header-list manifest without one lists none.
NOSUCH=/System/Library/Frameworks/MavergreenNoSuch.framework/Versions/A/MavergreenNoSuch
recipe "$T/excl.recipe" "s|^floor-image /usr/lib/libobjc.A.dylib\$|&\\
floor-image $NOSUCH\\
floor-image-exclusion $NOSUCH headers only, no binary|"
build --output "$T/refx" --runtime "$T/runtime" --recipe "$T/excl.recipe"
[ "$rc" = 0 ] || fail "a build with a floor-image-exclusion exits $rc"
grep -Fx "      {\"path\": \"$NOSUCH\", \"reason\": \"headers only, no binary\"}" "$T/refx/manifest.json" >/dev/null ||
  fail 'the manifest does not record the image exclusion'
! grep -F image_exclusions "$T/ref/manifest.json" >/dev/null || fail 'a header-list manifest without exclusions lists image_exclusions'
APPKIT=/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit
recipe "$T/exapp.recipe" "s|^floor-image $APPKIT\$|&\\
floor-image-exclusion $APPKIT fixture|"
build --output "$T/refb" --runtime "$T/runtime" --recipe "$T/exapp.recipe"
[ "$rc" = 4 ] && [ ! -e "$T/refb" ] && grep -F "the capture required the excluded image $APPKIT" "$T/err" >/dev/null ||
  fail "build accepted a capture that required an excluded image ($rc)"
# spec: tools/objc-sdk-inventory.c header -- the signature companions are schema 2 (parameter GPRs and
#       variadic); the floor side alone carries the C prototype catalog, schema 1.
for s in floor newer; do
  [ "$(head -1 "$T/ref/$s-signatures.tsv")" = '# objc-signatures 2' ] || fail "$s signatures are not schema 2"
done
[ ! -e "$T/ref/newer-functions.tsv" ] || fail 'the newer side has a function catalog'
[ "$(head -1 "$T/ref/floor-functions.tsv")" = '# objc-functions 1' ] || fail 'the floor function catalog lacks its schema line'
grep -Fx "$(printf 'RefLog\t1\t1\t0\tinput/1:29')" "$T/ref/floor-functions.tsv" >/dev/null || fail 'the fixture C prototype is not catalogued'
grep -F '"functions": "floor-functions.tsv"' "$T/ref/manifest.json" >/dev/null || fail 'the floor SDK side does not name its function catalog'
cmp -s "$T/ref/floor-functions-builtin.tsv" "$ROOT/reference/objc/floor-functions-builtin.tsv" || fail 'the builtin function catalog is not copied verbatim'
grep -F '"builtin_functions": "floor-functions-builtin.tsv"' "$T/ref/manifest.json" >/dev/null || fail 'the floor SDK side does not name its builtin function catalog'
grep -F "{\"name\": \"floor-functions.tsv\", \"sha256\": \"$(shasum -a 256 "$T/ref/floor-functions.tsv" | cut -c1-64)\", \"rows\": $(($(wc -l <"$T/ref/floor-functions.tsv") - 1))}" "$T/ref/manifest.json" >/dev/null ||
  fail 'function catalog identity or row count missing'
# spec: scripts/objc-reference-set.sh header -- The manifest binds SDK archives, header trees, extractor, runtime identity and every file.
M="$T/ref/manifest.json"
mget() { sed -n "s/^ *\"$1\": \"\\([^\"]*\\)\",\\{0,1\\}\$/\\1/p" "$M"; }
pinsha() { . "$SHIPYARD_SCRIPTS/sdk-pins.sh"; shipyard_sdk_pin "$1" | cut -d' ' -f2; }
[ "$(mget archive_sha256 | head -1)" = "$(pinsha x86_64)" ] && [ "$(mget archive_sha256 | tail -1)" = "$(pinsha arm64)" ] || fail 'SDK archive identities missing'
mget header_tree_sha256 | grep -Eq '^[0-9a-f]{64}$' || fail 'no header tree digest'
[ "$(mget producer_sha256)" = "$(shasum -a 256 "$ROOT/tools/objc-sdk-inventory.c" | cut -c1-64)" ] || fail 'producer identity missing'
[ "$(mget clang_package)" = "$(tr -d '[:space:]' < "$ROOT/components/objc-reference-clang/version")" ] || fail 'clang package identity missing'
mget consumed_resource_headers_sha256 | grep -Eq '^[0-9a-f]{64}$' || fail 'no consumed resource header digest'
[ "$(mget runtime_status)" = captured ] && [ "$(mget os)" = 10.9.5 ] && [ "$(mget build)" = 13F1911 ] && [ "$(mget arch)" = x86_64 ] || fail 'runtime identity missing'
grep -F '"root_selectors": ["autorelease", "class", "conformsToProtocol:", "description", "hash", "isEqual:", "isKindOfClass:", "isMemberOfClass:", "performSelector:", "release", "respondsToSelector:", "retain", "self"],' "$M" >/dev/null || fail 'reviewed root selectors not in the manifest'
# spec: scripts/objc-reference-set.sh header -- retain, release, autorelease and +class: each one's measured
#       exception set, a strict subset of root_exceptions, recorded per selector with its reviewed kinds.
grep -F '"root_subset_exceptions": [{"selector": "autorelease", "kinds": ["+", "-"], "exceptions": ["_NSZombie_", "__NSAtom", "__NSGenericDeallocHandler", "__NSMessageBuilder"]}, {"selector": "class", "kinds": ["+"], "exceptions": ["NSLeafProxy", "_NSZombie_", "__NSAtom", "__NSGenericDeallocHandler", "__NSMessageBuilder"]}, {"selector": "release", "kinds": ["+", "-"], "exceptions": ["_NSZombie_", "__NSAtom", "__NSMessageBuilder"]}, {"selector": "retain", "kinds": ["+", "-"], "exceptions": ["_NSZombie_", "__NSAtom", "__NSMessageBuilder"]}],' "$M" >/dev/null ||
  fail 'the per-selector exception sets are not in the manifest'
# spec: scripts/objc-reference-set.sh header -- the R1 amendment: the witness's non-implementing classes are the
#       reviewed set, recorded in the manifest as the accepted residual risk.
grep -F '"root_exceptions": ["NSLeafProxy", "Object", "_NSZombie_", "__NSAtom", "__NSGenericDeallocHandler", "__NSMessageBuilder"],' "$M" >/dev/null ||
  fail 'the reviewed witness exceptions are not in the manifest'
grep -F "{\"path\": \"/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit\", \"uuid\": \"00000000-0000-0000-0000-000000000004\"}" "$M" >/dev/null ||
  fail 'framework load identity not in the manifest'
grep -F "\"headers\": [\"input/1 sha256:$(shasum -a 256 "$FX/reference-floor.h" | cut -c1-64)\"]," "$M" >/dev/null || fail 'explicit header identity missing'
grep -F "{\"name\": \"floor-runtime.tsv\", \"sha256\": \"$(shasum -a 256 "$T/ref/floor-runtime.tsv" | cut -c1-64)\", \"rows\": $(($(wc -l <"$T/ref/floor-runtime.tsv") - 1))}" "$M" >/dev/null ||
  fail 'runtime file identity or row count missing'
! grep -F "$T" "$T/ref/"* >/dev/null || fail 'a host path leaked into the reference set'
for f in "$T/ref/"*; do cp "$f" "$T/first-$(basename "$f")"; done
# shellcheck disable=SC2086  # option list
build --output "$T/ref2" --runtime "$T/runtime" $FIXTURES
[ "$rc" = 0 ] || fail "second fixture build exits $rc"
for f in "$T/ref/"*; do cmp -s "$f" "$T/ref2/$(basename "$f")" || fail "$(basename "$f") varies across identical builds"; done
# spec: scripts/objc-reference-set.sh header -- the extractor identity digests only the resource headers
#       the parse consumed, as the producer reports them: a host package that merely ships more
#       headers (clang22-cross adds arm_*.h) is the same input; a changed consumed header is not.
RES=$("$PREFIX/bin/clang" -print-resource-dir)
grep -F '"consumed_resource_headers": [' "$M" | grep -F '"include/stddef.h"' >/dev/null || fail 'stddef.h is not recorded as consumed'
consumed=$(sed -n 's/^    "consumed_resource_headers": \[\(.*\)\],$/\1/p' "$M" | tr -d '"' | tr ',' '\n' | sed 's/^ *//')
want=$(cd "$RES" && printf '%s\n' "$consumed" | while IFS= read -r f; do shasum -a 256 "./$f"; done | shasum -a 256 | cut -c1-64)
[ "$(mget consumed_resource_headers_sha256)" = "$want" ] || fail 'the consumed resource digest is not over the listed headers'
! grep -F '"resource_headers_sha256"' "$M" >/dev/null || fail 'the whole-package resource digest is still in the manifest'
mkdir -p "$T/pfx/bin" "$T/res"
ln -s "$PREFIX/include" "$T/pfx/include"; ln -s "$PREFIX/lib" "$T/pfx/lib"
cp -R "$RES/include" "$T/res/include"
printf '#!/bin/sh\ncase "$1" in -print-resource-dir) printf "%%s\\n" "%s"; exit 0 ;; esac\nexec "%s/bin/clang" "$@"\n' "$T/res" "$PREFIX" >"$T/pfx/bin/clang"
chmod +x "$T/pfx/bin/clang"
REAL_PREFIX=$PREFIX
build --output "$T/refnr" $FIXTURES
[ "$rc" = 0 ] || fail "fixture build without runtime exits $rc"
printf '/* not consumed by an x86_64 parse */\n' >"$T/res/include/arm_unconsumed_extra.h"
PREFIX="$T/pfx"
build --output "$T/refpfx" $FIXTURES
[ "$rc" = 0 ] || fail "fixture build through the extra-header prefix exits $rc"
cmp -s "$T/refnr/manifest.json" "$T/refpfx/manifest.json" || fail 'an unconsumed resource header changed the manifest'
printf '/* a changed consumed header */\n' >>"$T/res/include/stddef.h"
build --output "$T/refchg" $FIXTURES
[ "$rc" = 0 ] || fail "fixture build with a changed stddef.h exits $rc"
M2="$T/refchg/manifest.json"
[ "$(sed -n 's/^    "consumed_resource_headers_sha256": "\(.*\)",$/\1/p' "$M2")" != "$(mget consumed_resource_headers_sha256)" ] ||
  fail 'a changed consumed resource header kept the extractor identity'
PREFIX=$REAL_PREFIX

# spec: scripts/objc-reference-set.sh header -- lookup over the fixture facts. Fields: side, verdict, owner, then the SDK columns.
look() { sh "$REFSET" lookup "$T/ref" "$@" >"$T/out" 2>"$T/err" || fail "lookup $* failed"; }
says() { grep -F "$(printf '%s' "$1" | tr '|' '\t')" "$T/out" >/dev/null || fail "lookup: no '$1' in $(tr '\t' '|' <"$T/out")"; }
# spec: scripts/objc-reference-set.sh header -- inherited effective availability: the 10.0 method
#       reaches a 10.12 receiver through its superclass, whose own availability still binds.
look RefLater - rootMethod
says 'newer-sdk|declared|RefRoot|10.0|'; says 'class-introduced|10.12'; says 'floor-sdk|no-class|RefLater'
# spec: tools/README.objc-sdk-inventory.md -- a later owning class with an unannotated property:
#       libclang gives the property its class's availability.
look RefLater - unannotated
says 'newer-sdk|declared|RefLater|10.12|'
awk -F '\t' '$1 == "property-get" && $3 == "RefLater" && $5 == "unannotated" && $7 == "10.12"' "$T/ref/newer-sdk.tsv" | grep . >/dev/null ||
  fail 'unannotated property lost its owning class availability'
# spec: tools/README.objc-sdk-inventory.md -- category ownership: the semantic owner, with the
#       category kept as the container.
look RefOld - categoryMethod
says 'floor-sdk|declared|RefOld|'; says 'category:Extras'
look RefOld - laterMethod
says 'floor-sdk|absent'; says 'newer-sdk|declared|RefOld|10.11|'; says 'category:Later'
# spec: tools/README.objc-sdk-inventory.md -- class (+) and instance (-) members are distinct.
look RefRoot + shared
says 'floor-sdk|declared|RefRoot|'
look RefRoot + rootMethod
says 'floor-sdk|absent'
# spec: tools/README.objc-sdk-inventory.md -- protocol members are declarations with their
#       optionality, never an implementation for an adopter.
awk -F '\t' '$1 == "protocol-method" && $3 == "RefProtocol" && $5 == "requiredThing" && $11 == "protocol:required"' "$T/ref/floor-sdk.tsv" | grep . >/dev/null &&
  awk -F '\t' '$1 == "protocol-method" && $3 == "RefProtocol" && $5 == "optionalThing" && $11 == "protocol:optional"' "$T/ref/floor-sdk.tsv" | grep . >/dev/null ||
  fail 'protocol required/optional facts lost'
look RefAdopter - requiredThing
says 'floor-sdk|absent'
# spec: scripts/objc-reference-set.sh header -- a witness row answers directly; other runtime
#       lookups walk measured method rows.
look Object - isKindOfClass:
says 'floor-runtime|absent|-|-|root|Object|witness'
look RefRoot - isKindOfClass:
says 'floor-runtime|resolves|-RefRoot|Foundation|root|RefRoot|witness'
look RefOld - rootMethod
says 'floor-runtime|resolves|-RefRoot|Foundation'
look RefOld - laterMethod
says 'floor-runtime|absent'

# spec: scripts/objc-reference-set.sh header -- build refuses every capture that is not production, clean, floor and current.
MUTBASE="$T/runtime" MUTRECIPE=$PLAIN
mutant() {  # $1 what $2 expected reason $3 sed over the rows (kept sorted unless $4 is raw)
  rm -rf "$T/mut" "$T/ref3"
  cp -R "$MUTBASE" "$T/mut"
  if [ "${4:-}" = raw ]; then sed "$3" "$MUTBASE/floor-runtime.tsv" >"$T/mut/floor-runtime.tsv"
  else { echo "# objc-runtime 2"; tail -n +2 "$MUTBASE/floor-runtime.tsv" | sed "$3" | LC_ALL=C sort -u; } >"$T/mut/floor-runtime.tsv"
  fi
  cmp -s "$T/mut/floor-runtime.tsv" "$MUTBASE/floor-runtime.tsv" && fail "mutation '$1' changed nothing"
  # shellcheck disable=SC2086  # option list
  build --output "$T/ref3" --runtime "$T/mut" --recipe "$MUTRECIPE" $FIXTURES
  [ "$rc" = 4 ] && [ ! -e "$T/ref3" ] || fail "build accepted a capture with $1 ($rc)"
  grep -F "$2" "$T/err" >/dev/null || fail "a capture with $1 was refused, but not for: $2"
}
mutant 'diagnostic mode' 'mode is diagnostic' "s/^check${TAB}mode${TAB}-${TAB}-${TAB}production/check${TAB}mode${TAB}-${TAB}-${TAB}diagnostic/"
mutant 'a refusal' 'capture records a refusal: x' "s/^check${TAB}recaulk${TAB}/check${TAB}refusal${TAB}-${TAB}-${TAB}x${TAB}-${TAB}-\\
check${TAB}recaulk${TAB}/"
mutant 'fixture images' 'loaded non-system images' "s/fixture-images${TAB}-${TAB}-${TAB}none/fixture-images${TAB}-${TAB}-${TAB}present/"
mutant 'a fixture image row' 'loaded fixture image AppKit' "s/${TAB}required${TAB}anchor-apple\$/${TAB}fixture${TAB}anchor-apple/"
mutant 'a dyld environment' 'saw a dyld environment' "s/dyld-environment${TAB}-${TAB}-${TAB}none/dyld-environment${TAB}-${TAB}-${TAB}present/"
mutant 'Recaulk' 'saw Recaulk' "s/recaulk${TAB}-${TAB}-${TAB}absent/recaulk${TAB}-${TAB}-${TAB}present/"
mutant 'unrequired signatures' 'did not require signatures' "s/signatures${TAB}-${TAB}-${TAB}required/signatures${TAB}-${TAB}-${TAB}not-required/"
mutant 'an unsigned image' 'is invalid, not anchor-apple' "/^image${TAB}AppKit${TAB}/s/anchor-apple\$/invalid/"
mutant 'another OS' 'capture identity 10.9.4' "s/^identity${TAB}os${TAB}-${TAB}-${TAB}10.9.5/identity${TAB}os${TAB}-${TAB}-${TAB}10.9.4/"
mutant 'another build' 'capture identity 10.9.5 13F34' "s/13F1911/13F34/"
mutant 'another arch' 'capture identity 10.9.5 13F1911 arm64' "s/^identity${TAB}arch${TAB}-${TAB}-${TAB}x86_64/identity${TAB}arch${TAB}-${TAB}-${TAB}arm64/"
mutant 'a stale tool' 'another tool source (00)' "s/^identity${TAB}tool-source-sha256${TAB}-${TAB}-${TAB}[0-9a-f]*/identity${TAB}tool-source-sha256${TAB}-${TAB}-${TAB}00/"
mutant 'a missing required image' 'AppKit.framework/Versions/C/AppKit not loaded' "/^image${TAB}AppKit${TAB}/d"
mutant 'an image the recipe does not require' 'the capture required /usr/lib/libz.1.dylib, which is not a floor-image' \
  "s/^check${TAB}recaulk${TAB}/image${TAB}libz.1.dylib${TAB}-${TAB}\/usr\/lib\/libz.1.dylib${TAB}00000000-0000-0000-0000-000000000099${TAB}required${TAB}anchor-apple\\
check${TAB}recaulk${TAB}/"
mutant 'a missing root selector' 'root selector respondsToSelector: not captured' "/root-selector${TAB}-${TAB}respondsToSelector:/d"
mutant 'an extra root selector' 'a different root selector list' "s/^check${TAB}recaulk${TAB}/check${TAB}root-selector${TAB}-${TAB}zzz${TAB}reviewed${TAB}-${TAB}-\\
check${TAB}recaulk${TAB}/"
mutant 'a present target' 'absent target not checked absent' "s/${OPEN}${TAB}absent/${OPEN}${TAB}present/"
mutant 'no behavior' 'behavior of NSProxy not captured' "/^behavior/d"
mutant 'no witness' 'no root witness' "/^witness/d"
# spec: scripts/objc-reference-set.sh header -- the classes +initialize changed are exactly the recipe's initialize-change.
mutant 'an unreviewed +initialize change' 'classes changed by +initialize NSURLSession NSURLSessionConfiguration NSURLSessionDataTask NSURLSessionDownloadTask NSURLSessionTask NSURLSessionUploadTask RefOld __NSCFMemoryHTTPCookieStorage __NSCFMemoryURLCache __NSCFMemoryURLCredentialStorage are not the reviewed' \
  "s/^check${TAB}recaulk${TAB}/check${TAB}initialize${TAB}-${TAB}RefOld${TAB}changes${TAB}-${TAB}-\\
check${TAB}recaulk${TAB}/"
mutant 'a reviewed +initialize change missing' 'classes changed by +initialize NSURLSession NSURLSessionConfiguration NSURLSessionDataTask NSURLSessionDownloadTask NSURLSessionUploadTask __NSCFMemoryHTTPCookieStorage __NSCFMemoryURLCache __NSCFMemoryURLCredentialStorage are not the reviewed' \
  "/^check${TAB}initialize${TAB}-${TAB}NSURLSessionTask${TAB}/d"
mutant 'one exception fewer' 'witness exceptions NSLeafProxy _NSZombie_ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder are not the reviewed' \
  "/^witness${TAB}Object${TAB}/s/${TAB}-${TAB}-${TAB}Foundation\$/${TAB}-NSObject${TAB}libobjc.A.dylib${TAB}Foundation/"
mutant 'one exception more' 'witness exceptions NSLeafProxy Object RefRoot' "s/${TAB}-RefRoot${TAB}Foundation${TAB}Foundation\$/${TAB}-${TAB}-${TAB}Foundation/"
# spec: scripts/objc-reference-set.sh header -- per selector and kind, not only in union: one reviewed exception that
#       resolves one root selector makes that selector's exception set another one.
mutant 'an exception that resolves one selector' 'its -hash witness exceptions NSLeafProxy _NSZombie_ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder are not the reviewed' \
  "/^witness${TAB}Object${TAB}-${TAB}hash${TAB}/s/${TAB}-${TAB}-${TAB}Foundation\$/${TAB}-NSObject${TAB}libobjc.A.dylib${TAB}Foundation/"
# spec: scripts/objc-reference-set.sh header -- a selector with a recorded set is held to that set, smaller or larger;
#       a kind without one (-class) is held to the six.
mutant 'a retain set one smaller' 'its -retain witness exceptions _NSZombie_ __NSMessageBuilder are not the reviewed _NSZombie_ __NSAtom __NSMessageBuilder' \
  "/^witness${TAB}__NSAtom${TAB}-${TAB}retain${TAB}/s/${TAB}-${TAB}-${TAB}Foundation\$/${TAB}-NSObject${TAB}libobjc.A.dylib${TAB}Foundation/"
mutant 'an autorelease set one larger' 'its -autorelease witness exceptions NSLeafProxy _NSZombie_' \
  "/^witness${TAB}NSLeafProxy${TAB}-${TAB}autorelease${TAB}/s/${TAB}-NSLeafProxy${TAB}Foundation${TAB}Foundation\$/${TAB}-${TAB}-${TAB}Foundation/"
mutant 'a +class set without NSLeafProxy' 'its +class witness exceptions _NSZombie_ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder are not the reviewed' \
  "/^witness${TAB}NSLeafProxy${TAB}+${TAB}class${TAB}/s/${TAB}-${TAB}-${TAB}Foundation\$/${TAB}-NSObject${TAB}libobjc.A.dylib${TAB}Foundation/"
mutant 'a -class set without Object' 'its -class witness exceptions NSLeafProxy _NSZombie_ __NSAtom __NSGenericDeallocHandler __NSMessageBuilder are not the reviewed NSLeafProxy Object' \
  "/^witness${TAB}Object${TAB}-${TAB}class${TAB}/s/${TAB}-${TAB}-${TAB}Foundation\$/${TAB}-NSObject${TAB}libobjc.A.dylib${TAB}Foundation/"
mutant 'unsorted rows' 'not sorted and unique' '2{h;d;};3G' raw
mutant 'a short row' 'without exactly seven columns' "s/^class${TAB}RefRoot${TAB}-${TAB}-${TAB}RefRoot${TAB}Foundation${TAB}-\$/class${TAB}RefRoot/"
mutant 'no schema line' 'not an objc-runtime 2 capture' '1d' raw
# spec: scripts/objc-reference-set.sh header -- a capture without image-dep rows is refused, to be recaptured; each
#       image-dep names a captured image, a known kind, and an image the capture loaded unless it is -absent.
mutant 'a schema-1 capture' 'not an objc-runtime 2 capture, which records image-dep rows; recapture' "1s/ 2\$/ 1/;/^image-dep${TAB}/d" raw
mutant 'no image-dep rows' 'a schema-2 capture without image-dep rows; recapture' "/^image-dep${TAB}/d"
mutant 'an image-dep of an image not captured' 'image-dep of Nowhere, which is not an image of the capture' "s/^image-dep${TAB}Foundation${TAB}/image-dep${TAB}Nowhere${TAB}/"
mutant 'an image-dep naming no captured image' 'image-dep /usr/lib/libnowhere.dylib of Foundation is no image of the capture' \
  "s|^image-dep${TAB}Foundation${TAB}-${TAB}/usr/lib/libobjc.A.dylib|image-dep${TAB}Foundation${TAB}-${TAB}/usr/lib/libnowhere.dylib|"
mutant 'a witness row of no class definition' 'a witness row for RefRoot in AppKit, which is no class definition of the capture' \
  "/^witness${TAB}RefRoot${TAB}-${TAB}hash${TAB}/s/${TAB}Foundation\$/${TAB}AppKit/"
mutant 'an image-dep kind' 'not an image-dep row' "s/^\(image-dep${TAB}Foundation${TAB}.*${TAB}\)load${TAB}/\1lazy${TAB}/"
# shellcheck disable=SC2086  # option list
build --output "$T/ref3" --runtime "$T/diag" $FIXTURES
[ "$rc" = 4 ] && [ ! -e "$T/ref3" ] && grep -F 'mode is diagnostic' "$T/err" >/dev/null || fail "build accepted a diagnostic wrapper capture ($rc)"
# spec: scripts/objc-reference-set.sh header -- on the floor host, a capture with the Security override
#       is production, loads Security only from the private copy, and build accepts it with the override
#       recorded. The source is AquaTransport's preserved Security.original when present.
SECSRC=/System/Library/Frameworks/Security.framework/Versions/A/Security.original
[ -f "$SECSRC" ] || SECSRC=/System/Library/Frameworks/Security.framework/Versions/A/Security
if [ "$(sw_vers -productVersion)" = 10.9.5 ] && [ "$(sw_vers -buildVersion)" = 13F1911 ] && [ -f "$SECSRC" ]; then
  rc=0; sh "$REFSET" capture --recipe "$PLAIN" --floor-framework-override "Security=$SECSRC" --override-reason 'fixture reason; test' --output "$T/ovcap" >"$T/out" 2>"$T/err" || rc=$?
  [ "$rc" = 0 ] || fail "the floor capture with a Security override exits $rc"
  [ "$(ls "$T/ovcap")" = "$(printf 'cluster-witnesses.json\nfloor-runtime.tsv')" ] || fail 'the override capture kept more than its two files'
  OR="$T/ovcap/floor-runtime.tsv"
  awk -F '\t' -v src="$SECSRC" -v sha="$(shasum -a 256 "$SECSRC" | cut -c1-64)" '
    $1 == "override" && $2 == "Security" && $4 == src && $5 == sha && $6 == "Security" && $7 == "anchor-apple" {o = 1}
    $1 == "image" && $2 == "Security" && $4 == "-" && $6 == "override" && $7 == "anchor-apple" {i = 1}
    $1 == "image" && $4 ~ /\/Security\.framework\// {sys = 1}
    $1 == "image" && $6 != "self" && $6 != "override" && $4 == "-" {stray = 1}
    $1 == "check" && $2 == "override-reason" && $4 == "Security" && $5 == "fixture reason; test" {r = 1}
    $1 == "check" && $2 == "dyld-environment" && $5 == "framework-override" {d = 1}
    $1 == "check" && $2 == "mode" && $5 == "production" {m = 1}
    END {exit !(o && i && !sys && !stray && r && d && m)}' "$OR" || fail 'the override capture does not prove where Security came from'
  { cat "$PLAIN"; printf 'floor-framework-override Security=%s\n' "$SECSRC"; } >"$T/ov.recipe"
  # shellcheck disable=SC2086  # option list
  build --output "$T/refov" --runtime "$T/ovcap" --recipe "$T/ov.recipe" $FIXTURES
  [ "$rc" = 0 ] || fail "build refused a verified override capture ($rc)"
  grep -F "{\"framework\": \"Security\", \"source\": \"$SECSRC\", \"sha256\": \"$(shasum -a 256 "$SECSRC" | cut -c1-64)\", \"signature\": \"anchor-apple\", \"reason\": \"fixture reason; test\"}" "$T/refov/manifest.json" >/dev/null ||
    fail 'the manifest does not record the override'
fi
build --output "$T/refov2" --runtime "$T/runtime-ov" --recipe "$OVRECIPE" $FIXTURES
[ "$rc" = 0 ] || fail "build refused a recorded override ($rc)"
# spec: scripts/objc-reference-set.sh header -- a capture's framework overrides are exactly the recipe's.
build --output "$T/ref3" --runtime "$T/runtime-ov" $FIXTURES
[ "$rc" = 4 ] && [ ! -e "$T/ref3" ] && grep -F "its framework overrides Security=/System/Library/Frameworks/Security.framework/Versions/A/Security.original are not the recipe's none" "$T/err" >/dev/null ||
  fail "build accepted an override the recipe does not declare ($rc)"
build --output "$T/ref3" --runtime "$T/runtime" --recipe "$OVRECIPE" $FIXTURES
[ "$rc" = 4 ] && [ ! -e "$T/ref3" ] && grep -F "its framework overrides none are not the recipe's Security=/System/Library/Frameworks/Security.framework/Versions/A/Security.original" "$T/err" >/dev/null ||
  fail "build accepted a capture without the recipe's override ($rc)"
grep -F "\"framework_overrides\": [{\"framework\": \"Security\", \"source\": \"/System/Library/Frameworks/Security.framework/Versions/A/Security.original\", \"sha256\": \"$OVSHA\", \"signature\": \"anchor-apple\", \"reason\": \"system Security replaced by AquaTransport; original binary used\"}]," "$T/refov2/manifest.json" >/dev/null ||
  fail 'the manifest does not record the synthetic override'
grep -F '"framework_overrides": [],' "$T/ref/manifest.json" >/dev/null || fail 'a capture without overrides does not say so'
MUTBASE="$T/runtime-ov" MUTRECIPE=$OVRECIPE
mutant 'an unsigned override' 'override Security is invalid, not anchor-apple' "s/^\(override${TAB}.*${TAB}\)anchor-apple\$/\1invalid/"
mutant 'an override without a reason' 'override Security has no reason' "/^check${TAB}override-reason/d"
mutant 'an unrecorded override image' 'image Security is an unrecorded override' "/^override${TAB}/d"
mutant 'an override with a malformed hash' 'override Security has no SHA-256' "s/${OVSHA}/abc/"
mutant 'an override that never loaded' 'override Security did not load' "/^image${TAB}Security${TAB}/d"
mutant 'a system Security beside the override' 'Security is also loaded from the system' "s|^image${TAB}Security${TAB}-${TAB}-${TAB}|image${TAB}Security${TAB}-${TAB}/System/Library/Frameworks/Security.framework/Versions/A/Security${TAB}|;s|${TAB}override${TAB}anchor-apple\$|${TAB}loaded${TAB}anchor-apple|"
mutant 'a framework-override environment without an override' 'framework-override environment without a recorded override' "/^override${TAB}/d;/^check${TAB}override-reason/d;/^image${TAB}Security${TAB}/d"
# spec: scripts/objc-reference-set.sh header -- an override answers only for its system install name, never an @rpath copy.
mutant 'an image-dep on an @rpath Security' 'image-dep @rpath/Security.framework/Versions/A/Security of AppKit is no image of the capture' \
  "s|^\(image-dep${TAB}AppKit${TAB}-${TAB}\)/System/Library/Frameworks/Security.framework/Versions/A/Security|\1@rpath/Security.framework/Versions/A/Security|"
MUTBASE="$T/runtime" MUTRECIPE=$PLAIN
mutant 'a framework-override environment in a plain capture' 'framework-override environment without a recorded override' "s/^check${TAB}dyld-environment${TAB}-${TAB}-${TAB}none/check${TAB}dyld-environment${TAB}-${TAB}-${TAB}framework-override/"
rm -rf "$T/ref3"
build --output "$T/ref3" --runtime "$T/missing" $FIXTURES
[ "$rc" = 4 ] && [ ! -e "$T/ref3" ] || fail "an unreadable capture was accepted ($rc)"
mkdir "$T/keep"
build --output "$T/keep" $FIXTURES
[ "$rc" = 4 ] && [ -z "$(ls -A "$T/keep")" ] || fail 'an existing destination was not refused'
printf '@interface Broken\nthis is not valid;\n' >"$T/broken.h"
build --output "$T/ref3" --floor-header "$T/broken.h" --newer-header "$FX/reference-newer.h"
[ "$rc" = 4 ] && [ ! -e "$T/ref3" ] || fail "a parse failure left a reference ($rc)"
[ -z "$(ls -A "$T" | grep '^\.objc-reference')" ] || fail 'a failed build left its work directory'
build --output "$T/ref3" --floor-header "$T/missing.h" --newer-header "$FX/reference-newer.h"
[ "$rc" = 4 ] && [ ! -e "$T/ref3" ] || fail "an unreadable header was accepted ($rc)"
rc=0; sh "$REFSET" build --output "$T/ref3" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] || fail "a build without --clang-prefix exits $rc, want 2"
# spec: scripts/objc-reference-set.sh header -- a genuinely measured empty C header is an empty,
#       successful SDK side; no runtime is "not-captured".
printf 'typedef int not_an_objc_api;\n' >"$T/empty.h"
build --output "$T/ref3" --floor-header "$T/empty.h" --newer-header "$FX/reference-newer.h"
[ "$rc" = 0 ] && [ ! -s "$T/ref3/floor-sdk.tsv" ] && [ "$(cat "$T/ref3/floor-signatures.tsv")" = '# objc-signatures 2' ] && [ "$(cat "$T/ref3/floor-functions.tsv")" = '# objc-functions 1' ] || fail "an empty header did not measure empty ($rc)"
grep -F '{"name": "floor-sdk.tsv", "sha256": "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "rows": 0}' "$T/ref3/manifest.json" >/dev/null ||
  fail 'the empty side is not recorded as zero rows'
grep -F '"runtime_status": "not-captured",' "$T/ref3/manifest.json" >/dev/null && [ ! -e "$T/ref3/floor-runtime.tsv" ] || fail 'no runtime is not recorded as not-captured'
sh "$REFSET" lookup "$T/ref3" RefRoot - isKindOfClass: >"$T/out" 2>"$T/err" || fail 'lookup without runtime failed'
grep -Fx "$(printf 'floor-runtime\tnot-captured')" "$T/out" >/dev/null || fail 'lookup without runtime claims a runtime fact'
# spec: tools/README.objc-sdk-inventory.md -- ambient include paths cannot reach the measurement.
mkdir "$T/poison"
printf '#error ambient include path must not influence a pinned SDK measurement\n' >"$T/poison/stddef.h"
CPATH="$T/poison"; OBJC_INCLUDE_PATH="$T/poison"; export CPATH OBJC_INCLUDE_PATH
# shellcheck disable=SC2086  # option list
build --output "$T/ref4" --runtime "$T/runtime" $FIXTURES
unset CPATH OBJC_INCLUDE_PATH
[ "$rc" = 0 ] || fail "ambient include paths broke the build ($rc)"
for f in "$T/ref/"*; do cmp -s "$f" "$T/ref4/$(basename "$f")" || fail "ambient include paths changed $(basename "$f")"; done

# spec: scripts/objc-reference-set.sh header -- verify recomputes every hash and count and refuses unlisted files.
cp -R "$T/ref" "$T/tamper"
printf 'x\n' >>"$T/tamper/floor-sdk.tsv"
rc=0; sh "$REFSET" verify "$T/tamper" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] || fail "a tampered file verified ($rc)"
rm -rf "$T/tamper"; cp -R "$T/ref" "$T/tamper"; printf 'x\n' >"$T/tamper/extra.tsv"
rc=0; sh "$REFSET" verify "$T/tamper" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] || fail "an unlisted file verified ($rc)"
rm -rf "$T/tamper"; cp -R "$T/ref" "$T/tamper"; rm "$T/tamper/cluster-witnesses.json"
rc=0; sh "$REFSET" verify "$T/tamper" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] || fail "a missing file verified ($rc)"
# spec: scripts/objc-reference-set.sh header -- a builtin function the SDK catalog also declares is refused.
rm -rf "$T/tamper"; cp -R "$T/ref" "$T/tamper"
printf 'RefLog\t1\t1\t0\tdup\n' >>"$T/tamper/floor-functions-builtin.tsv"
old=$(grep -F '"name": "floor-functions-builtin.tsv"' "$T/ref/manifest.json")
new="    {\"name\": \"floor-functions-builtin.tsv\", \"sha256\": \"$(shasum -a 256 "$T/tamper/floor-functions-builtin.tsv" | cut -c1-64)\", \"rows\": $(($(wc -l <"$T/tamper/floor-functions-builtin.tsv") - 1))},"
awk -v o="$old" -v n="$new" '$0 == o { print n; next } { print }' "$T/ref/manifest.json" >"$T/tamper/manifest.json"
rc=0; sh "$REFSET" verify "$T/tamper" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep 'RefLog is in both' "$T/err" >/dev/null || fail "a builtin restating a declared function verified ($rc)"
rc=0; sh "$REFSET" verify "$T/missing" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] || fail "an absent reference verified ($rc)"
# spec: scripts/objc-reference-set.sh header -- verify holds image-dep rows to their form too, with the manifest's hashes and counts right.
rt_tamper() {  # $1 what $2 expected reason $3 sed over floor-runtime.tsv
  rm -rf "$T/tamper"; cp -R "$T/ref" "$T/tamper"
  sed "$3" "$T/ref/floor-runtime.tsv" >"$T/tamper/floor-runtime.tsv"
  cmp -s "$T/tamper/floor-runtime.tsv" "$T/ref/floor-runtime.tsv" && fail "tamper '$1' changed nothing"
  old=$(grep -F '"name": "floor-runtime.tsv"' "$T/ref/manifest.json")
  new="    {\"name\": \"floor-runtime.tsv\", \"sha256\": \"$(shasum -a 256 "$T/tamper/floor-runtime.tsv" | cut -c1-64)\", \"rows\": $(($(wc -l <"$T/tamper/floor-runtime.tsv") - 1))},"
  awk -v o="$old" -v n="$new" '$0 == o { print n; next } { print }' "$T/ref/manifest.json" >"$T/tamper/manifest.json"
  rc=0; sh "$REFSET" verify "$T/tamper" >"$T/out" 2>"$T/err" || rc=$?
  [ "$rc" = 4 ] && grep -F "$2" "$T/err" >/dev/null || fail "verify accepted $1 ($rc)"
}
rt_tamper 'an image-dep of an image not captured' 'image-dep of Nowhere, which is not an image of the capture' "s/^image-dep${TAB}Foundation${TAB}/image-dep${TAB}Nowhere${TAB}/"
rt_tamper 'an image-dep kind' 'not an image-dep row' "s/^\(image-dep${TAB}Foundation${TAB}.*${TAB}\)load${TAB}/\1lazy${TAB}/"
rt_tamper 'a schema-2 map without image-dep rows' 'a schema-2 capture without image-dep rows; recapture' "/^image-dep${TAB}/d"
rt_tamper 'image-dep rows in a schema-1 map' 'image-dep rows in a schema-1 capture' "1s/ 2\$/ 1/"

# spec: scripts/objc-reference-set.sh header -- reference/objc is exactly what build regenerates from the pinned inputs.
REF="$ROOT/reference/objc"
sh "$REFSET" verify --recipe "$RECIPE" "$REF" >"$T/out" 2>"$T/err" || fail 'the committed reference set does not verify against the committed recipe'
runtime_args=
[ ! -f "$REF/floor-runtime.tsv" ] || { mkdir "$T/committed-runtime"; cp "$REF/floor-runtime.tsv" "$REF/cluster-witnesses.json" "$T/committed-runtime/"; runtime_args="--runtime $T/committed-runtime"; }
# shellcheck disable=SC2086  # option list
build --output "$T/regen" --recipe "$RECIPE" $runtime_args
[ "$rc" = 0 ] || fail "regenerating the committed reference exits $rc"
for f in "$REF/"* "$T/regen/"*; do
  cmp -s "$REF/$(basename "$f")" "$T/regen/$(basename "$f")" || fail "regenerated $(basename "$f") differs from the committed one"
done
# spec: tools/objc-sdk-inventory.c header -- the committed set carries schema-2 signatures and the floor's
#       C prototypes, libobjc's among them: the 10.9 objc/message.h declares objc_msgSend variadic.
for s in floor newer; do
  [ "$(head -1 "$REF/$s-signatures.tsv")" = '# objc-signatures 2' ] || fail "the committed $s signatures are not schema 2"
done
grep -F '{"name": "floor-functions.tsv", ' "$REF/manifest.json" >/dev/null || fail 'the committed manifest does not list floor-functions.tsv'
awk -F '\t' '$1 == "objc_msgSend" && $2 == 2 && $3 == 1 && $4 == 0 {f = 1} END {exit !f}' "$REF/floor-functions.tsv" ||
  fail 'objc_msgSend is not catalogued as two GPRs, variadic, returning'
awk -F '\t' '$1 == "NSLog" && $2 == 1 && $3 == 1 && $4 == 0 {f = 1} END {exit !f}' "$REF/floor-functions.tsv" ||
  fail 'NSLog is not catalogued from Foundation'
sh "$REFSET" lookup "$REF" NSWorkspace - "$OPEN" >"$T/out" 2>"$T/err" || fail 'openURLs lookup failed'
grep -F "$(printf 'floor-sdk\tabsent\t')" "$T/out" >/dev/null || fail 'openURLs appears in the floor SDK'
grep -F "$(printf 'newer-sdk\tdeclared\tNSWorkspace\t10.10\t')" "$T/out" >/dev/null || fail 'openURLs is not cataloged as a 10.10 NSWorkspace method'
grep -E "^floor-runtime	(absent|not-captured)" "$T/out" >/dev/null || fail 'the floor runtime claims openURLs'
# spec: tools/objc-runtime-inventory.m header -- 10.9.5's NSURLSession factories, measured where +initialize puts them.
if [ -f "$REF/floor-runtime.tsv" ]; then
  sh "$REFSET" lookup "$REF" NSURLSessionConfiguration + defaultSessionConfiguration >"$T/out" 2>"$T/err" || fail 'defaultSessionConfiguration lookup failed'
  grep -F "$(printf 'floor-runtime\tresolves\t+__NSCFURLSessionConfiguration\tCFNetwork')" "$T/out" >/dev/null ||
    fail "the floor runtime does not answer +[NSURLSessionConfiguration defaultSessionConfiguration]: $(tr '\t' '|' <"$T/out")"
  sh "$REFSET" lookup "$REF" NSURLSession + sessionWithConfiguration:delegate:delegateQueue: >"$T/out" 2>"$T/err" || fail 'sessionWithConfiguration lookup failed'
  grep -F "$(printf 'floor-runtime\tresolves\t+__NSCFURLSession\tCFNetwork')" "$T/out" >/dev/null ||
    fail "the floor runtime does not answer +[NSURLSession sessionWithConfiguration:delegate:delegateQueue:]: $(tr '\t' '|' <"$T/out")"
fi
# spec: scripts/objc-reference-set.sh header, diff -- one line per change (ADDED, REMOVED or CHANGED, FILE, KEY, DETAIL),
#       sorted, then a summary per changed file; reordering alone reports nothing; a changed pin is one line.
printf '%s\n' \
  "CHANGED${TAB}floor-runtime.tsv${TAB}image AE${TAB}col5 AAAA -> BBBB" \
  "CHANGED${TAB}floor-sdk.tsv${TAB}method AppKit NSFormCell - setWidth: interface${TAB}v24@0:8d16 - - 0 AppKit/NSFormCell.h:35 | v24@0:8d16 10.8 - 0 AppKit/NSFormCell.h:52 -> v24@0:8d16 10.8 - 0 AppKit/NSFormCell.h:52 | v24@0:8d16 10.9 - 0 AppKit/NSFormCell.h:35" \
  "CHANGED${TAB}manifest.json${TAB}newer_sdk.archive${TAB}\"MacOSX11.2.sdk.tar.xz\" -> \"MacOSX11.3.sdk.tar.xz\"" \
  "CHANGED${TAB}manifest.json${TAB}newer_sdk.archive_sha256${TAB}\"aaaa\" -> \"bbbb\"" \
  "CHANGED${TAB}manifest.json${TAB}newer_sdk.reached_headers${TAB}+2 -0 headers" \
  "CHANGED${TAB}manifest.json${TAB}recipe${TAB}{\"name\": \"fixture\", \"sha256\": \"1111\"} -> {\"name\": \"fixture\", \"sha256\": \"2222\"}" \
  "REMOVED${TAB}newer-sdk.tsv${TAB}class - NSOld - - -${TAB}- 10.0 - 0 usr/include/old.h:5" \
  "CHANGED${TAB}newer-sdk.tsv${TAB}method AppKit NSBox - setTitle: interface${TAB}introduced 10.10 -> 10.11" \
  "ADDED${TAB}newer-sdk.tsv${TAB}method AppKit NSBox - title interface${TAB}@16@0:8 - - 0 AppKit/NSBox.h:21" \
  "CHANGED${TAB}newer-signatures.tsv${TAB}method CALayer + layer interface${TAB}col5 id -> instancetype" \
  "floor-runtime.tsv${TAB}+0${TAB}-0${TAB}~1" \
  "floor-sdk.tsv${TAB}+0${TAB}-0${TAB}~1" \
  "manifest.json${TAB}+0${TAB}-0${TAB}~4" \
  "newer-sdk.tsv${TAB}+1${TAB}-1${TAB}~1" \
  "newer-signatures.tsv${TAB}+0${TAB}-0${TAB}~1" >"$T/diff.want"
sh "$REFSET" diff "$FX/mapdiff-old" "$FX/mapdiff-new" >"$T/diff.out" 2>"$T/err" || fail 'diff of the fixture maps failed'
cmp -s "$T/diff.want" "$T/diff.out" || fail "diff of the fixture maps differs from the expected report: $(diff "$T/diff.want" "$T/diff.out" | tr '\t' '|' | head -8)"
sh "$REFSET" diff "$FX/mapdiff-new" "$FX/mapdiff-new" >"$T/diff.out" 2>"$T/err" || fail 'diff of a map with itself failed'
[ ! -s "$T/diff.out" ] || fail 'diff of a map with itself reported something'
sh "$REFSET" diff "$FX/mapdiff-new" >/dev/null 2>"$T/err" && fail 'diff with one directory was accepted'
sh "$REFSET" diff "$FX/mapdiff-new" "$T/no-such-set" >/dev/null 2>"$T/err" && fail 'diff against a missing set was accepted'
# spec: the committed reference set is its own baseline: a map differs from nothing in it.
sh "$REFSET" diff "$REF" "$REF" >"$T/diff.out" 2>"$T/err" || fail 'diff of the committed reference with itself failed'
[ ! -s "$T/diff.out" ] || fail 'diff of the committed reference with itself reported something'
echo "objc-reference-set: capture fixtures and refusals, builder identities/refusals, lookup and committed reference pass"
# platform: a path this host cannot exercise is reported, never counted as passed (exit 77 is SKIP).
if [ -n "$UNEXERCISED" ]; then
  echo "objc-reference-set: everything else passed, but NOT EXERCISED on this host: $UNEXERCISED" >&2
  exit 77
fi
passed=1
echo 'PASS: objc-reference-set-test.sh'
