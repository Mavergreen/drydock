#!/bin/sh
# platform: host-agnostic -- reads committed files; fetches nothing and never skips
# spec: components/aquawebkit/version names the Aqua WebKit whose overlay is committed. Only a Mac regenerates an overlay
#       (scripts/objc-reference-set.sh overlay), so a bump of the pin alone fails here, on every host, until one has.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-overlay-pin-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
sha() { shasum -a 256 "$1" | cut -c1-64; }

# tied CHECKOUT: 0, or 1 having said what does not match its pin.
tied() (
  no() { echo "$*"; exit 1; }
  # KEY's string in the manifest at any depth, and in its source
  text() { sed -n "s/^ *\"$1\": \"\\([^\"]*\\)\",*\$/\\1/p" "$m"; }
  from() { sed -n '/^  "source": {$/,/^  }/p' "$m" | sed -n "s/^    \"$1\": \"\\([^\"]*\\)\",\$/\\1/p"; }
  version=$(sed -n 's/^VERSION=//p' "$1/components/aquawebkit/version") pinned=$(sed -n 's/^SHA256=//p' "$1/components/aquawebkit/version")
  [ -n "$version" ] && [ -n "$pinned" ] || no 'the pin has no VERSION or SHA256'
  name=aqua-webkit-$version
  m="$1/reference/objc-overlays/$name/manifest.json" r="$1/reference/objc-recipes/$name.recipe"
  [ -f "$m" ] && [ -f "$r" ] || no "no overlay or no recipe $name"
  dirs=$(ls -A "$1/reference/objc-overlays")
  [ "$dirs" = "$name" ] || no "reference/objc-overlays holds $(echo $dirs), not $name alone"
  row=$(sh "$1/tests/lib/pinned-input.sh" row "Aqua.WebKit-$version.dmg") || no 'no pinned input'
  [ "$(text name)" = "$name" ] || no "the manifest's name is $(text name)"
  [ "$(from sha256)" = "$pinned" ] || no "the manifest's source.sha256 is $(from sha256), the pin's $pinned"
  [ "$(from url)" = "$(printf '%s\n' "$row" | cut -f2)" ] || no "the manifest's source.url is $(from url)"
  [ "$(from input)" = "Aqua.WebKit-$version.dmg" ] || no "the manifest's source.input is $(from input)"
  grep -Fx "name $name" "$r" >/dev/null && grep -Fx "input Aqua.WebKit-$version.dmg" "$r" >/dev/null || no "the recipe $name names another release"
  prelude=$(sed -n 's/^prelude //p' "$r")
  grep -F "\"prelude\": {\"name\": \"$prelude\", \"sha256\": \"$(sha "$1/reference/objc-recipes/$prelude")\"}" "$m" >/dev/null || no "the prelude is not the manifest's"
  [ "$(text floor_manifest_sha256)" = "$(sha "$1/reference/objc/manifest.json")" ] || no 'the overlay was made against another reference/objc'
)

why=$(tied "$ROOT") || { echo "FAIL: $why: regenerate the overlay on 10.9 with scripts/objc-reference-set.sh overlay" >&2; exit 1; }
echo 'PASS: overlay_pin'

# copied CASE: $T/root, a copy of this checkout, which is tied.
copied() {
  rm -rf "$T/root"
  mkdir -p "$T/root/tests"
  cp -R "$ROOT/components" "$ROOT/reference" "$T/root/"
  cp -R "$ROOT/tests/lib" "$ROOT/tests/data" "$T/root/tests/"
  why=$(tied "$T/root") || { echo "FAIL: $1: an unchanged copy is refused: $why" >&2; exit 1; }
}
# refused CASE FRAGMENT: $T/root is not tied, and says why.
refused() {
  if why=$(tied "$T/root" 2>&1); then echo "FAIL: $1: not refused" >&2; exit 1; fi
  case "$why" in *"$2"*) echo "PASS: $1" ;; *) echo "FAIL: $1: says '$why', not '$2'" >&2; exit 1 ;; esac
}
# broken CASE FILE SED FRAGMENT: refused with FILE edited.
broken() {
  copied "$1"
  sed "$3" "$T/root/$2" >"$T/edited"
  ! cmp -s "$T/edited" "$T/root/$2" || { echo "FAIL: $1: $2 is unchanged" >&2; exit 1; }
  cp "$T/edited" "$T/root/$2"
  refused "$1" "$4"
}
version=$(sed -n 's/^VERSION=//p' "$ROOT/components/aquawebkit/version")
O=reference/objc-overlays/aqua-webkit-$version/manifest.json R=reference/objc-recipes/aqua-webkit-$version
broken overlay_pin_version_bump components/aquawebkit/version 's/^VERSION=.*/&.1/' "no overlay or no recipe aqua-webkit-$version.1"
broken overlay_pin_sha256_change components/aquawebkit/version 's/^SHA256=.*/SHA256=0000000000000000000000000000000000000000000000000000000000000000/' "source.sha256 is"
broken overlay_pin_name $O 's/^  "name": .*/  "name": "other",/' "the manifest's name is other"
broken overlay_pin_url $O 's|"url": "|&x|' "source.url is x"
broken overlay_pin_input $O 's|"input": "|&x|' "source.input is x"
broken overlay_pin_recipe $R.recipe 's/^input .*/&x/' 'names another release'
broken overlay_pin_prelude $R.h '1s/$/ /' "the prelude is not the manifest's"
broken overlay_pin_floor reference/objc/manifest.json '1s/$/ /' 'against another reference/objc'
for d in aqua-webkit-1.0 .objc-reference.XXXXXX; do
  copied "overlay_pin_leftover $d"; mkdir "$T/root/reference/objc-overlays/$d"
  refused "overlay_pin_leftover $d" "$d"
done
passed=1
echo 'PASS: objc-overlay-pin-test.sh'
