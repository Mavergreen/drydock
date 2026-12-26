#!/bin/sh
# platform: host-agnostic -- links x86_64 fixtures against the pinned 10.9 SDK and reads the committed overlay
# spec: src/objc/classify.c spi_verdict, over the facts of the Aqua WebKit components/aquawebkit/version names. A failure
#       here says that the facts or the rule is wrong, not the expectation.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
REF="$ROOT/reference/objc"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-aqua-webkit-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: ${case:+$case: }$*" >&2; [ ! -f "$T/err" ] || tail -5 "$T/err" >&2; exit 1; }
. "$HERE/lib/objc_overlay.sh"
case=
pass() { echo "PASS: $case"; case=; }

NAME=aqua-webkit-$(sed -n 's/^VERSION=//p' "$ROOT/components/aquawebkit/version")
OV="$ROOT/reference/objc-overlays/$NAME" PIN="$ROOT/reference/objc-overlays/$NAME"
[ -f "$OV/manifest.json" ] || fail "no overlay $NAME, which the pin names"

S="$T/stubs" Q="$T/aqua"
mkdir -p "$T/root/bin" "$Q/sys"
overlay_stubs "$S"
overlay_dylib "$Q/WebKit" "$WEBKIT" -DSTUB "$OVFX/aqua-sends.m" -framework AppKit -framework Foundation -lobjc
A="$T/root/bin/sends" C="$T/root/bin/close" M="$T/root/bin/methods"
link_sends sends.m "$S/WebKit" "$S/WebKitLegacy" -Wl,-dead_strip_dylibs -o "$A"
link_sends sends.m "$S/WebKit" "$S/WebKitLegacy" -DONLY_CLOSE -Wl,-dead_strip_dylibs -o "$C"
link_sends aqua-sends.m "$Q/WebKit" -framework JavaScriptCore -o "$M"
UNDECLARED='which neither its Headers, the 10.9 SDK nor a protocol they adopt declares"'

analyze "$A" inventory --overlay "$OV"; measured
case=aqua_close_spi
for f in _close_one _close_two '-\[AppWebView relay\]'; do
  want "$f" _close spi "\"overlay $NAME: -WKWebView _close resolves to -WKWebView in WebKit, $UNDECLARED"
done
[ "$(findings _close_one _close | grep -c '"framework": "WebKit"')" = 1 ] || fail 'its framework is not WebKit'
pass
case=aqua_data_store_supported
want _data_store dataStoreForIdentifier: floor-supported "\"overlay $NAME: +WKWebsiteDataStore dataStoreForIdentifier: in WebKit\""
pass
# WebKit overrides setFrameSize:, which only AppKit declares.
case=aqua_set_frame_public
want _set_frame setFrame: floor-supported
want _set_frame_size setFrameSize: floor-supported "\"overlay $NAME: -WKWebView setFrameSize: in WebKit\""
pass
case=aqua_lacks_unsupported; want _lacks drydockNotInAqua unsupported 'absent from the floor runtime for -WKWebView'; pass
case=aqua_config_spi
want _spi_class alloc spi "\"overlay $NAME: none of its Headers declares class _WKWebsiteDataStoreConfiguration available\""
want _spi_class initWithDirectory: spi "\"overlay $NAME: -_WKWebsiteDataStoreConfiguration initWithDirectory: resolves to -_WKWebsiteDataStoreConfiguration in WebKit, $UNDECLARED"
method WKWebView - _close bin/sends
analyze "$A" inventory --overlay "$OV" --exceptions "$T/method.list"; measured
deviated _close_one _close M1
want _spi_class initWithDirectory: spi; deviated _spi_class initWithDirectory:; deviated _spi_class alloc
pass

case=aqua_close_deviation
analyze "$C" strict --overlay "$OV"; [ "$rc" = 1 ] || fail "without the record: exit $rc, want 1"
want _close_one _close spi
PROOF="measured: $NAME answers -[WKWebView _close]"
method WKWebView - _close bin/close "$PROOF"
analyze "$C" strict --overlay "$OV" --exceptions "$T/method.list"; measured
deviated _close_one _close M1
has "\"overlay\": {\"name\": \"$NAME\", \"manifest_sha256\": \"$(sha "$OV/manifest.json")\"}, \"basis\": \"spi\", \"proof\": \"$PROOF\""
has "\"applied_to\": [\"$(findings _close_one _close | sed 's/.*{"id": "\([^"]*\)".*/\1/')\"]"
method WKWebView - _close bin/sends "$PROOF"
analyze "$A" inventory --overlay "$OV" --exceptions "$T/method.list"; measured
deviated _close_one _close M1; deviated _close_two _close M1
applied=
for f in _close_one _close_two '-\[AppWebView relay\]' '-\[AppWebView relaySuper\]' _guarded_close; do
  applied="${applied:+$applied, }\"$(findings "$f" _close | sed 's/.*{"id": "\([^"]*\)".*/\1/')\""
done
has "\"applied_to\": [$applied]}"
pass

case=aqua_no_overlay_unchanged
analyze "$A" inventory --analyzer-id drydock-objc-parity; measured
want _close_one _close unsupported
hasnt '"spi"'; hasnt '"overlays"'
pass

analyze "$M" inventory --overlay "$OV"; measured
while read -r image method; do
  case="aqua_both_ways private $method"; sel=${method#* }
  want _private_sends "$sel" spi "\"overlay $NAME: $method resolves to ${method% *} in $image, $UNDECLARED"
  pass
done <<EOF
WebKit -WKWebView _webProcessIdentifier
WebKit +WKProcessPool _sharedProcessPool
WebKit +WKWebsiteDataStore _allWebsiteDataTypesIncludingPrivate
WebKit -WKPreferences _developerExtrasEnabled
WebKit +WKWebViewConfiguration _isValidCustomScheme:
JavaScriptCore -JSContext _debuggerRunLoop
WebKitLegacy +WebView _standardUserAgentWithApplicationName:
EOF
while read -r image method; do
  case="aqua_both_ways public $method"; sel=${method#* }
  want _public_sends "$sel" floor-supported "\"overlay $NAME: $method in $image\""
  pass
done <<EOF
WebKit -WKWebView loadRequest:
WebKit +WKWebView handlesURLScheme:
WebKit +WKWebsiteDataStore defaultDataStore
WebKit -WKPreferences minimumFontSize
WebKit +WKContentWorld pageWorld
WebKit -WKWebViewConfiguration copyWithZone:
JavaScriptCore -JSContext evaluateScript:
WebKitLegacy -WebView mainFrame
EOF

# The 10.9 SDK declares these two initialisers id, Aqua's own Headers instancetype.
case=aqua_signature_replaces_floor
want _typed_sends stopLoading: floor-supported "\"overlay $NAME: -WebView stopLoading: in WebKitLegacy"
want _typed_sends evaluateScript: floor-supported "\"overlay $NAME: -JSContext evaluateScript: in JavaScriptCore\""
pass

case=aqua_unavailable
want _unavailable_sends isLookToScrollEnabled spi \
  "\"overlay $NAME: -WKPreferences isLookToScrollEnabled resolves to -WKPreferences in WebKit, which WKPreferences declares unavailable\""
[ "$(findings _unavailable_sends alloc | grep -c 'none of its Headers declares class WKImmersiveEnvironment available"')" = 1 ] ||
  fail 'a class its header marks unavailable is taken as public'
pass

passed=1
echo 'PASS: objc-aqua-webkit-test.sh'
