# platform: host-agnostic
# Sourced; needs ROOT, SHIPYARD_SCRIPTS, tests/lib/toolchain.sh, DRYDOCK_OBJC, REF (a reference set) and fail.
# Overlay stubs: small x86_64 dylibs with an overlay's install names, built from tests/objc/fixtures/overlay.

OVFX="$ROOT/tests/objc/fixtures/overlay"
OVSDK=$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch x86_64)
WEBKIT=/System/Library/Frameworks/WebKit.framework/Versions/A/WebKit
LEGACY=/System/Library/Frameworks/WebKit.framework/Versions/A/Frameworks/WebKitLegacy.framework/Versions/A/WebKitLegacy
NOPE=/System/Library/Frameworks/DrydockNope.framework/Versions/A/DrydockNope

# overlay_dylib OUT INSTALL ARGS...: a dylib of that install name.
# platform: env -i keeps CPATH and SDKROOT from steering the stub away from the pinned SDK. A stub's classes are partly
# declared, and some link against a stub of a library rather than the library.
overlay_dylib() {
  _out=$1 _install=$2; shift 2
  env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$OVSDK" -mmacosx-version-min=10.9 -O1 -w -dynamiclib \
    -install_name "$_install" -o "$_out" "$@" || fail "overlay_dylib $_out: build"
}

# overlay_stubs OUT: OUT/WebKit, which re-exports OUT/WebKitLegacy, and OUT/Orphan, which loads OUT/DrydockNope.
overlay_stubs() {
  mkdir -p "$1"
  overlay_dylib "$1/WebKitLegacy" "$LEGACY" "$OVFX/stub-legacy.m" -framework Foundation -lobjc
  overlay_dylib "$1/WebKit" "$WEBKIT" "$OVFX/stub-webkit.m" -framework AppKit -framework Foundation -lobjc \
    -Wl,-reexport_library,"$1/WebKitLegacy"
  overlay_dylib "$1/DrydockNope" "$NOPE" -DNOPE "$OVFX/stub-orphan.m" -framework Foundation -lobjc
  overlay_dylib "$1/Orphan" /System/Library/Frameworks/DrydockOrphan.framework/Versions/A/Orphan "$OVFX/stub-orphan.m" \
    -framework Foundation -lobjc "$1/DrydockNope"
}

# fixture_overlay OUT NAME FILE...: OUT/NAME, the facts of FILE..., with the fixture's public declarations beside them.
fixture_overlay() {
  _dir=$1/$2; shift 2
  for _f in "$@"; do set -- "$@" --image "$_f"; shift; done
  "$DRYDOCK_OBJC" overlay-facts --references "$REF" "$@" --output "$_dir" || fail "fixture_overlay $_dir: overlay-facts"
  cp "$OVFX/public.tsv" "$OVFX/overlay-signatures.tsv" "$_dir/"
}
