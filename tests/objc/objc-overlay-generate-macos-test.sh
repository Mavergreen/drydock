#!/bin/sh
# platform: macOS-only -- makes and reads a disk image of an installer package, and runs a Mach-O libclang reader
# spec: scripts/objc-reference-set.sh header -- overlay makes an overlay from a recipe and a pinned installer,
#       overlay-verify makes it again, and each refuses what its recipe, installer, prelude or Headers leave unproven.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
export DRYDOCK_OBJC
FULL="$ROOT/reference/objc" REF="$ROOT/reference/objc"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-overlay-generate-test.XXXXXX")
T=$(CDPATH= cd -P -- "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: ${case:+$case: }$*" >&2; [ ! -f "$T/err" ] || tail -15 "$T/err" >&2; exit 1; }
PREFIX=${MAVERGREEN_OBJC_CLANG_PREFIX:-}
if [ -z "$PREFIX" ]; then
  case "$(uname -m)" in x86_64) short=clang22; flavor=native ;; arm64) short=clang22-cross; flavor=cross ;; *) exit 4 ;; esac
  version=$(tr -d '[:space:]' <"$ROOT/components/objc-reference-clang/version")
  PREFIX=$(sh "$SHIPYARD_SCRIPTS/fetch_product_pkg.sh" --asset "mavericks-clang-22-$flavor-$version.pkg" "$short" "$version" "${MAVERICKS_BUILD_ROOT:-${TMPDIR:-/tmp}/mm-build}/objc-reference-$short-$version")
fi
. "$HERE/lib/objc_overlay.sh"
. "$HERE/lib/objc_staged_scripts.sh"
case= TAB=$(printf '\t')
pass() { echo "PASS: $case"; case=; }
S="$T/stubs" MOCK=/System/Library/PrivateFrameworks/DrydockMock ROOTIMAGE=/System/Library/PrivateFrameworks/DrydockRootImage
FW=System/Library/Frameworks
cut_reference "$T/ref"; REF="$T/ref"

# A checkout's stage whose one component input is this test's own disk image.
REFSET="$(stage_objc_scripts "$T/staged")/objc-reference-set.sh"
rm "$T/staged/components" "$T/staged/tests/data"
mkdir "$T/staged/components" "$T/staged/components/fixture" "$T/staged/tests/data"
ln -s "$ROOT/components/objc-reference-clang" "$T/staged/components/objc-reference-clang"
: >"$T/staged/tests/data/verdict-inputs.tsv"
echo "Fixture-{VERSION}.dmg${TAB}file://$T/{VERSION}.dmg${TAB}fixture" >"$T/staged/tests/data/component-inputs.tsv"
export DRYDOCK_INPUT_CACHE="$T/cache"

# The payload: the overlay stubs at their install names, and Headers that need a prelude and define an empty macro.
overlay_stubs "$S"
echo 'int drydock_plain(void) { return 0; }' >"$T/plain.c"
overlay_dylib "$S/Plain" "$T/libplain.dylib" "$T/plain.c"
cp "$S/Plain" "$T/libplain.dylib"
overlay_dylib "$S/Mock" $MOCK "$OVFX/stub-rules.m" -DMOCK -Wl,-weak_library,"$S/DrydockNope" "$S/Plain" -framework Foundation -lobjc
overlay_dylib "$S/Root" $ROOTIMAGE "$OVFX/stub-rules.m" -DROOT -lobjc
P="$T/payload"
place() { mkdir -p "$P${2%/*}"; cp "$S/$1" "$P$2"; }
place WebKit "$WEBKIT"; place WebKitLegacy "$LEGACY"; place Mock $MOCK; place Root $ROOTIMAGE
ln -s DrydockMock "$P/System/Library/PrivateFrameworks/DrydockLink"
cp "$S/Mock" "$P/System/Library/PrivateFrameworks/DrydockMoved"
WK="$P/$FW/WebKit.framework"
ln -s A "$WK/Versions/Current"; ln -s Versions/Current/Headers "$WK/Headers"
mkdir "$WK/Versions/A/Headers"
cat >"$WK/Versions/A/Headers/WebKit.h" <<'EOF'
#import <WebKit/WKFoundation.h>
#import <WebKit/WKWebView.h>
EOF
cat >"$WK/Versions/A/Headers/WKFoundation.h" <<'EOF'
#define WK_API_UNAVAILABLE(...)
EOF
cat >"$WK/Versions/A/Headers/WKWebView.h" <<'EOF'
#import <AppKit/AppKit.h>
#import <WebKit/WKFoundation.h>
@interface WKWebView : NSView
- (BOOL)iosOnly WK_API_UNAVAILABLE(macos);
- (BOOL)notOnVision WK_API_UNAVAILABLE(visionos);
- (void)takeLater:(drydock_later_t)later;
@end
EOF
# framework NAME VERSION: a payload framework with Headers of that version, none in them yet.
framework() { mkdir -p "$P/$FW/$1.framework/Versions/$2/Headers"; ln -s "Versions/$2/Headers" "$P/$FW/$1.framework/Headers"; }
framework Bare A                # in no SDK
framework AppKit C              # without its umbrella header
framework CoreData B; : >"$P/$FW/CoreData.framework/Headers/CoreData.h"          # the SDK's is A
framework Carbon A; : >"$P/$FW/Carbon.framework/Headers/Carbon.h"
framework Foundation C; : >"$P/$FW/Foundation.framework/Headers/Foundation.h"; ln -s /etc/hosts "$P/$FW/Foundation.framework/Headers/Link.h"

# installer DMG PKG...: a disk image of one installer whose component packages all carry the payload, but for First.pkg,
# whose WKWebView.h is another, and newer (the later package's is the one that counts), and Third.pkg, whose WKWebView.h
# needs no prelude and whose WKFoundation.h empties API_UNAVAILABLE.
installer() {
  _dmg=$1; shift
  rm -rf "$T/pkg" "$T/disk"; mkdir "$T/pkg" "$T/disk"
  for _p in "$@"; do mkdir "$T/pkg/$_p"; cp "$T/payload.gz" "$T/pkg/$_p/Payload"; done
  cp "$T/first.gz" "$T/pkg/First.pkg/Payload"; cp "$T/third.gz" "$T/pkg/Third.pkg/Payload"
  (cd "$T/pkg" && xar -cf "$T/disk/Install Fixture.pkg" *) && hdiutil create -quiet -srcfolder "$T/disk" -fs HFS+ -format UDZO "$_dmg" || fail "cannot make $_dmg"
}
pin() { printf 'VERSION=%s\nSHA256=%s\n' "$1" "$(sha "$T/$1.dmg")" >"$T/staged/components/fixture/version"; }
pack() { (cd "$1" && find . | cpio -o --quiet -H odc | gzip -c >"$2") || fail 'cannot pack a payload'; }
pack "$P" "$T/payload.gz"
mkdir -p "$T/first/$FW/WebKit.framework/Versions/A/Headers"
echo '#error from First.pkg' >"$T/first/$FW/WebKit.framework/Versions/A/Headers/WKWebView.h"
touch -t 203001010000 "$T/first/$FW/WebKit.framework/Versions/A/Headers/WKWebView.h"
pack "$T/first" "$T/first.gz"
mkdir -p "$T/third/$FW/WebKit.framework/Versions/A/Headers"
grep -v later "$WK/Versions/A/Headers/WKWebView.h" >"$T/third/$FW/WebKit.framework/Versions/A/Headers/WKWebView.h"
cat >"$T/third/$FW/WebKit.framework/Versions/A/Headers/WKFoundation.h" <<'EOF'
#define WK_API_UNAVAILABLE(...)
#undef API_UNAVAILABLE
#define API_UNAVAILABLE(...)
EOF
pack "$T/third" "$T/third.gz"
installer "$T/1.0.dmg" First.pkg Second.pkg Third.pkg
pin 1.0

mkdir "$T/recipes" "$T/tmp"
cat >"$T/recipes/good.recipe" <<EOF
# a comment
name fixture-1.0
input Fixture-1.0.dmg
package First.pkg
package Second.pkg
image $WEBKIT
image $LEGACY
image $MOCK
image $ROOTIMAGE
floor-added $T/libplain.dylib $(sha "$T/libplain.dylib")
weak-absent $NOPE
root-exception DrydockRoot
headers $FW/WebKit.framework
parse-sdk-arch arm64
parse-target x86_64-apple-macos10.9
prelude prelude.h
unavailable-macro WebKit/WKFoundation.h WK_API_UNAVAILABLE
EOF
cat >"$T/recipes/prelude.h" <<'EOF'
// what the parse SDK lacks
#import <Foundation/Foundation.h>
@protocol DrydockLater <NSObject>
@end
typedef id<DrydockLater> drydock_later_t;
EOF

# make COMMAND RECIPE ARGS...: rc, $T/out and $T/err; whatever it does, it leaves nothing mounted or in its TMPDIR.
make() {
  _cmd=$1 _recipe=$2; shift 2
  rc=0
  TMPDIR="$T/tmp" MAVERICKS_BUILD_ROOT="$T/build" sh "$REFSET" "$_cmd" --recipe "$_recipe" --clang-prefix "$PREFIX" --references "$REF" "$@" >"$T/out" 2>"$T/err" || rc=$?
  ! mount | grep -F "$T/" >&2 || fail 'it left a disk image mounted'
  [ -z "$(ls -A "$T/tmp")" ] || fail "it left $(ls -A "$T/tmp") behind"
}
# refused CASE RECIPE FRAGMENT: exit 4, saying so, with nothing written.
refused() {
  case=$1
  make overlay "$2" --output "$T/o/fixture-1.0"
  [ "$rc" = 4 ] || fail "exit $rc, want 4"
  grep -F -- "$3" "$T/err" >/dev/null || fail "does not say '$3'"
  [ -z "$(ls -A "$T/o")" ] || fail "it left $(ls -A "$T/o")"
  pass
}
mkdir "$T/o"
# recipe SED: the good recipe, edited, as $T/recipes/bad.recipe.
recipe() { sed "$1" "$T/recipes/good.recipe" >"$T/recipes/bad.recipe"; ! cmp -s "$T/recipes/bad.recipe" "$T/recipes/good.recipe" || fail 'the recipe is unchanged'; }
bad() { case=$1; recipe "$2"; refused "$1" "$T/recipes/bad.recipe" "$3"; }
prelude() { cp "$T/recipes/good.recipe" "$T/recipes/bad.recipe"; sed 's/^prelude .*/prelude bad.h/' "$T/recipes/good.recipe" >"$T/recipes/bad.recipe"
  { cat "$T/recipes/prelude.h"; printf '%b\n' "$2"; } >"$T/recipes/bad.h"; refused "prelude $1" "$T/recipes/bad.recipe" 'refusing prelude'; }

for k in name input package image headers parse-sdk-arch parse-target; do bad "recipe_missing_$k" "/^$k /d" "missing $k"; done
for k in 'name x' 'input x' 'parse-sdk-arch x86_64' 'parse-target x86_64-apple-macos10.10' 'prelude other.h' 'unavailable-macro X/X.h X'; do
  bad "recipe_twice_${k%% *}" "/^${k%% *} /{p;s|.*|$k|;}" "repeated ${k%% *}"
done
bad recipe_repeated_image "\\|^image $LEGACY|p" "repeated image $LEGACY"
bad recipe_reference_key 's/^# a comment/floor-os 10.9.5/' 'unknown key floor-os'
bad recipe_short_sha 's/^\(floor-added .*\)./\1/' 'unexpected value: floor-added'
bad recipe_dots "s|^weak-absent .*|weak-absent /usr/../x|" 'unexpected value: weak-absent'
bad recipe_dots_last "s|^floor-added [^ ]*|floor-added /usr/lib/..|" 'unexpected value: floor-added'
bad recipe_prelude_elsewhere 's|^prelude .*|prelude ../prelude.h|' 'unexpected value: prelude'
bad recipe_macro_alone 's/^unavailable-macro .*/unavailable-macro WK_API_UNAVAILABLE/' 'unexpected value: unavailable-macro'
case=reference_recipe_overlay_key
{ cat "$ROOT/reference/objc-recipes/mavericks-10.9.recipe"; echo 'prelude prelude.h'; } >"$T/recipes/bad.recipe"
rc=0; sh "$REFSET" verify --recipe "$T/recipes/bad.recipe" "$FULL" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F 'unknown key prelude' "$T/err" >/dev/null || fail "exit $rc"
pass

prelude define '#define X 1'
prelude undef '#undef X'
prelude spaced ' \t# define X 1'
prelude digraph '%:define X 1'
prelude trigraph '??=define X 1'
prelude joined '%\\\\\n:define X 1'
prelude commented '/**/#define X 1'
prelude pragma '_Pragma("once")'
prelude directive '#pragma pop_macro("X")'
prelude quoted '#import "x.h"'
prelude trailing '#import <Foundation/Foundation.h> /*'
bad prelude_missing 's/^prelude .*/prelude none.h/' 'unreadable prelude'

bad other_name 's/^name .*/name fixture-2.0/' "an overlay's directory has its name"
bad other_input 's/^input .*/input Fixture-2.0.dmg/' 'no pinned input Fixture-2.0.dmg'
bad floor_added_changed "s/^\\(floor-added .*\\) .*/\\1 $(sha "$T/plain.c")/" "is not the recipe's: its SHA-256 is"
bad floor_added_absent "s|^floor-added [^ ]*|floor-added $T/none.dylib|" "this host has no $T/none.dylib"
bad package_absent 's/^package Second.pkg/package Fourth.pkg/' 'has no package Fourth.pkg'
bad image_absent "s|^image $MOCK|&X|" "the payload has no image ${MOCK}X"
bad image_link "s|^image $MOCK|image ${MOCK%Mock}Link|" "the payload has no image ${MOCK%Mock}Link"
bad image_through_link "s|^image $WEBKIT|image ${WEBKIT%A/WebKit}Current/WebKit|" "the payload has no image ${WEBKIT%A/WebKit}Current/WebKit"
bad image_other_name "s|^image $MOCK|image ${MOCK%Mock}Moved|" 'the images are not the ones the recipe names'
bad facts_refused '/^weak-absent /d' "$NOPE"
bad root_exception_unnamed '/^root-exception /d' DrydockRoot
bad headers_absent "s|^headers .*|headers $FW/JavaScriptCore.framework|;/^unavailable-macro/d" "the payload has no $FW/JavaScriptCore.framework/Headers"
bad headers_not_in_sdk "s|^headers .*|headers $FW/Bare.framework|;/^unavailable-macro/d" "the parse SDK has no $FW/Bare.framework/Headers"
bad headers_no_umbrella "s|^headers .*|headers $FW/AppKit.framework|;/^unavailable-macro/d" 'the payload has no umbrella header'
bad headers_other_version "s|^headers .*|headers $FW/CoreData.framework|;/^unavailable-macro/d" "$FW/CoreData.framework/Headers is "
bad headers_link "s|^headers .*|headers $FW/Foundation.framework|;/^unavailable-macro/d" 'holds something that is neither a file nor a directory'
bad headers_declare_nothing "s|^headers .*|headers $FW/Carbon.framework|;/^unavailable-macro/d" 'the Headers declare nothing'
bad macro_elsewhere 's|^unavailable-macro .*|unavailable-macro AppKit/NSView.h WK_API_UNAVAILABLE|' '<AppKit/NSView.h> is in no headers framework'
bad macro_undefined 's|^unavailable-macro .*|unavailable-macro WebKit/WKFoundation.h WK_OTHER|' '<WebKit/WKFoundation.h> does not define WK_OTHER'
bad macro_defined_before 's|^unavailable-macro .*|unavailable-macro WebKit/WKFoundation.h API_AVAILABLE|' 'API_AVAILABLE is defined before <WebKit/WKFoundation.h>'
bad macro_sdk_empty '/^package First/d;/^package Second/{p;s/Second/Third/;}' "the SDK's API_UNAVAILABLE is empty"
bad parse_error '/^prelude /d' 'Headers/WKWebView.h: expected a type'

case=two_installers
cp "$T/staged/components/fixture/version" "$T/version"
installer "$T/two.dmg" First.pkg Second.pkg Third.pkg
cp "$T/disk/Install Fixture.pkg" "$T/disk/Other.pkg"; rm "$T/two.dmg"
hdiutil create -quiet -srcfolder "$T/disk" -fs HFS+ -format UDZO "$T/two.dmg"
pin two; recipe 's/^input .*/input Fixture-two.dmg/'
refused two_installers "$T/recipes/bad.recipe" 'does not hold one installer package'
case=other_bytes
pin two; sed 's/^VERSION=.*/VERSION=1.0/' "$T/staged/components/fixture/version" >"$T/swap"; cp "$T/swap" "$T/staged/components/fixture/version"
refused other_bytes "$T/recipes/good.recipe" 'cannot fetch Fixture-1.0.dmg'
cp "$T/version" "$T/staged/components/fixture/version"

case=good
make overlay "$T/recipes/good.recipe" --output "$T/fixture-1.0"
[ "$rc" = 0 ] || fail "exit $rc"
O="$T/fixture-1.0"
[ "$(ls -A "$O" | tr '\n' ' ')" = 'manifest.json overlay-signatures.tsv public.tsv runtime.tsv ' ] || fail "it wrote $(ls -A "$O")"
[ -z "$(find "$O" ! -perm -044)" ] || fail "not everyone can read $(find "$O" ! -perm -044)"
pass
case=good_public
# public NAME UNAVAILABLE: WKWebView's one row for it, unavailable or not.
public() { [ "$(awk -F'\t' -v n="$1" '$1 == "method" && $3 == "WKWebView" && $5 == n { print $9 }' "$O/public.tsv")" = "$2" ] || fail "public.tsv: $1's column 9 is not $2"; }
public iosOnly 1; public notOnVision 0; public takeLater: 0
[ "$(cut -f1 "$O/public.tsv" | sort | uniq -c | tr -s ' \n' ' ')" = ' 1 class 3 method ' ] || fail "public.tsv has rows of other Headers: $(cut -f1,3 "$O/public.tsv" | sort | uniq -c | head)"
[ "$(head -1 "$O/overlay-signatures.tsv")" = '# objc-signatures 2' ] && [ "$(wc -l <"$O/overlay-signatures.tsv" | tr -d ' ')" = 4 ] || fail 'overlay-signatures.tsv is not its header and three rows'
pass
case=good_manifest
says() { tr -d '\n' <"$O/manifest.json" | tr -s ' ' | grep -F -- "$1" >/dev/null || fail "the manifest lacks $1"; }
says '"name": "fixture-1.0"'; says "\"floor_manifest_sha256\": \"$(sha "$REF/manifest.json")\""
says "\"url\": \"file://$T/1.0.dmg\", \"sha256\": \"$(sha "$T/1.0.dmg")\", \"bytes\": $(wc -c <"$T/1.0.dmg" | tr -d ' '), \"packages\": [\"First.pkg\", \"Second.pkg\"]"
says "\"replaces\": \"WebKit\", \"origin\": \"payload\"}"
says "\"replaces\": null, \"origin\": \"floor-added\", \"file_sha256\": \"$(sha "$T/libplain.dylib")\"}"
says "\"weak_absent\": [\"$NOPE\"], \"root_exceptions\": [\"DrydockRoot\"], \"omitted\": [\"category "
says "\"prelude\": {\"name\": \"prelude.h\", \"sha256\": \"$(sha "$T/recipes/prelude.h")\"}, \"unavailable_macro\": {\"header\": \"WebKit/WKFoundation.h\", \"macro\": \"WK_API_UNAVAILABLE\"}"
says "\"headers\": [\"$FW/WebKit.framework/Versions/A/Headers/WebKit.h\"]"
cat "$O"/* | grep -vF -e "file://$T/1.0.dmg" -e "$T/libplain.dylib" >"$T/plainly"
! grep -F -e "$T" -e "$(id -un)" -e "$HOME" "$T/plainly" >&2 || fail 'a host path or user name is in it'
pass
case=good_loads
mkdir -p "$T/root/bin"; cp "$HERE/parity/root/bin/classify" "$T/root/bin/"
analyze "$T/root/bin/classify" inventory --overlay "$O"
[ "$rc" = 0 ] && grep -F "\"manifest_sha256\": \"$(sha "$O/manifest.json")\"" "$T/report" >/dev/null || fail "analyze --overlay: exit $rc"
pass

case=good_without_prelude_or_macro
recipe '/^package First/d;/^package Second/{p;s/Second/Third/;};/^prelude /d;/^unavailable-macro /d'
mkdir "$T/without"
make overlay "$T/recipes/bad.recipe" --output "$T/without/fixture-1.0"
[ "$rc" = 0 ] || fail "exit $rc"
O="$T/without/fixture-1.0"; public iosOnly 0
says '"packages": ["Second.pkg", "Third.pkg"]'; says '"prelude": null, "unavailable_macro": null }'
analyze "$T/root/bin/classify" inventory --overlay "$O"; [ "$rc" = 0 ] || fail "analyze --overlay: exit $rc"
O="$T/fixture-1.0"
pass

case=verify_same; make overlay-verify "$T/recipes/good.recipe" "$O"; [ "$rc" = 0 ] || fail "exit $rc: $(head "$T/out")"; pass
case=verify_differs
mkdir "$T/changed"; cp -R "$O" "$T/changed/"
sed 's/iosOnly/iosOnlz/' "$O/public.tsv" >"$T/changed/fixture-1.0/public.tsv"
make overlay-verify "$T/recipes/good.recipe" "$T/changed/fixture-1.0"
[ "$rc" = 1 ] && grep iosOnlz "$T/out" >/dev/null || fail "exit $rc, want 1 and the difference"
pass
case=existing_output; make overlay "$T/recipes/good.recipe" --output "$O"; [ "$rc" = 4 ] && grep -F 'refusing an existing destination' "$T/err" >/dev/null || fail "exit $rc"; pass
passed=1
echo 'PASS: objc-overlay-generate-macos-test.sh'
