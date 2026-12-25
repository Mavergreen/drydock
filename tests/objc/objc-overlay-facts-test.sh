#!/bin/sh
# platform: host-agnostic -- links x86_64 stub dylibs against the pinned 10.9 SDK
# spec: src/objc/overlay.h -- the runtime rows overlay-facts derives from a set of images' metadata, and every image,
#       dependency, class symbol or root it refuses instead of guessing about.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
REF="$ROOT/reference/objc"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-overlay-facts-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/err" ] || tail -5 "$T/err" >&2; exit 1; }
. "$HERE/lib/objc_overlay.sh"
TAB=$(printf '\t')
L=/System/Library/PrivateFrameworks   # install names no floor image has, below
APPKIT=/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit
FOUNDATION=/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
S="$T/stubs"

# facts OUT ARGS...: rc, $T/err and $T/OUT.
facts() { out=$1; shift; rc=0; "$DRYDOCK_OBJC" overlay-facts --references "$REF" "$@" --output "$T/$out" 2>"$T/err" || rc=$?; }
ok() { facts "$@"; [ "$rc" = 0 ] || fail "$1: exit $rc, want 0"; }
refused() {  # refused NAME CODE FRAGMENT ARGS...
  _name=$1 _code=$2 _frag=$3; shift 3
  facts "refused-$_name" "$@"
  [ "$rc" = 4 ] || fail "$_name: exit $rc, want 4"
  grep -F ": $_code: " "$T/err" | grep -F -- "$_frag" >/dev/null || fail "$_name: no $_code naming '$_frag'"
  [ ! -e "$T/refused-$_name" ] || fail "$_name: a refused run wrote its output"
}
# row OUT/FILE FIELD...: exactly one such line, its fields TAB-separated.
row() { _f=$1; shift; _r=$(printf '%s\t' "$@"); [ "$(grep -cxF -- "${_r%"$TAB"}" "$T/$_f")" = 1 ] || fail "$_f: not one row '$*'"; }
norow() { ! grep -F -- "$2" "$T/$1" >/dev/null || fail "$1: has $2: $(grep -F -- "$2" "$T/$1" | head -3)"; }
rules() { _o=$1 _i=$2; shift 2; overlay_dylib "$S/$_o" "$_i" "$OVFX/stub-rules.m" "$@" -lobjc; }
uuid() { "$OTOOL" -l "$1" | awk '$1 == "uuid" { print $2; exit }'; }
sha() { shasum -a 256 "$1" | cut -c1-64; }

overlay_stubs "$S"

ok webkit --image "$S/WebKit" --image "$S/WebKitLegacy"
R=webkit/runtime.tsv
[ "$(head -1 "$T/$R")" = '# objc-overlay-runtime 1' ] || fail 'facts_rows: header'
row "$R" image WebKit - "$WEBKIT" "$(uuid "$S/WebKit")" required unsigned
row "$R" image WebKitLegacy - "$LEGACY" "$(uuid "$S/WebKitLegacy")" required unsigned
row "$R" image-dep WebKit - "$LEGACY" reexport - -
row "$R" image-dep WebKit - "$APPKIT" load - -
row "$R" class WKWebView - NSView NSObject WebKit -
row "$R" method WKWebView - _close v16@0:8 WebKit active
row "$R" method WKWebsiteDataStore + dataStoreForIdentifier: @24@0:8@16 WebKit active
[ "$(sed 1d "$T/$R" | awk -F'\t' 'NF != 7' | wc -l)" -eq 0 ] || fail 'facts_rows: a row without seven columns'
echo 'PASS: facts_rows'

row webkit/images.tsv WebKit "$WEBKIT" "$(uuid "$S/WebKit")" "$(sha "$S/WebKit")" WebKit payload
row webkit/images.tsv WebKitLegacy "$LEGACY" "$(uuid "$S/WebKitLegacy")" "$(sha "$S/WebKitLegacy")" - payload
[ "$(wc -l <"$T/webkit/images.tsv")" -eq 2 ] || fail 'facts_replaces: images.tsv is not one row per image'
[ -f "$T/webkit/omitted.tsv" ] && [ ! -s "$T/webkit/omitted.tsv" ] || fail 'facts_replaces: omitted.tsv is not empty'
echo 'PASS: facts_replaces'

row "$R" method NSAttributedString - _wk_dup @16@0:8 WebKit collides
row "$R" method NSAttributedString - _wk_dup @16@0:8 WebKitLegacy collides
echo 'PASS: facts_collides'

awk -F'\t' '$1 == "check" && $2 == "root-selector" && $5 == "reviewed" { print $4 }' "$REF/floor-runtime.tsv" >"$T/roots"
[ -s "$T/roots" ] || fail 'facts_witness: the floor names no root selector'
while read -r sel; do
  for kind in + -; do
    want=$(awk -F'\t' -v k="$kind" -v s="$sel" '$1 == "witness" && $2 == "NSView" && $3 == k && $4 == s { print $5 "\t" $6 }' "$REF/floor-runtime.tsv")
    got=$(awk -F'\t' -v k="$kind" -v s="$sel" '$1 == "witness" && $2 == "WKWebView" && $3 == k && $4 == s && $7 == "WebKit" { print $5 "\t" $6 }' "$T/$R")
    [ -n "$want" ] && [ "$got" = "$want" ] || fail "facts_witness: $kind$sel is '$got', NSView's is '$want'"
  done
done <"$T/roots"
echo 'PASS: facts_witness'

refused facts_missing_dep overlay-dependency-missing "$NOPE" --image "$S/Orphan"
echo 'PASS: facts_missing_dep'

ok again --image "$S/WebKitLegacy" --image "$S/WebKit"
for f in runtime.tsv images.tsv omitted.tsv; do cmp "$T/webkit/$f" "$T/again/$f" || fail "facts_sorted_stable: $f"; done
for f in runtime.tsv images.tsv; do
  sed '/^#/d' "$T/webkit/$f" >"$T/rows"; LC_ALL=C sort -cu "$T/rows" || fail "facts_sorted_stable: $f is not sorted and unique"
done
echo 'PASS: facts_sorted_stable'

facts nothing; [ "$rc" = 2 ] || fail "facts_usage: exit $rc with no --image, want 2"
mkdir "$T/there"
facts there --image "$S/WebKitLegacy"; [ "$rc" = 2 ] || fail "facts_usage: exit $rc with an existing --output, want 2"
facts nowhere/x --image "$S/WebKitLegacy"; [ "$rc" = 2 ] || fail "facts_usage: exit $rc with no directory for --output, want 2"
facts dup --image "$S/WebKitLegacy" --root-exception X --root-exception X; [ "$rc" = 2 ] || fail "facts_usage: exit $rc for a repeated --root-exception, want 2"
facts dup --image "$S/WebKitLegacy" --references "$REF"; [ "$rc" = 2 ] || fail "facts_usage: exit $rc for a repeated --references, want 2"
rc=0; "$DRYDOCK_OBJC" analyze overlay-facts --references "$REF" --image "$S/WebKitLegacy" --output "$T/analyze" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] && grep '^usage: drydock-objc' "$T/err" >/dev/null && [ ! -e "$T/analyze" ] || fail "facts_usage: analyze let the mode word through (exit $rc)"
sed -n '/^\.SH SYNOPSIS/,/^\.SH DESCRIPTION/p' "$ROOT/man/drydock-objc.1" | grep -F 'drydock\-objc overlay\-facts' >/dev/null || fail 'facts_usage: not in the man page synopsis'
echo 'PASS: facts_usage'

# The floor cut to the classes the stubs below reach and those the manifest names, and what depends on them unchanged:
# reading all of it is most of an overlay-facts run.
FULL=$REF REF="$T/cut"
mkdir "$REF"; cp "$FULL"/* "$REF/"
awk -F'"' '{ for (i = 2; i < NF; i += 2) { split($i, w, " "); print w[1] } }' "$FULL/manifest.json" >"$T/named"
printf '%s\n' NSObject NSProxy NSView NSResponder NSString NSAttributedString >>"$T/named"
rehash() { sed "s|\(\"name\": \"floor-runtime.tsv\", \"sha256\": \"\)[0-9a-f]*|\1$(sha "$1/floor-runtime.tsv")|" "$FULL/manifest.json" >"$1/manifest.json"; }
awk -F'\t' 'NR == FNR { keep[$1] = 1; next } $1 !~ /^(class|method|witness)$/ || $2 in keep' "$T/named" "$FULL/floor-runtime.tsv" >"$REF/floor-runtime.tsv"
rehash "$REF"
ok cutweb --image "$S/WebKit" --image "$S/WebKitLegacy"
diff -r "$T/webkit" "$T/cutweb" >/dev/null || fail 'cut_reference: the cut floor gives other facts than the whole one'
echo 'PASS: cut_reference'

# ---- class symbols: a polyfill re-exports AppKit and exports DrydockBar for a class the runtime calls by another name
bar='-Wl,-alias,_OBJC_CLASS_$_WKPolyfillPriv_DrydockBar,_OBJC_CLASS_$_DrydockBar'
metabar='-Wl,-alias,_OBJC_METACLASS_$_WKPolyfillPriv_DrydockBar,_OBJC_METACLASS_$_DrydockBar'
NID=-Wl,-no_implicit_dylibs
rules Poly $L/DrydockPoly -DRENAMED=DrydockBar -DPREFIX=WKPolyfillPriv "$bar" "$metabar" -Wl,-reexport_framework,AppKit -framework Foundation
rules User $L/DrydockUser -DUSES_BAR -DUSES_VIEW $NID "$S/Poly"
"$NM" -m "$S/User" | grep -E '_OBJC_CLASS_\$_NSView \(from .*DrydockPoly\)' >/dev/null || fail "reexported_class: NSView is not bound to the polyfill: $("$NM" -m "$S/User" | grep NSView)"
ok poly --image "$S/User" --image "$S/Poly"
row poly/runtime.tsv class UsesView - NSView NSObject DrydockUser -
row poly/runtime.tsv method NSView - onView v16@0:8 DrydockUser active
row poly/runtime.tsv witness UsesView - release -NSObject libobjc.A.dylib DrydockUser
echo 'PASS: reexported_class'
row poly/runtime.tsv class WKPolyfillPriv_DrydockBar - NSObject NSObject DrydockPoly -
row poly/runtime.tsv class UsesBar - WKPolyfillPriv_DrydockBar NSObject DrydockUser -
row poly/runtime.tsv method WKPolyfillPriv_DrydockBar - onBar v16@0:8 DrydockUser active
norow poly/runtime.tsv "${TAB}DrydockBar$TAB"
echo 'PASS: renamed_class'

# The rename hides a floor class the exporter also re-exports: directly, through a floor umbrella, through another image.
alias_view() { printf '%s\n' "-Wl,-alias,_OBJC_CLASS_\$_WKPolyfillPriv_NSView,_OBJC_CLASS_\$_NSView"; }
hide() { _o=$1; shift; rules "$_o" "$L/Drydock$_o" -DRENAMED=NSView -DPREFIX=WKPolyfillPriv "$(alias_view)" -framework Foundation "$@"; }
hide HideDirect -Wl,-reexport_framework,AppKit
hide HideCocoa -Wl,-reexport_framework,Cocoa
hide HideOther -Wl,-reexport_library,"$S/Poly"
hide HideNone -framework AppKit
refused symbol_alias overlay-symbol-alias NSView --image "$S/HideDirect"
refused symbol_alias_umbrella overlay-symbol-alias NSView --image "$S/HideCocoa"
refused symbol_alias_through_image overlay-symbol-alias NSView --image "$S/HideOther" --image "$S/Poly"
ok hidenone --image "$S/HideNone"
row hidenone/runtime.tsv class WKPolyfillPriv_NSView - NSObject NSObject DrydockHideNone -
echo 'PASS: symbol_alias'

# ld64.lld finds a re-exported library by its install name alone, so UserTwo links against a stand-in for Umbrella.
two() { rules "$2" "$L/Drydock$2" -DRENAMED=DrydockBar -DPREFIX="$1" "-Wl,-alias,_OBJC_CLASS_\$_$1_DrydockBar,_OBJC_CLASS_\$_DrydockBar" \
  "-Wl,-alias,_OBJC_METACLASS_\$_$1_DrydockBar,_OBJC_METACLASS_\$_DrydockBar" -framework Foundation; }
two A TwoA; two B TwoB; two C Umbrella
rules UserTwo $L/DrydockUserTwo -DUSES_BAR "$S/Umbrella" -framework Foundation
rules Umbrella $L/DrydockUmbrella -Wl,-reexport_library,"$S/TwoA" -Wl,-reexport_library,"$S/TwoB" -framework Foundation
refused two_suppliers overlay-root-unknown 'different classes' --image "$S/UserTwo" --image "$S/Umbrella" --image "$S/TwoA" --image "$S/TwoB"
echo 'PASS: two_suppliers'

# reexports FILE COUNT INSTALL: COUNT more re-exports of INSTALL in FILE, which was linked with $PAD.
# platform: ld64.lld writes neither a cycle nor a repeat, so they go into the header's padding.
PAD=-Wl,-headerpad,0x8000
reexports() {
  perl -e '($f, $n, $p) = @ARGV; open F, "+<", $f or die; binmode F; read F, $h, 32; ($c, $z) = unpack "x16 V2", $h;
    $p .= "\0" x (8 - length($p) % 8); $lc = pack("V6", 0x8000001f, 24 + length $p, 24, 0, 0, 0) . $p; $new = $lc x $n;
    seek F, 32 + $z, 0; read F, $was, length $new; $was =~ /^\0+\z/ && length $was == length $new or die "no room";
    seek F, 32 + $z, 0; print F $new; seek F, 16, 0; print F pack "V2", $c + $n, $z + length $new; close F or die' "$@" ||
    fail "reexports $1: no $2 commands"
  [ "$("$OTOOL" -l "$1" | grep -cF "name $3 (")" -ge "$2" ] || fail "reexports $1: they do not read back"
}
# NSView is looked up in Loop, which lacks it, and DrydockBar behind it: both lookups go round.
rules LoopLinked $L/DrydockLoop -Wl,-reexport_framework,AppKit -framework Foundation
rules UserLoop $L/DrydockUserLoop -DUSES_VIEW $NID "$S/LoopLinked"
rules Loop $L/DrydockLoop -DRENAMED=DrydockBar -DPREFIX=WKPolyfillPriv "$bar" "$metabar" $PAD -framework Foundation
reexports "$S/Loop" 300 $L/DrydockLoop
ok loop --image "$S/Loop"
row loop/runtime.tsv class WKPolyfillPriv_DrydockBar - NSObject NSObject DrydockLoop -
refused loop_lookup overlay-root-unknown 'no image it reaches supplies' --image "$S/UserLoop" --image "$S/Loop"
rules Loop $L/DrydockLoop -DRENAMED=DrydockBar -DPREFIX=WKPolyfillPriv "$bar" "$metabar" $PAD -framework Foundation
rules Back $L/DrydockBack $PAD -Wl,-reexport_framework,AppKit -framework Foundation
reexports "$S/Loop" 1 $L/DrydockBack; reexports "$S/Back" 1 $L/DrydockLoop
ok cycle --image "$S/UserLoop" --image "$S/Loop" --image "$S/Back"
row cycle/runtime.tsv class UsesView - NSView NSObject DrydockUserLoop -
row cycle/runtime.tsv class WKPolyfillPriv_DrydockBar - NSObject NSObject DrydockLoop -
echo 'PASS: reexport_cycles'

# A reference a floor image cannot answer, though the image itself is on the floor.
rules Ghost "$FOUNDATION" -DGHOST -framework CoreFoundation
rules UserGhost $L/DrydockUserGhost -DUSES_GHOST "$S/Ghost" -framework CoreFoundation
rules CatGhost $L/DrydockCatGhost -DUSES_GHOST -DGHOST_CATEGORY "$S/Ghost" -framework CoreFoundation
refused unknown_superclass overlay-root-unknown DrydockGhost --image "$S/UserGhost"
refused unknown_target overlay-root-unknown DrydockGhost --image "$S/CatGhost"
rules Flat $L/DrydockFlat -DUSES_VIEW -Wl,-undefined,dynamic_lookup
refused flat_lookup overlay-root-unknown NSView --image "$S/Flat"
echo 'PASS: unknown_class'

# A floor whose NSView answers -release from the WebKit an overlay replaces: what WKWebView inherits is then unknown.
mkdir "$T/ref"; cp "$REF"/* "$T/ref/"
awk -F'\t' 'BEGIN { OFS = "\t" } $1 == "witness" && $2 == "NSView" && $3 == "-" && $4 == "release" { $6 = "WebKit" } { print }' \
  "$REF/floor-runtime.tsv" >"$T/ref/floor-runtime.tsv"
rehash "$T/ref"
rc=0; "$DRYDOCK_OBJC" overlay-facts --references "$T/ref" --image "$S/WebKit" --image "$S/WebKitLegacy" --output "$T/refused" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] && grep -F ': overlay-witness: WKWebView inherits -NSView release from WebKit' "$T/err" >/dev/null && [ ! -e "$T/refused" ] ||
  fail "witness_replaced: exit $rc, want 4 with overlay-witness"
rm -r "$T/ref"
rules FloorRoot $L/DrydockFloorRoot -DFLOOR_ROOT -framework Foundation
refused witness_category overlay-witness '-[NSString description]' --image "$S/FloorRoot"
echo 'PASS: witness_replaced'

# ---- a weak library 10.9 lacks: its classes cannot be, nor what derives from or extends them
rules Mock $L/DrydockMock -DMOCK -Wl,-weak_library,"$S/DrydockNope" -framework Foundation
refused weak_unnamed overlay-dependency-missing "$NOPE" --image "$S/Mock"
ok mock --image "$S/Mock" --weak-absent "$NOPE"
row mock/runtime.tsv image-dep DrydockMock - "$NOPE" weak-absent - -
row mock/runtime.tsv method MockFree - mockFree v16@0:8 DrydockMock active
for gone in MockCard MockKid NopeCard onNope onMock; do norow mock/runtime.tsv "$gone"; done
echo 'PASS: weak_absent'
row mock/omitted.tsv class MockCard NopeCard DrydockMock
row mock/omitted.tsv class MockKid MockCard DrydockMock
row mock/omitted.tsv category OnNope NopeCard DrydockMock
row mock/omitted.tsv category OnMock MockCard DrydockMock
[ "$(wc -l <"$T/mock/omitted.tsv")" -eq 4 ] || fail 'omitted: not exactly the two classes and two categories'
echo 'PASS: omitted'
refused weak_absent_floor overlay-weak-absent 'a floor image' --image "$S/WebKitLegacy" --weak-absent "$FOUNDATION"
refused weak_absent_replaced overlay-weak-absent "$WEBKIT" --image "$S/WebKitLegacy" --weak-absent "$WEBKIT"
refused weak_absent_overlay overlay-weak-absent 'an overlay image' --image "$S/Mock" --image "$S/DrydockNope" --weak-absent "$NOPE"
refused weak_absent_loaded overlay-weak-absent DrydockOrphan --image "$S/Orphan" --image "$S/Mock" --weak-absent "$NOPE"
refused weak_absent_unused overlay-weak-absent 'no overlay image loads it' --image "$S/WebKitLegacy" --weak-absent "$NOPE"
echo 'PASS: weak_absent_refusals'

# ---- a stock library the floor capture lacks
echo 'int drydock_plain(void) { return 1; }' >"$T/plain.c"
overlay_dylib "$S/Plain" /usr/lib/libdrydockplain.dylib "$T/plain.c"
ok added --image "$S/WebKitLegacy" --floor-added "$S/Plain"
row added/runtime.tsv image libdrydockplain.dylib - /usr/lib/libdrydockplain.dylib "$(uuid "$S/Plain")" required anchor-apple
row added/images.tsv libdrydockplain.dylib /usr/lib/libdrydockplain.dylib "$(uuid "$S/Plain")" "$(sha "$S/Plain")" - floor-added
rules ObjcPlain /usr/lib/libdrydockobjc.dylib -framework Foundation
"$OTOOL" -l "$S/ObjcPlain" | grep '__objc_classlist' >/dev/null && fail 'floor_added: the fixture has a class; it is meant to have only __objc_imageinfo'
refused floor_added_objc overlay-floor-added __objc_imageinfo --image "$S/WebKitLegacy" --floor-added "$S/ObjcPlain"
overlay_dylib "$S/PlainAppKit" "$APPKIT" "$T/plain.c"
refused floor_added_known overlay-floor-added 'is a floor image' --image "$S/WebKitLegacy" --floor-added "$S/PlainAppKit"
overlay_dylib "$S/PlainWeak" /usr/lib/libdrydockweak.dylib "$T/plain.c" -Wl,-weak_library,"$S/DrydockNope"
refused floor_added_dep overlay-dependency-missing "$NOPE" --image "$S/Mock" --weak-absent "$NOPE" --floor-added "$S/PlainWeak"
echo 'PASS: floor_added'

# ---- a root class of the overlay's own
rules Root $L/DrydockRootImage -DROOT
rules RootSome $L/DrydockRootSome -DROOT -DROOT_SOME
rules RootKid $L/DrydockRootKidImage -DROOT -DROOT_KID
refused root_unnamed overlay-root-unknown DrydockRoot --image "$S/Root"
ok root --image "$S/Root" --root-exception DrydockRoot
row root/runtime.tsv class DrydockRoot - - DrydockRoot DrydockRootImage -
[ "$(awk -F'\t' '$1 == "witness" && $2 == "DrydockRoot" && $5 == "-" && $6 == "-"' "$T/root/runtime.tsv" | wc -l)" -eq "$(($(wc -l <"$T/roots") * 2))" ] ||
  fail 'root_exception: a root selector is not an unresolved witness of both kinds'
refused root_some overlay-root-exception 'class' --image "$S/RootSome" --root-exception DrydockRoot
refused root_absent overlay-root-exception DrydockNoRoot --image "$S/Root" --root-exception DrydockRoot --root-exception DrydockNoRoot
refused root_not_root overlay-root-exception WebLegacyThing --image "$S/WebKitLegacy" --root-exception WebLegacyThing
refused root_kid overlay-root-exception DrydockRootKid --image "$S/RootKid" --root-exception DrydockRoot
echo 'PASS: root_exception'

# ---- image identity
rules FloorName $L/Bundled/libz.1.dylib -framework Foundation
rules SameA $L/A/libdrydocksame.dylib -framework Foundation
rules SameB $L/B/libdrydocksame.dylib -framework Foundation
rules OtherWebKit $L/Bundled/WebKit -framework Foundation
awk -F'\t' '$1 == "image" && $2 == "libz.1.dylib"' "$REF/floor-runtime.tsv" | grep . >/dev/null || fail 'image_ids: libz.1.dylib is no floor image'
ok ids --image "$S/FloorName" --image "$S/SameA" --image "$S/SameB" --image "$S/OtherWebKit" --image "$S/WebKit" --image "$S/WebKitLegacy"
for i in "$L/Bundled/libz.1.dylib" "$L/A/libdrydocksame.dylib" "$L/B/libdrydocksame.dylib" "$L/Bundled/WebKit"; do
  [ "$(awk -F'\t' -v i="$i" '$1 == "image" && $2 == i && $4 == i' "$T/ids/runtime.tsv" | wc -l)" -eq 1 ] || fail "image_ids: $i does not go by its install name"
done
[ "$(awk -F'\t' '$1 == "image" { print $2 }' "$T/ids/runtime.tsv" | grep -cxE 'WebKit|WebKitLegacy')" = 2 ] || fail 'image_ids: WebKit or WebKitLegacy lost its short ID'
refused image_twice overlay-image-twice "$LEGACY" --image "$S/WebKitLegacy" --image "$S/WebKitLegacy"
echo 'PASS: image_ids'

# ---- one method, several definitions
rules Own $L/DrydockOwnImage -DOWN -framework Foundation
rules Away $L/DrydockAwayImage -DAWAY "$S/Own" -framework Foundation
ok own --image "$S/Own" --image "$S/Away"
defs() { awk -F'\t' -v c="$2" -v s="$3" '$1 == "method" && $2 == c && $4 == s { print $6 ":" $7 }' "$T/$1/runtime.tsv" | tr '\n' ' '; }
want() { [ "$(defs "$1" "$2" "$3")" = "$4 " ] || fail "$1: -[$2 $3] is '$(defs "$1" "$2" "$3")', want '$4'"; }
want own DrydockOwn once 'DrydockOwnImage:active'
want own DrydockOwn twice 'DrydockOwnImage:active DrydockOwnImage:shadowed'
want own DrydockOwn both 'DrydockOwnImage:collides'
want own DrydockOwn thrice 'DrydockOwnImage:collides'
want own DrydockOwn away 'DrydockAwayImage:collides DrydockOwnImage:collides'
want own NSString length 'DrydockOwnImage:collides'
want own NSString _web_decodeHostName 'DrydockOwnImage:collides'
ok ownwk --image "$S/Own" --image "$S/WebKit" --image "$S/WebKitLegacy"
want ownwk NSString _web_decodeHostName 'DrydockOwnImage:active'
row own/runtime.tsv witness DrydockOwn - description -DrydockOwn DrydockOwnImage DrydockOwnImage
row own/runtime.tsv witness DrydockOwnKid - description -DrydockOwn DrydockOwnImage DrydockOwnImage
row own/runtime.tsv witness DrydockOwnKid + description +NSObject CoreFoundation DrydockOwnImage
echo 'PASS: categories'

rules NonLazy $L/DrydockNonLazy -DNONLAZY -framework Foundation
for s in __objc_classlist __objc_nlclslist __objc_catlist __objc_nlcatlist; do
  "$OTOOL" -l "$S/NonLazy" | grep "sectname $s" >/dev/null || fail "listed_twice: the fixture has no $s"
done
ok nonlazy --image "$S/NonLazy"
row nonlazy/runtime.tsv class DrydockLoad - NSObject NSObject DrydockNonLazy -
row nonlazy/runtime.tsv method DrydockLoad + load v16@0:8 DrydockNonLazy active
[ "$(grep -c "^class$TAB" "$T/nonlazy/runtime.tsv")" = 1 ] || fail 'listed_twice: more than one class row'
[ "$(grep -c "^witness$TAB" "$T/nonlazy/runtime.tsv")" -eq "$(($(wc -l <"$T/roots") * 2))" ] || fail 'listed_twice: not one witness row per root selector and kind'
echo 'PASS: listed_twice'

overlay_dylib "$T/twins.s" x -DTWINS -S "$OVFX/stub-rules.m"
sed 's/"DrydockTwinB"/"DrydockTwinA"/' "$T/twins.s" >"$T/twins1.s"
overlay_dylib "$S/Twins" $L/DrydockTwins "$T/twins1.s" -framework Foundation -lobjc
refused twins overlay-ambiguous-class DrydockTwinA --image "$S/Twins"
rules OwnToo $L/DrydockOwnToo -DOWN -framework Foundation
refused ambiguous_class overlay-ambiguous-class DrydockOwn --image "$S/Own" --image "$S/OwnToo"
echo 'PASS: ambiguous_class'

# One method list with one selector and implementation twice, and two encodings: neither is dropped.
overlay_dylib "$T/twice.s" x -DTWICE -S "$OVFX/stub-rules.m"
sed -e '/\.quad/s/twiceB/twiceA/' -e '/\.asciz/s/twiceB/twiceA/' "$T/twice.s" >"$T/twice1.s"
overlay_dylib "$S/Twice" $L/DrydockTwice "$T/twice1.s" -framework Foundation -lobjc
ok twice --image "$S/Twice"
row twice/runtime.tsv method DrydockTwice - twiceA @16@0:8 DrydockTwice collides
row twice/runtime.tsv method DrydockTwice - twiceA v16@0:8 DrydockTwice collides
echo 'PASS: two_encodings'

# platform: ld64.lld writes no LC_LAZY_LOAD_DYLIB, so a load of WebKitLegacy is made one: command 0xc to 0x20.
rules Lazy $L/DrydockLazy "$S/WebKitLegacy" -Wl,-needed_library,"$S/WebKitLegacy" -framework Foundation
LEG="$LEGACY" perl -0777 -pi -e 's/\x0c\0\0\0(.{20}\Q$ENV{LEG}\E)/\x20\0\0\0$1/s == 1 or die "no load"' "$S/Lazy"
refused lazy overlay-unsupported-load "$LEGACY" --image "$S/Lazy" --image "$S/WebKitLegacy"
rules Relative @rpath/DrydockRelative -framework Foundation
refused relative_name overlay-image-unnamed @rpath/DrydockRelative --image "$S/Relative"
rules TabName "$L/Drydock${TAB}Tab" -framework Foundation
refused tab_name overlay-unwritable-name "$S/TabName" --image "$S/TabName"
rules SlashName $L/DrydockSlash/ -framework Foundation
refused slash_name overlay-unwritable-name "$S/SlashName" --image "$S/SlashName"
env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$OVSDK" -mmacosx-version-min=10.9 -bundle -o "$S/Bundle" "$T/plain.c" || fail 'unnamed: build'
refused unnamed overlay-image-unnamed "$S/Bundle" --image "$S/Bundle"
overlay_dylib "$S/NoUuid" $L/DrydockNoUuid "$OVFX/stub-legacy.m" -framework Foundation -lobjc -Wl,-no_uuid
refused no_uuid overlay-image-unnamed "$S/NoUuid has no LC_UUID" --image "$S/NoUuid"
if [ -x "${DRYDOCK_MAKEFAT:-}" ]; then cp "$DRYDOCK_MAKEFAT" "$T/makefat"
else "$HOST_CC" -o "$T/makefat" "$ROOT/tests/makefat.c" || fail 'two_slices: makefat did not build'; fi
"$T/makefat" "$S/TwoSlices" "$S/Plain" 0x01000007 3 12 "$S/Plain" 0x01000007 8 12 || fail 'two_slices: build'
[ "$("$LIPO" -archs "$S/TwoSlices" | wc -w)" -eq 2 ] || fail "two_slices: the fixture holds $("$LIPO" -archs "$S/TwoSlices")"
refused two_slices overlay-image-slices "$S/TwoSlices" --floor-added "$S/TwoSlices" --image "$S/WebKitLegacy"
echo 'PASS: unreadable_images'

passed=1
echo 'PASS: objc-overlay-facts-test.sh'
