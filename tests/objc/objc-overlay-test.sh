#!/bin/sh
# platform: host-agnostic -- links x86_64 fixtures against the pinned 10.9 SDK and analyzes them as bytes
# spec: src/objc/main.c header (--overlay), load_overlay; src/objc/reference.c overlay_row, overlay_exceptions -- what an
#       overlay's facts replace, what refuses it, and what the report and build evidence say of it.
#   DRYDOCK_OBJC_GMALLOC=1 only the refusals run, under macOS guard malloc, and the test SKIPs (77) without it
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
GMALLOC=/usr/lib/libgmalloc.dylib
if [ "${DRYDOCK_OBJC_GMALLOC:-}" = 1 ]; then
  [ -f "$GMALLOC" ] || { echo "SKIP: no $GMALLOC"; exit 77; }
fi
FULL="$ROOT/reference/objc" REF="$ROOT/reference/objc"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-overlay-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: ${case:+$case: }$*" >&2; [ ! -f "$T/err" ] || tail -5 "$T/err" >&2; exit 1; }
. "$HERE/lib/objc_overlay.sh"
case= TAB=$(printf '\t')
pass() { echo "PASS: $case"; case=; }
METAL=/System/Library/Frameworks/Metal.framework/Versions/A/Metal
APPKIT=/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit
S="$T/stubs"
mkdir -p "$T/root/bin" "$T/src"
overlay_stubs "$S"
overlay_dylib "$S/Root" /System/Library/PrivateFrameworks/DrydockRootImage "$OVFX/stub-rules.m" -DROOT -lobjc
overlay_dylib "$S/Mock" /System/Library/PrivateFrameworks/DrydockMock "$OVFX/stub-rules.m" -DMOCK -Wl,-weak_library,"$S/DrydockNope" \
  -framework Foundation -lobjc
# sends ARGS...: sends.m.
sends() { link_sends sends.m "$S/WebKit" "$@"; }
A="$T/root/bin/sends" L="$T/root/bin/legacy"
sends "$S/WebKitLegacy" -Wl,-dead_strip_dylibs -o "$A"
sends "$S/WebKitLegacy" -DLEGACY -o "$L"

if [ "${DRYDOCK_OBJC_GMALLOC:-}" != 1 ]; then
OV="$T/aqua-fixture"
fixture_overlay "$T" aqua-fixture --image "$S/WebKit" --image "$S/WebKitLegacy"

case=overlay_resolves
analyze "$A" inventory --overlay "$OV"; measured
want _data_store dataStoreForIdentifier: floor-supported '"overlay aqua-fixture: +WKWebsiteDataStore dataStoreForIdentifier: in WebKit"'
want _spi_result length floor-supported   # typed by NSObject's -className, though no header declares the class
want _close_one alloc floor-supported '"floor runtime: +NSObject alloc in libobjc.A.dylib"'
pass

SPI='which neither its Headers, the 10.9 SDK nor a protocol they adopt declares"'
case=spi_close
want _close_one _close spi "\"overlay aqua-fixture: -WKWebView _close resolves to -WKWebView in WebKit, $SPI"
want _close_two _close spi
findings _close_one _close | grep -F '"framework": "WebKit"' >/dev/null || fail 'its framework is not WebKit'
pass
case=public_by_ancestor
want _set_frame setFrame: floor-supported '"overlay aqua-fixture: -WKWebView setFrame: in WebKit"'
want _set_frame_size setFrameSize: floor-supported
pass
case=public_data_store; want _data_store dataStoreForIdentifier: floor-supported; pass
case=unavailable_is_spi; want _ios_only iosOnly spi '"overlay aqua-fixture: -WKWebView iosOnly resolves to -WKWebView in WebKit, which WKWebView declares unavailable"'; pass
case=lacks_unsupported; want _lacks drydockNotInAqua unsupported 'absent from the floor runtime for -WKWebView'; pass
case=spi_class_whole
want _spi_class alloc spi '"overlay aqua-fixture: none of its Headers declares class _WKWebsiteDataStoreConfiguration available"'
want _spi_class initWithDirectory: spi
want _spi_result className spi
pass
case=app_subclass_spi
want '-\[AppWebView relay\]' _close spi "\"overlay aqua-fixture: -WKWebView _close resolves to -WKWebView in WebKit, $SPI"
want '-\[AppWebView relaySuper\]' _close spi
pass
# Untyped, self is a receiver of unknown class, which R1 credits with -description.
case=app_subclass_of_spi_class
want '-\[AppConfiguration relayDescription\]' description spi 'none of its Headers declares class _WKWebsiteDataStoreConfiguration available'
pass
case=guarded_spi; want _guarded_close _close spi "\"overlay aqua-fixture: -WKWebView _close resolves to -WKWebView in WebKit, $SPI"
want _guarded_close drydockNotInAqua unresolved 'absent from the floor; a respondsToSelector: guard is measured at'; pass
case=open_receiver_spi; want _open_close _close unresolved 'receiver not closed'; pass
case=summary_spi_only_with_overlay
has "\"unresolved\": $(count '"verdict": "unresolved"'), \"spi\": $(count '"verdict": "spi"')}"
pass

case=overlay_report_inputs
has "\"overlays\": [{\"name\": \"aqua-fixture\", \"manifest_sha256\": \"$(sha "$OV/manifest.json")\", \"files\": [{\"name\": \"runtime.tsv\", \"sha256\": \"$(sha "$OV/runtime.tsv")\"}"
has 'overlay aqua-fixture: methods added at run time are not in its facts, classes only the images it replaces defined are not supported, and a method is public only when its own Headers, the 10.9 SDK or a protocol they adopt declares it on the receiver'
hasnt "${T##*/}"
pass

case=overlay_derived_proof
want _any description floor-supported 'derived from metadata, not measured: the classes of overlay aqua-fixture"'
want '-\[AppWebView relayDescription\]' description floor-supported "derived from overlay aqua-fixture's metadata, not measured)"
has '"derived_from_overlays": [{"overlay": "aqua-fixture", "non_implementing_classes": []}]'
has "derived from its images' metadata, not measured on the floor"
pass

case=overlay_collision
want _wk_dup _wk_dup unresolved 'which definition of -NSAttributedString _wk_dup the runtime uses, between WebKit and WebKitLegacy, is not measured'
want _floor_dup string floor-supported
want _cluster_dup initWithBytes:length:encoding: floor-supported 'cluster witness'
want _sub_dup drydockSub unsupported 'absent from the floor runtime for -NSAttributedString'
mkdir "$T/sub"; cp -R "$OV" "$T/sub/"
printf 'method\tNSMutableAttributedString\t-\tdrydockSub\tv16@0:8\tWebKit\tcollides\n' >>"$T/sub/aqua-fixture/runtime.tsv"
printf 'method\tNSPlaceholderString\t-\tinitWithBytes:length:encoding:\t@40@0:8r^v16Q24Q32\tWebKit\tcollides\n' >>"$T/sub/aqua-fixture/runtime.tsv"
overlay_rehash "$T/sub/aqua-fixture"
analyze "$A" inventory --overlay "$T/sub/aqua-fixture"; measured
want _sub_dup drydockSub unresolved NSMutableAttributedString
[ "$(findings _cluster_dup initWithBytes:length:encoding: | grep -c '"verdict": "floor-supported"')" = 0 ] || fail 'a cluster witness credits a method in collision'
pass

sends -DONLY_CLOSE -Wl,-dead_strip_dylibs -o "$T/root/bin/close"
case=strict_blocks_spi
analyze "$T/root/bin/close" strict --overlay "$OV"
[ "$rc" = 1 ] || fail "exit $rc, want 1"
want _close_one _close spi
[ "$(count '"verdict": "spi"')" = 1 ] || fail 'not one spi finding'
hasnt '"verdict": "unsupported"'; hasnt '"verdict": "unresolved"'
pass
case=strict_names_spi
grep '^objc-compat: blocking: x86_64@0x[0-9a-f]*:-\[WKWebView _close\] spi: overlay aqua-fixture:' "$T/err" >/dev/null || fail 'stderr does not name it'
pass
case=deviation_attaches_spi
field() { findings _close_one _close | sed -n "s/.*\"$1\": \"\([^\"]*\)\".*/\1/p"; }
fid=$(findings _close_one _close | sed 's/.*{"id": "\([^"]*\)".*/\1/')
cat >"$T/spi.json" <<EOF
{"schema": 1, "kind": "objc-exceptions", "records": [{"id": "S1", "artifact_glob": "bin/close", "class": "WKWebView", "kind": "-",
  "selector": "_close", "finding": {"id": "$fid", "site": "$(field site)", "function": "_close_one"},
  "evidence": {"artifact_sha256": "$(sha "$T/root/bin/close")", "build_evidence_sha256": null, "source_revision": null, "patches_sha256": null},
  "basis": {"kind": "false-positive", "proof": "p"}, "reviewer": "r", "review_reason": "why", "retire_when": "never"}]}
EOF
printf '%s\tS1\twhy\n' "$T/spi.json" >"$T/spi.list"
analyze "$T/root/bin/close" strict --overlay "$OV" --exceptions "$T/spi.list"; measured
want _close_one _close spi
findings _close_one _close | grep -F '"deviation": "S1"' >/dev/null || fail 'the finding has no deviation'
grep -F "objc-compat: deviation: S1 applies to $fid (spi, " "$T/err" >/dev/null || fail 'stderr does not say what it applies to'
! grep -F blocking: "$T/err" >/dev/null || fail 'it still blocks'
pass

case=no_overlay_unchanged
analyze "$A" inventory; measured
want _data_store dataStoreForIdentifier: unsupported
for w in '"overlays"' '"spi"' 'overlay ' '"derived_from_overlays"' 'not measured on the floor'; do hasnt "$w"; done
pass

case=overlay_coverage
analyze "$L" inventory --overlay "$OV"; measured
want _legacy legacy floor-supported '"overlay aqua-fixture: -WebLegacyThing legacy in WebKitLegacy"'
has '"uncovered_units": []'
pass

case=overlay_usage
analyze "$A" inventory --overlay "$T/nowhere"; [ "$rc" = 2 ] || fail "exit $rc for no directory, want 2"
analyze "$A" inventory --overlay "$OV/manifest.json"; [ "$rc" = 2 ] || fail "exit $rc for a file, want 2"
pass

case=overlay_installed_name
mkdir -p "$T/inst/bin" "$T/inst/share/drydock/objc/overlays" "$T/cwd/aqua-fixture"
cp "$DRYDOCK_OBJC" "$T/inst/bin/drydock-objc"; cp -R "$OV" "$T/inst/share/drydock/objc/overlays/"
installed() { rc=0; (cd "$T/cwd" && "$T/inst/bin/drydock-objc" "$@" 2>"$T/err") || rc=$?; }
installed analyze --artifact "$A" --root "$T/root" --references "$REF" --report "$T/report.name" --overlay aqua-fixture; measured
grep -F "\"manifest_sha256\": \"$(sha "$OV/manifest.json")\"" "$T/report.name" >/dev/null || fail 'the report has another overlay'
installed evidence --artifact "$A" --prestrip "$A" --source-root "$T/src" --references "$REF" --overlay aqua-fixture --output "$T/name.json"; measured
grep -F '"name": "aqua-fixture"' "$T/name.json" >/dev/null || fail 'evidence does not name the overlay'
mkdir "$T/cwd/here"
installed analyze --artifact "$A" --root "$T/root" --references "$REF" --report "$T/report.here" --overlay here
[ "$rc" = 2 ] && grep -F 'share/drydock/objc/overlays/here' "$T/err" >/dev/null || fail "a name found in the working directory: exit $rc"
pass

case=overlay_evidence_binding
evidence() { _o=$1; shift; "$DRYDOCK_OBJC" evidence --artifact "$A" --prestrip "$A" --source-root "$T/src" --references "$REF" --output "$T/$_o" "$@" 2>"$T/err" || fail "evidence $_o"; }
evidence with.json --overlay "$OV"
evidence without.json
grep -F "\"overlays\": [{\"name\": \"aqua-fixture\", \"manifest_sha256\": \"$(sha "$OV/manifest.json")\"}]" "$T/with.json" >/dev/null || fail 'evidence: no overlays key'
! grep -F overlays "$T/without.json" >/dev/null || fail 'evidence without an overlay names overlays'
sed "s/$(sha "$OV/manifest.json")/$(sha "$REF/manifest.json")/2; s/\(\"aqua-fixture\", \"manifest_sha256\": \"\)[0-9a-f]*/\1$(sha "$REF/manifest.json")/" "$T/with.json" >"$T/other.json"
sed 's/"overlays": \[/"overlays": [{"name": "zz"}, /' "$T/with.json" >"$T/bad.json"
analyze "$A" inventory --build-evidence "$T/with.json" --overlay "$OV"; measured
analyze "$A" inventory --build-evidence "$T/without.json"; measured
analyze "$A" inventory --build-evidence "$T/with.json"; errs stale-build-evidence aqua-fixture
analyze "$A" inventory --build-evidence "$T/without.json" --overlay "$OV"; errs stale-build-evidence 'without overlay aqua-fixture'
analyze "$A" inventory --build-evidence "$T/other.json" --overlay "$OV"; errs stale-build-evidence aqua-fixture
analyze "$A" inventory --build-evidence "$T/bad.json" --overlay "$OV"; errs malformed-build-evidence overlays
pass

case=overlay_given_twice
analyze "$A" inventory --overlay "$OV" --overlay "$OV"; errs malformed-input 'overlay aqua-fixture is given twice'
pass
fi

# ---- from here on, the reference set cut to what the fixtures reach
cut_reference "$T/ref"
REF="$T/ref"
mkdir "$T/cut"
fixture_overlay "$T/cut" aqua-fixture --image "$S/WebKit" --image "$S/WebKitLegacy"
fixture_overlay "$T/cut" nope-fixture --image "$S/DrydockNope"
fixture_overlay "$T/cut" root-fixture --image "$S/Root" --root-exception DrydockRoot
fixture_overlay "$T/cut" mock-fixture --image "$S/Mock" --weak-absent "$NOPE"
OV="$T/cut/aqua-fixture"
if [ "${DRYDOCK_OBJC_GMALLOC:-}" = 1 ]; then
  printf '#!/bin/sh\nexport DYLD_INSERT_LIBRARIES=%s MALLOC_STRICT_SIZE=1\nexec "%s" "$@"\n' "$GMALLOC" "$DRYDOCK_OBJC" >"$T/analyzer"
  chmod +x "$T/analyzer"
  ANALYZER="$T/analyzer"
fi
case=overlay_cut
analyze "$A" inventory --overlay "$OV"; measured
[ -z "${ANALYZER:-}" ] || grep -F GuardMalloc "$T/err" >/dev/null || fail 'guard malloc did not run'
want _data_store dataStoreForIdentifier: floor-supported 'overlay aqua-fixture: '
pass

# copy [NAME]: $C, a copy of overlay NAME, or aqua-fixture, for one case to change.
copy() { C="$T/case/$case/${1:-aqua-fixture}"; mkdir -p "${C%/*}"; cp -R "$T/cut/${1:-aqua-fixture}" "$C"; }
# edit FILE AWK: $C/FILE after an awk program over its TAB-separated fields.
edit() { awk -F'\t' "BEGIN { OFS = \"\\t\" } $2" "$C/$1" >"$C.edit"; ! cmp -s "$C.edit" "$C/$1" || fail "$1 is unchanged"; mv "$C.edit" "$C/$1"; }
restate() { sed "$1" "$C/manifest.json" >"$C.edit"; ! cmp -s "$C.edit" "$C/manifest.json" || fail 'the manifest is unchanged'; mv "$C.edit" "$C/manifest.json"; }
# refuses CODE FRAGMENT: $C is refused, in the report too, before anything is judged.
refuses() {
  analyze "$A" inventory --overlay "$C"; errs "$1" "$2"
  grep -F "\"code\": \"$1\"" "$T/report" >/dev/null || fail "the report lacks $1"
  hasnt '"verdict": "'
}
# damaged CASE FILE AWK CODE FRAGMENT: refused with FILE edited and the manifest rewritten to match it.
damaged() { case=$1; copy; edit "$2" "$3"; overlay_rehash "$C"; refuses "$4" "$5"; pass; }
# appended CASE FIELD... -- CODE FRAGMENT: refused with one row more in runtime.tsv, its line named.
appended() {
  case=$1; shift; _row=
  while [ "$1" != -- ]; do _row="${_row:+$_row\\t}$1"; shift; done
  copy; edit runtime.tsv "{ print } END { print \"$_row\" }"; overlay_rehash "$C"
  refuses "$2" "overlay aqua-fixture/runtime.tsv:$(wc -l <"$C/runtime.tsv" | tr -d ' ') $3"; pass
}
# misstated CASE SED FRAGMENT: refused with its manifest edited.
misstated() { case=$1; copy; restate "$2"; refuses malformed-overlay "$3"; pass; }
MO=malformed-overlay

case=overlay_malformed_hash; copy; edit public.tsv '{ print } NR == 1'; refuses overlay-hash-mismatch aqua-fixture/public.tsv; pass
case=overlay_malformed_unlisted; copy; : >"$C/extra"; refuses $MO aqua-fixture/extra; pass
case=overlay_malformed_missing; copy; rm "$C/public.tsv"; refuses $MO aqua-fixture/public.tsv; pass
case=overlay_malformed_symlink; copy; mv "$C/public.tsv" "$T/moved"; ln -s "$T/moved" "$C/public.tsv"; refuses $MO aqua-fixture/public.tsv; pass
for json in '{' '[]'; do
  case="overlay_malformed_json $json"; copy; echo "$json" >"$C/manifest.json"
  refuses $MO 'overlay aqua-fixture/manifest.json: not a JSON object'; hasnt "${T##*/}"; pass
done
case=overlay_malformed_big; copy; head -c 1100000 /dev/zero | tr '\0' ' ' >>"$C/manifest.json"
refuses $MO 'overlay aqua-fixture/manifest.json: '; hasnt "${T##*/}"; pass
case=overlay_malformed_no_manifest; copy; rm "$C/manifest.json"; refuses $MO aqua-fixture/manifest.json; pass
for f in runtime.tsv public.tsv overlay-signatures.tsv; do
  case="overlay_malformed_unterminated $f"; copy; printf 'class' >>"$C/$f"; overlay_rehash "$C"; refuses $MO "aqua-fixture/$f: its last line is unterminated"; pass
done
misstated overlay_malformed_rows 's/"rows": 6/"rows": 7/' 'aqua-fixture/public.tsv has 6 rows, its manifest says 7'
case=overlay_stale_floor; copy; restate 's/\("floor_manifest_sha256": "\)[0-9a-f]*/\1'"$(sha "$FULL/manifest.json")/"
refuses stale-overlay aqua-fixture/manifest.json; pass

appended overlay_malformed_columns class X - NSObject NSObject WebKit -- $MO 'not seven columns'
appended overlay_missing_record behavior NSProxy - x returns - instance -- $MO 'a behavior record'
appended overlay_foreign_image class X - NSObject NSObject AppKit - -- $MO 'image AppKit is not in its manifest'
appended overlay_method_kind method X '*' x v16@0:8 WebKit active -- $MO 'method kind *'
appended overlay_method_state method X - x v16@0:8 WebKit maybe -- $MO 'method neither active nor shadowed'
appended overlay_class_twice class WKWebView - NSView NSObject WebKit - -- $MO 'class WKWebView twice'
appended overlay_witness_twice witness WKWebView - description -NSObject CoreFoundation WebKit -- $MO 'a second witness row for -WKWebView description'
appended overlay_dep_kind image-dep WebKit - /usr/lib/libz.1.dylib sideways - - -- $MO 'not an image-dep row'
appended overlay_dep_long image-dep WebKit - "/$(printf '%2000s' '' | tr ' ' x)" load - - -- $MO 'too long'
appended overlay_absent_unnamed image-dep WebKit - "$METAL" weak-absent - - -- $MO "$METAL, a weak-absent dependency, is not in its manifest"
appended overlay_absent_load image-dep WebKit - "$METAL" load-absent - - -- $MO "$METAL, a load-absent dependency"
for f in runtime.tsv public.tsv overlay-signatures.tsv; do
  case="overlay_not_utf8 $f"; copy
  LC_ALL=C sed "2s/^[a-z]*\($TAB.*\)WebKit/&$(printf '\377')/" "$C/$f" >"$C.edit"; ! cmp -s "$C.edit" "$C/$f" || fail "$f is unchanged"
  mv "$C.edit" "$C/$f"; overlay_rehash "$C"
  refuses $MO "overlay aqua-fixture/$f:2 not UTF-8"; pass
done
damaged overlay_malformed_header runtime.tsv 'NR == 1 { $0 = "# objc-overlay-runtime 2" } { print }' $MO 'aqua-fixture/runtime.tsv:1 not schema 1'
damaged overlay_image_twice runtime.tsv '{ print } $1 == "image" && $2 == "WebKit"' $MO "image WebKit ($WEBKIT) is there already"
damaged overlay_image_missing runtime.tsv '$1 != "image" || $2 != "WebKitLegacy"' $MO 'no image row for WebKitLegacy'
damaged overlay_image_differs runtime.tsv '$1 == "image" && $2 == "WebKit" { $5 = "0" } { print }' $MO 'image WebKit is not as its manifest has it'
damaged overlay_missing_dep runtime.tsv "{ print } END { print \"image-dep\", \"WebKit\", \"-\", \"$NOPE\", \"load\", \"-\", \"-\" }" $MO "$NOPE, a load dependency of WebKit, is no image"
damaged overlay_witness_missing runtime.tsv '!($1 == "witness" && $2 == "WKWebView" && $4 == "description")' witness-mismatch \
  'overlay aqua-fixture/runtime.tsv: no witness row for -WKWebView description in WebKit'
damaged overlay_witness_missing_class runtime.tsv '!($1 == "witness" && $2 == "WebLegacyThing")' witness-mismatch 'overlay aqua-fixture/runtime.tsv: no witness row for -WebLegacyThing '
appended overlay_witness_no_class witness Nope - description -NSObject CoreFoundation WebKit -- witness-mismatch 'a witness row for -Nope description in WebKit'
appended overlay_witness_other_image witness WKWebView - description -NSObject CoreFoundation WebKitLegacy -- witness-mismatch 'a witness row for -WKWebView description in WebKitLegacy'
appended overlay_witness_no_root witness WKWebView - _close -WKWebView WebKit WebKit -- witness-mismatch 'a witness row for -WKWebView _close in WebKit'
damaged overlay_public_columns public.tsv '{ print } END { print "class", "WebKit", "X" }' $MO 'aqua-fixture/public.tsv:7 not an eleven-column fact'
damaged overlay_public_record public.tsv 'NR == 6 { $1 = "enum" } { print }' $MO 'aqua-fixture/public.tsv:6 not a declaration'
damaged overlay_public_unavailable public.tsv 'NR == 6 { $9 = "2" } { print }' $MO 'aqua-fixture/public.tsv:6 not a declaration'
damaged overlay_public_long public.tsv '{ print } END { s = sprintf("%2000s", ""); gsub(/ /, "x", s); print "conformance", "WebKit", "X", "-", s, "-", "-", "-", "0", "x.h:1", "-" }' \
  $MO 'aqua-fixture/public.tsv:7 too long'
for r in method protocol-method; do
  damaged "overlay_public_long $r" public.tsv '{ print } END { s = sprintf("%1100s", ""); gsub(/ /, "x", s); print "'$r'", "WebKit", "X", "-", s, "v16@0:8", "-", "-", "0", "x.h:1", "-" }' \
    $MO 'aqua-fixture/public.tsv:7 too long'
done
damaged overlay_signature_header overlay-signatures.tsv 'NR == 1 { $0 = "# objc-signatures 1" } { print }' $MO 'aqua-fixture/overlay-signatures.tsv: missing schema-2 header'
damaged overlay_signature_columns overlay-signatures.tsv '{ print } END { print "method", "X" }' $MO aqua-fixture/overlay-signatures.tsv:5

misstated overlay_manifest_unknown_key 's/"witness": /"extra": 1, "witness": /' 'unknown key extra'
misstated overlay_manifest_missing_key 's/ "omitted": \[\],//' 'no omitted'
misstated overlay_manifest_schema 's/"schema": 1/"schema": 2/' 'not a schema-1 objc-overlay'
misstated overlay_manifest_name 's/"name": "aqua-fixture"/"name": "aqua"/' "its name is not its directory's"
misstated overlay_manifest_source 's/"bytes": 1/"bytes": 1.5/' 'source is not'
misstated overlay_manifest_parse 's/"producer_sha256": "0/"producer_sha256": "x/' 'header_parse.producer_sha256 is not a SHA-256'
misstated overlay_manifest_prelude 's/"prelude": null/"prelude": {"name": "x"}/' 'header_parse.prelude'
misstated overlay_manifest_no_macro 's/, "unavailable_macro": null//' 'no unavailable_macro'
misstated overlay_manifest_macro 's/"unavailable_macro": null/"unavailable_macro": "WK_API_UNAVAILABLE"/' 'header_parse.unavailable_macro'
misstated overlay_manifest_macro_header 's/"unavailable_macro": null/"unavailable_macro": {"macro": "X"}/' 'header_parse.unavailable_macro'
misstated overlay_manifest_macro_empty 's/"unavailable_macro": null/"unavailable_macro": {"header": "X\/X.h", "macro": ""}/' 'header_parse.unavailable_macro'
misstated overlay_manifest_macro_no_header 's/"unavailable_macro": null/"unavailable_macro": {"header": "", "macro": "X"}/' 'header_parse.unavailable_macro'
misstated overlay_manifest_macro_key 's/"unavailable_macro": null/"unavailable_macro": {"header": "X\/X.h", "macro": "X", "x": 1}/' 'header_parse.unavailable_macro'
case=overlay_manifest_macro_given; copy; restate 's/"unavailable_macro": null/"unavailable_macro": {"header": "X\/X.h", "macro": "X"}/'
analyze "$A" inventory --overlay "$C"; measured; pass
misstated overlay_manifest_text 's/"parsed_target": "fixture"/"parsed_target": ""/' 'header_parse.parsed_target is not text'
misstated overlay_manifest_floor 's/\("floor_manifest_sha256": "\)./\1x/' 'floor_manifest_sha256 is not a SHA-256'
misstated overlay_manifest_no_images '/^ "images"/,/}\],$/{/}\],$/!d;s/.*/ "images": [],/;}' 'images is not a non-empty list'
misstated overlay_manifest_image_number 's/"images": \[/&3, /' 'is not an object'
misstated overlay_manifest_no_list 's/"omitted": \[\]/"omitted": 1/' 'omitted is not a list'
misstated overlay_manifest_no_files 's/ "files": \[.*/ "files": []}/' 'files does not list three files'
misstated overlay_manifest_unsorted 's/"omitted": \[\]/"omitted": ["b", "a"]/' 'omitted is not a list of non-empty strings, each once, sorted'
misstated overlay_manifest_files 's/"name": "public.tsv"/"name": "runtime.tsv"/' 'files is not one'
misstated overlay_manifest_file_sha 's/"replaces": null, "origin": "payload"/"replaces": null, "origin": "floor-added"/' 'no file_sha256'
misstated overlay_manifest_payload_sha 's/"replaces": null, "origin": "payload"/&, "file_sha256": "0"/' 'unknown key file_sha256'
misstated overlay_manifest_replaces_other 's/"replaces": "WebKit"/"replaces": "AppKit"/' "$WEBKIT is not"
misstated overlay_image_id_twice 's/"id": "WebKitLegacy"/"id": "WebKit"/' 'image WebKit ('
misstated overlay_image_path_twice "s|$LEGACY|$WEBKIT|" "($WEBKIT) is listed twice"
misstated overlay_replaces_none 's/"replaces": "WebKit"/"replaces": null/' "$WEBKIT is a floor image, or has the ID of one, but replaces none"
misstated overlay_replaces_absent 's/"replaces": null/"replaces": "WebKitLegacy"/' "$LEGACY is not the floor image it says it replaces"
misstated overlay_root_exception_unknown 's/"root_exceptions": \[\]/"root_exceptions": ["NSView"]/' 'root exception NSView is none of its classes'
misstated overlay_absent_unloaded "s|\"weak_absent\": \[\]|\"weak_absent\": [\"$METAL\"]|" "no image loads $METAL"
for p in "$APPKIT" "$LEGACY"; do
  case="overlay_absent_present ${p##*/}"; copy
  edit runtime.tsv "{ print } END { print \"image-dep\", \"WebKit\", \"-\", \"$p\", \"weak-absent\", \"-\", \"-\" }"
  overlay_rehash "$C"; restate "s|\"weak_absent\": \[\]|\"weak_absent\": [\"$p\"]|"
  refuses $MO "$p, a weak-absent dependency of WebKit, is a floor image or an overlay's"; pass
done

case=overlay_root_exception_unlisted; copy root-fixture; restate 's/"root_exceptions": \["DrydockRoot"\]/"root_exceptions": []/'
refuses witness-exceptions-mismatch DrydockRoot; pass

# refloor: $C made for set $REF as it is now.
refloor() { rehash_reference "$REF"; restate 's/\("floor_manifest_sha256": "\)[0-9a-f]*/\1'"$(sha "$REF/manifest.json")/"; }
floor_edit() { awk -F'\t' "BEGIN { OFS = \"\\t\" } $1" "$REF/floor-runtime.tsv" >"$T/edit"; ! cmp -s "$T/edit" "$REF/floor-runtime.tsv" || fail 'the floor is unchanged'; mv "$T/edit" "$REF/floor-runtime.tsv"; }
CUT=$REF
case=overlay_stale_witness; copy; cp -R "$CUT" "$T/ref.witness"; REF="$T/ref.witness"
floor_edit '$1 == "witness" && $2 == "NSView" && $3 == "-" && $4 == "release" { $6 = "WebKit" } { print }'
refloor; refuses stale-overlay 'says answers -NSView release'; REF=$CUT; pass

case=overlay_schema1_floor; copy
. "$HERE/lib/objc_schema1_ref.sh"
schema1_ref "$REF" "$T/ref.one"; REF="$T/ref.one"; refloor
refuses stale-overlay 'needs a schema-2 floor capture'; REF=$CUT; pass

case=floor_not_utf8; copy; cp -R "$CUT" "$T/ref.utf8"; REF="$T/ref.utf8"
printf 'b\377d\tx\t-\t-\t-\t-\t-\n' >>"$REF/floor-runtime.tsv"
refloor; analyze "$A" inventory; [ "$rc" = 4 ] || fail "exit $rc, want 4"
LC_ALL=C grep -F "objc-compat: malformed-reference: floor-runtime.tsv:$(wc -l <"$REF/floor-runtime.tsv" | tr -d ' ') unknown record b" "$T/err" >/dev/null ||
  fail 'stderr does not name the row'
REF=$CUT; pass

if [ "${DRYDOCK_OBJC_GMALLOC:-}" != 1 ]; then
case=overlays_overlap; copy; mv "$C" "${C%/*}/aqua-copy"; C="${C%/*}/aqua-copy"; restate 's/"name": "aqua-fixture"/"name": "aqua-copy"/'
analyze "$A" inventory --overlay "$OV" --overlay "$C"; errs malformed-input 'overlays aqua-fixture and aqua-copy both have image WebKit '; pass
case=overlay_name_twice; copy
analyze "$A" inventory --overlay "$OV" --overlay "$C"; errs malformed-input 'overlay aqua-fixture is given twice'; pass

case=overlays_sorted
analyze "$A" inventory --overlay "$T/cut/nope-fixture" --overlay "$OV"; measured; cp "$T/report" "$T/one"
analyze "$A" inventory --overlay "$OV" --overlay "$T/cut/nope-fixture"; measured
cmp "$T/one" "$T/report" || fail 'the order of --overlay changes the report'
grep '"overlays": \[{"name": "aqua-fixture".*{"name": "nope-fixture"' "$T/report" >/dev/null || fail 'not both, sorted'
pass

# public MAP CLASS SELECTOR WANT: whether the overlay's declarations, or the floor SDK's, make -CLASS SELECTOR public.
public() {
  _got=$("$DRYDOCK_OBJC_OVERLAY_DRIVER" "$REF" "$C" "$1" "$2$TAB-$TAB$3" 2>"$T/err") || fail "the driver: exit $?"
  [ "$_got" = "$4" ] || fail "$1 -$2 $3: $_got, want $4"
}
# declares FILE ROWS: ROWS, "RECORD OWNER KIND NAME UNAVAILABLE CONTAINER" each, added to FILE as eleven columns.
declares() { echo "$2" | awk -v OFS="$TAB" 'NF { print $1, "WebKit", $2, $3, $4, "v16@0:8", "-", "-", $5, "x.h:1", $6 }' >>"$1"; }
PROTOCOLS='
protocol-method Gone - foo 0 protocol:required
protocol-property-get Gone - bar 0 protocol:optional
protocol-method Kept - foo 0 protocol:required
protocol Gone - - 1 -
protocol Kept - - 0 -'
case=overlay_public_unavailable_protocol; copy; declares "$C/public.tsv" "$PROTOCOLS"
declares "$C/public.tsv" "protocol $(printf '%1100s' '' | tr ' ' x) - - 1 -"
public protocol Gone foo no; public protocol Gone bar no; public protocol Kept foo yes; pass
case=overlay_public_unavailable_class; copy; declares "$C/public.tsv" '
class Gone - NSObject 1 -
class Kept - NSObject 0 -
method Gone - foo 0 interface
property-get Gone - bar 0 interface
property-set Gone - setBar: 0 category:More
method Kept - foo 0 interface'
public method Gone foo no; public method Gone bar no; public method Gone setBar: no; public method Kept foo yes; pass
case=overlay_public_unavailable_category; copy; declares "$C/public.tsv" '
category Kept - Old 1 -
category Kept - New 0 -
category Other - Old 0 -
method Kept - foo 0 category:Old
method Kept - bar 0 category:New
method Kept - baz 0 interface
method Other - foo 0 category:Old'
public method Kept foo no; public method Kept bar yes; public method Kept baz yes; public method Other foo yes; pass
case=overlay_public_floor_unavailable_protocol; copy; cp -R "$CUT" "$T/ref.protocol"; REF="$T/ref.protocol"
declares "$REF/floor-sdk.tsv" "$PROTOCOLS"
public protocol Gone foo no; public protocol Gone bar no; public protocol Kept foo yes; REF=$CUT; pass

# judged FUNCTION SELECTOR VERDICT [PROOF]: want, of the sends fixture under $C as it is now.
judged() { overlay_rehash "$C"; analyze "$A" inventory --overlay "$C"; measured; want "$@"; }
# adopts UNAVAILABLE ROWS: -_close as a method of protocol Closing, and ROWS with that word in place of UNAVAILABLE.
adopts() {
  copy
  declares "$C/public.tsv" 'protocol Closing - - 0 -
protocol-method Closing - _close 0 protocol:required'
  declares "$C/public.tsv" "$(echo "$2" | sed "s/UNAVAILABLE/$1/")"
}
# conformance ROWS: they make -_close public when what declares them is available, and not when it is unavailable.
conformance() {
  adopts 0 "$1"; judged _close_one _close floor-supported
  rm -rf "$C"
  adopts 1 "$1"; judged _close_one _close spi
  pass
}
case=spi_conformance_by_category; conformance 'category WKWebView - Old UNAVAILABLE -
conformance WKWebView - Closing 0 category:Old'
case=spi_conformance_by_class; conformance 'class NSView - NSResponder UNAVAILABLE -
conformance NSView - Closing 0 interface'
case=spi_conformance_by_protocol; conformance 'conformance WKWebView - Older 0 interface
protocol Older - - UNAVAILABLE -
protocol-inherits Older - Closing 0 protocol'
case=spi_floor_sdk; copy; cp -R "$CUT" "$T/ref.category"; REF="$T/ref.category"
declares "$REF/floor-sdk.tsv" 'category NSView - Old 1 -
method NSView - _close 0 category:Old'
refloor; judged _close_one _close spi
awk -F'\t' -v OFS="$TAB" '$1 == "category" && $3 == "NSView" && $5 == "Old" { $9 = "0" } { print }' "$REF/floor-sdk.tsv" >"$T/edit"
mv "$T/edit" "$REF/floor-sdk.tsv"
refloor; judged _close_one _close floor-supported; REF=$CUT; pass

# What a superclass declares is public on a class whose own headers say nothing, and not on one they call unavailable.
case=public_inherited; copy; declares "$C/public.tsv" 'method NSView - _close 0 interface'
judged _close_one _close floor-supported; want '-\[AppWebView relay\]' _close floor-supported; pass
case=spi_unavailable_below; copy; cp -R "$CUT" "$T/ref.below"; REF="$T/ref.below"
declares "$REF/floor-sdk.tsv" 'method NSView - iosOnly 0 interface'
refloor; judged _ios_only iosOnly spi 'resolves to -WKWebView in WebKit, which WKWebView declares unavailable"'; REF=$CUT; pass
OLD='method NSView - _close 0 interface
category WKWebView - Old UNAVAILABLE -
method WKWebView - _close 0 category:Old'
case=spi_unavailable_category_below; copy; declares "$C/public.tsv" "$(echo "$OLD" | sed s/UNAVAILABLE/0/)"
judged _close_one _close floor-supported; rm -rf "$C"
copy; declares "$C/public.tsv" "$(echo "$OLD" | sed s/UNAVAILABLE/1/)"
judged _close_one _close spi 'which WKWebView declares unavailable"'; want '-\[AppWebView relay\]' _close spi 'which WKWebView declares unavailable"'; pass
case=spi_declared_both_ways; copy; declares "$C/public.tsv" 'method WKWebView - iosOnly 0 interface'
judged _ios_only iosOnly spi; pass
case=spi_unavailable_despite_protocol; copy; declares "$C/public.tsv" 'protocol Phone - - 0 -
protocol-method Phone - iosOnly 0 protocol:required
conformance WKWebView - Phone 0 interface'
judged _ios_only iosOnly spi; pass
case=spi_unavailable_between; copy; declares "$C/public.tsv" 'method NSResponder - _close 0 interface'
judged _close_one _close floor-supported
declares "$C/public.tsv" 'method NSView - _close 1 interface'; judged _close_one _close spi 'which NSView declares unavailable"'; pass
OLD='class NSView - NSResponder UNAVAILABLE -
method NSView - _close 0 interface
method NSResponder - _close 0 interface'
case=spi_unavailable_class_between; copy; declares "$C/public.tsv" "$(echo "$OLD" | sed s/UNAVAILABLE/0/)"
judged _close_one _close floor-supported; rm -rf "$C"
copy; declares "$C/public.tsv" "$(echo "$OLD" | sed s/UNAVAILABLE/1/)"
judged _close_one _close spi 'which NSView declares unavailable"'; pass
case=public_past_unavailable_protocol; copy; declares "$C/public.tsv" 'protocol Closing - - 0 -
protocol-method Closing - _close 1 protocol:required
conformance WKWebView - Closing 0 interface'
judged _close_one _close spi
declares "$C/public.tsv" 'method NSView - _close 0 interface'; judged _close_one _close floor-supported; pass

# signs FILE OWNER KIND SELECTOR RESULT: one signature more in FILE.
signs() { printf 'method\t%s\t%s\t%s\t%s\t-\tx.h:1\tinterface\t0\t0\n' "$2" "$3" "$4" "$5" >>"$1"; }
STORE=dataStoreForIdentifier:
case=signature_replaces_floor; copy; cp -R "$CUT" "$T/ref.signs"; REF="$T/ref.signs"
judged _store_result classForCoder floor-supported
signs "$REF/floor-signatures.tsv" WKWebsiteDataStore + $STORE id
refloor; judged _store_result classForCoder floor-supported; pass
case=signature_floor_class_kept; judged _spi_result length floor-supported
signs "$C/overlay-signatures.tsv" NSObject - className id
judged _spi_result length unresolved 'result of -[_WKWebsiteDataStoreConfiguration className]: conflicting declarations'; pass
case=signature_overlays_disagree; ONE="$T/case/signature_replaces_floor/aqua-fixture"
cp "$T/cut/aqua-fixture/overlay-signatures.tsv" "$ONE/"; overlay_rehash "$ONE"
copy nope-fixture; refloor; analyze "$A" inventory --overlay "$ONE" --overlay "$C"; measured
want _store_result classForCoder floor-supported
edit overlay-signatures.tsv '$2 == "WKWebsiteDataStore" { $5 = "id" } { print }'; overlay_rehash "$C"
analyze "$A" inventory --overlay "$ONE" --overlay "$C"; measured
want _store_result classForCoder unresolved "result of +[WKWebsiteDataStore $STORE]: conflicting declarations"; REF=$CUT; pass

case=spi_class_listed_both; copy; judged _close_one alloc floor-supported
declares "$C/public.tsv" 'class WKWebView - NSView 1 -'; judged _close_one alloc spi 'none of its Headers declares class WKWebView available'; pass
case=spi_class_in_floor_sdk; copy; edit public.tsv '$1 != "class" || $3 != "WKWebView"'
judged _close_one alloc spi 'none of its Headers declares class WKWebView available'
cp -R "$CUT" "$T/ref.class"; REF="$T/ref.class"; declares "$REF/floor-sdk.tsv" 'class WKWebView - NSView 0 -'
refloor; judged _close_one alloc floor-supported; REF=$CUT; pass

# An R1 witness that does not hold is another fault than the undeclared class, so no record for the class covers it.
case=untrusted_r1_beats_spi; copy; judged _app_description description spi 'none of its Headers declares class '
edit runtime.tsv '$1 == "witness" && $2 == "_WKWebsiteDataStoreConfiguration" && $3 == "-" && $4 == "description" { $6 = "GameKit" } { print }'
judged _app_description description unresolved 'but R1 does not hold: the witness resolves -_WKWebsiteDataStoreConfiguration description'; pass

# deep N: WKWebView's superclass is Deep1, and so on through DeepN to NSView; the last declares -_close.
deep() {
  copy
  awk -F'\t' -v n="$1" 'BEGIN { OFS = "\t" }
    $2 == "WKWebView" && $1 == "class" { $4 = "Deep1"; print; for (i = 1; i <= n; i++) print "class", "Deep" i, "-", (i < n ? "Deep" (i + 1) : "NSView"), "NSObject", "WebKit", "-"; next }
    $2 == "WKWebView" && $1 == "witness" { print; for (i = 1; i <= n; i++) { $2 = "Deep" i; print } next }
    { print }' "$C/runtime.tsv" >"$C.edit"
  mv "$C.edit" "$C/runtime.tsv"
  declares "$C/public.tsv" "method Deep$1 - _close 0 interface"
}
case=spi_chain_too_long; deep 3; judged _close_one _close floor-supported; rm -rf "$C"; deep 80; judged _close_one _close spi; pass

# A cluster witness for a method only the replaced WebKit defined, which the overlay's defines again.
case=spi_cluster; copy; cp -R "$FULL" "$T/ref.cluster"; REF="$T/ref.cluster"
INIT=initWithBytes:length:encoding:
floor_edit '$1 == "method" && $2 == "NSPlaceholderString" && $4 == "'$INIT'" { $6 = "WebKit" } { print }'
printf 'method\tNSPlaceholderString\t-\t%s\t@40@0:8r^v16Q24Q32\tWebKit\tactive\n' "$INIT" >>"$C/runtime.tsv"
refloor; judged _cluster_dup "$INIT" floor-supported 'cluster witness'
awk -F'\t' -v s="$INIT" '$5 != s' "$REF/floor-sdk.tsv" >"$T/edit"; mv "$T/edit" "$REF/floor-sdk.tsv"
refloor; judged _cluster_dup "$INIT" spi 'resolves to -NSPlaceholderString in WebKit'; REF=$CUT; pass

# ---- spi-method records
E="$T/root/bin/closes"
sends -DONLY_CLOSES -Wl,-dead_strip_dylibs -o "$E"
excused() { analyze "$1" "$2" --overlay "$OV" --exceptions "$T/method.list"; }
unapplied() {
  grep -Fx "objc-compat: deviation: M1 applies to no blocking finding ($1)" "$T/err" >/dev/null || fail "stderr does not say '$1'"
  has '"applied_to": []'; hasnt '"deviation": "'
}
id_of() { findings "$1" "$2" | sed 's/.*{"id": "\([^"]*\)".*/\1/'; }
covers_closes() {
  [ "$rc" = 0 ] || fail "exit $rc, want 0"
  for f in _close_one _close_two '-\[AppWebView relay\]'; do want "$f" _close spi; deviated "$f" _close M1; done
  [ "$(count '"deviation": "M1"')" = 3 ] || fail 'not three deviations'
}
PIN=$OV NONE='no spi finding is the method it names'
method WKWebView - _close
case=spi_method_covers_two_sites
analyze "$E" strict --overlay "$OV"; [ "$rc" = 1 ] || fail "without the record: exit $rc, want 1"
excused "$E" strict; covers_closes
! grep -F blocking: "$T/err" >/dev/null || fail 'one still blocks'
[ "$(grep -c '^objc-compat: deviation: M1 applies to x86_64@.* (spi, spi, reviewed by r): why$' "$T/err")" = 3 ] || fail 'stderr does not say what it applies to'
applied=
for f in $(grep -F '"deviation": "M1"' "$T/report" | sed 's/.*{"id": "\([^"]*\)".*/\1/; s/ /~/g'); do applied="${applied:+$applied, }\"$(echo "$f" | tr '~' ' ')\""; done
has "{\"id\": \"M1\", \"record\": \"spi-method\", \"evidence_sha256\": \"$(sha "$T/method.json")\", \"artifact_glob\": \"bin/closes\", \"class\": \"WKWebView\", \"kind\": \"-\", \"selector\": \"_close\", \"overlay\": {\"name\": \"aqua-fixture\", \"manifest_sha256\": \"$(sha "$OV/manifest.json")\"}, \"basis\": \"spi\", \"proof\": \"p\", \"reviewer\": \"r\", \"review_reason\": \"why\", \"retire_when\": \"never\", \"applied_to\": [$applied]}"
pass

case=spi_method_new_pin_reopens; copy; restate 's|https://example.invalid/fixture|&-2|'
analyze "$E" strict --overlay "$C"; [ "$rc" = 1 ] || fail "the new pin does not load: exit $rc"
analyze "$E" strict --overlay "$C" --exceptions "$T/method.list"
[ "$rc" = 1 ] || fail "exit $rc, want 1"; unapplied "its overlay pin is not this run's"
analyze "$E" strict --overlay "$C" --overlay "$T/cut/nope-fixture" --exceptions "$T/method.list"
[ "$rc" = 1 ] || fail "beside another overlay: exit $rc, want 1"; unapplied "its overlay pin is not this run's"; pass
case=spi_method_no_overlay; analyze "$E" inventory --exceptions "$T/method.list"; measured; unapplied "its overlay pin is not this run's"; pass
case=spi_method_other_overlay; PIN="$T/cut/nope-fixture"; method WKWebView - _close; PIN=$OV
analyze "$E" strict --overlay "$OV" --overlay "$T/cut/nope-fixture" --exceptions "$T/method.list"
[ "$rc" = 1 ] || fail "exit $rc, want 1"; unapplied "$NONE"; pass
case=spi_method_other_artifact; method WKWebView - _close bin/other; excused "$E" strict
[ "$rc" = 1 ] || fail "exit $rc, want 1"; unapplied 'its artifact_glob does not match this artifact'; pass
# The receiver's class is not the one that implements it, nor is another kind or selector the same method.
for m in 'AppWebView - _close' 'NSView - _close' 'WKWebView + _close' 'WKWebView - iosOnly'; do
  case="spi_method_other_method $m"; method $m; excused "$E" strict
  [ "$rc" = 1 ] || fail "exit $rc, want 1"; unapplied "$NONE"; pass
done

# Only an spi finding: not one the overlay lacks, collides on, or whose receiver is open.
case=spi_method_not_unsupported; method WKWebView - drydockNotInAqua bin/sends; excused "$A" inventory; measured
want _lacks drydockNotInAqua unsupported; unapplied "$NONE"; pass
case=spi_method_not_unresolved; method NSAttributedString - _wk_dup bin/sends; excused "$A" inventory; measured
want _wk_dup _wk_dup unresolved; unapplied "$NONE"
method WKWebView - _close bin/sends; excused "$A" inventory; measured
deviated _close_two _close M1; deviated '-\[AppWebView relaySuper\]' _close M1
want _open_close _close unresolved; deviated _open_close _close; pass
# A rebuild that gives the app's class another undeclared superclass is not what the record's reviewer saw.
case=spi_method_reparented; P="$T/root/bin/parent"
sends -DONLY_CONFIGURATION -Wl,-dead_strip_dylibs -o "$P"
method _WKWebsiteDataStoreConfiguration - description bin/parent; excused "$P" strict
[ "$rc" = 0 ] || fail "before: exit $rc, want 0"
deviated '-\[AppConfiguration relayDescription\]' description M1
sends -DONLY_CONFIGURATION -DREPARENTED -Wl,-dead_strip_dylibs -o "$P"
for m in '_WKWebsiteDataStoreConfiguration - description' 'AppConfiguration - description'; do
  method $m bin/parent; excused "$P" strict
  [ "$rc" = 1 ] || fail "after, a record for ${m%% *}: exit $rc, want 1"
  want '-\[AppConfiguration relayDescription\]' description spi 'none of its Headers declares class _WKProcessPoolConfiguration available'
  unapplied "$NONE"
done
pass
case=spi_method_covered_already; method WKWebView - _close
sed 's/"M1"/"M2"/' "$T/method.json" >"$T/method2.json"
printf '%s\tM2\twhy\n' "$T/method2.json" >>"$T/method.list"
excused "$E" strict; covers_closes
grep -Fx 'objc-compat: deviation: M2 applies to no blocking finding (another record already covers the method it names)' "$T/err" >/dev/null ||
  fail 'stderr does not say that M1 covers it'
pass
# An undeclared class's sends answer to that class, not to the receiver's own nor to the class that implements the method.
case=spi_method_class; method _WKWebsiteDataStoreConfiguration + alloc bin/sends; excused "$A" inventory; measured
deviated _spi_class alloc M1; deviated _spi_result alloc M1; deviated _spi_class initWithDirectory:; deviated _app_description alloc M1
method _WKWebsiteDataStoreConfiguration - description bin/sends; excused "$A" inventory; measured
deviated _app_description description M1; deviated '-\[AppConfiguration relayDescription\]' description M1
for m in 'NSObject + alloc' 'AppConfiguration - description' 'NSObject - description'; do
  method $m bin/sends; excused "$A" inventory; measured; unapplied "$NONE"
done
pass

# site FUNCTION SELECTOR BASIS: $T/site.list, one per-site record P1 for that finding of $A.
site() {
  _f=$(findings "$1" "$2")
  cat >"$T/site.json" <<EOF
{"schema": 1, "kind": "objc-exceptions", "records": [{"id": "P1", "artifact_glob": "bin/sends", "class": "WKWebView", "kind": "-",
  "selector": "$2", "finding": {"id": "$(id_of "$1" "$2")", "site": "$(echo "$_f" | sed 's/.*"site": "\([^"]*\)".*/\1/')", "function": "$1"},
  "evidence": {"artifact_sha256": "$(sha "$A")", "build_evidence_sha256": null, "source_revision": null, "patches_sha256": null},
  "basis": {"kind": "$3", "proof": "p"}, "reviewer": "r", "review_reason": "why", "retire_when": "never"}]}
EOF
  printf '%s\tP1\twhy\n' "$T/site.json" >"$T/site.list"
}
case=spi_basis_per_site
site _close_one _close spi; analyze "$A" inventory --overlay "$OV" --exceptions "$T/site.list"; measured
deviated _close_one _close P1; deviated _close_two _close
site _lacks drydockNotInAqua spi; analyze "$A" inventory --overlay "$OV" --exceptions "$T/site.list"; measured
deviated _lacks drydockNotInAqua
grep -F 'P1 applies to no blocking finding (no blocking finding is the one it names)' "$T/err" >/dev/null || fail 'stderr does not say why not'
site _lacks drydockNotInAqua guard; analyze "$A" inventory --overlay "$OV" --exceptions "$T/site.list"; measured
deviated _lacks drydockNotInAqua P1; pass

# spi_malformed NAME SED FRAGMENT: a record edited so is refused.
spi_malformed() {
  case="spi_method_malformed $1"; method WKWebView - _close; sed "$2" "$T/method.json" >"$T/edit"
  ! cmp -s "$T/edit" "$T/method.json" || fail 'the record is unchanged'
  mv "$T/edit" "$T/method.json"; excused "$E" strict; errs malformed-exception "$3"
  hasnt '"deviation": "'; pass
}
spi_malformed selector_wildcard 's/"_close"/"_clos*"/' 'wildcard'
spi_malformed class_wildcard 's/"WKWebView"/"WK?ebView"/' 'wildcard'
spi_malformed glob_wildcard 's/"bin.closes"/"bin\/*"/' 'wildcard'
spi_malformed glob_escape 's/"bin.closes"/"bin\/\\\\closes"/' 'wildcard'
spi_malformed kind_null 's/"kind": "-"/"kind": null/' 'missing, empty or of the wrong type'
spi_malformed kind_other 's/"kind": "-"/"kind": "x"/' 'kind x is not + or -'
spi_malformed class_null 's/"class": "WKWebView"/"class": null/' 'missing, empty or of the wrong type'
spi_malformed no_overlay 's/"overlay": {[^}]*}, *//' 'missing, empty or of the wrong type'
spi_malformed overlay_key 's/"overlay": {/&"x": 1, /' 'unknown key x'
spi_malformed overlay_no_name 's/"name": "aqua-fixture", //' 'its overlay is not a name and a lowercase hex SHA-256'
spi_malformed overlay_sha 's/"manifest_sha256": "./&g/' 'its overlay is not a name and a lowercase hex SHA-256'
spi_malformed basis_guard 's/"kind": "spi"/"kind": "guard"/' "basis is spi"
spi_malformed basis_no_proof 's/"proof": "p"/"proof": ""/' "basis is spi"
spi_malformed extra_key 's/"id": "M1"/&, "finding": null/' 'unknown key finding'
spi_malformed reason 's/"why"/"because"/' 'not the declared reason'
spi_malformed record 's/"spi-method"/"spi"/' 'record is neither tail-excuse nor spi-method'

# Last: it replaces $E.
case=spi_method_survives_rebuild; method WKWebView - _close; excused "$E" strict; covers_closes
was=$(sha "$E") id=$(id_of _close_one _close)
sends -DONLY_CLOSES -DREBUILT -Wl,-dead_strip_dylibs -O2 -o "$E"
[ "$(sha "$E")" != "$was" ] || fail 'the rebuilt artifact is the same'
excused "$E" strict; covers_closes
[ "$(id_of _close_one _close)" != "$id" ] || fail 'the rebuilt site has not moved'
pass

case=overlay_weak_absent; analyze "$A" inventory --overlay "$T/cut/mock-fixture" --overlay "$OV"; measured; pass
case=overlay_weak_absent_other; analyze "$A" inventory --overlay "$T/cut/mock-fixture" --overlay "$T/cut/nope-fixture"
errs $MO "$NOPE, a weak-absent dependency"; pass

case=overlay_root_exception
analyze "$A" inventory --overlay "$OV" --overlay "$T/cut/root-fixture"; measured
want _any description floor-supported ' DrydockRoot'
want _any class floor-supported ' DrydockRoot'
has '{"overlay": "root-fixture", "non_implementing_classes": ["DrydockRoot"]}'
pass

# A reviewed floor exception that only the replaced WebKit defined is gone with it.
case=overlay_floor_exception_gone; copy; cp -R "$CUT" "$T/ref.gone"; REF="$T/ref.gone"
floor_edit '$1 == "class" && $2 == "_CNZombie_" { $6 = "WebKit" } $1 == "method" && $2 == "_CNZombie_" { $6 = "WebKit" } $1 == "witness" && $2 == "_CNZombie_" { $7 = "WebKit" } { print }'
refloor; analyze "$A" inventory --overlay "$C"; measured
hasnt _CNZombie_; has _NSZombie_
analyze "$A" inventory; measured; has _CNZombie_; REF=$CUT; pass

# collided STATE: the overlay defines a method an image that stays defines as well, and says so (collides) or not (active).
for state in collides active; do
  case="overlay_floor_collision $state"; copy
  edit runtime.tsv "{ print } END { print \"method\", \"NSAttributedString\", \"-\", \"string\", \"@16@0:8\", \"WebKit\", \"$state\" }"
  overlay_rehash "$C"
  analyze "$A" inventory --overlay "$C"; measured
  want _floor_dup string unresolved 'which definition of -NSAttributedString string the runtime uses, between Foundation and WebKit, is not measured'
  pass
done
fi

passed=1
echo 'PASS: objc-overlay-test.sh'
