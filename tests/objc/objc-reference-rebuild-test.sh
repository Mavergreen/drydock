#!/bin/sh
# platform: macOS-only -- real host libclang from the pinned clang22 over the pinned SDKs; skips (77) without them
# spec: scripts/objc-reference-set.sh header -- reference/objc is exactly what build makes from the committed
#       recipe and the committed capture, byte for byte, and every parse-failure exclusion reason ends with the
#       first error its header gives in its unit's translation unit. Each committed overlay is what overlay makes from its
#       recipe, on 10.9 alone: a recipe's floor-added libraries are that system's own.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
skip() { echo "SKIP objc_reference_rebuild: $*"; exit 77; }
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/err" ] || tail -15 "$T/err" >&2; exit 1; }
[ "$(uname -s)" = Darwin ] || skip 'the pinned clang22 libclang that parses the SDKs is a Mach-O'
# spec: build/msc.sh -- SHIPYARD_SCRIPTS, where shipyard's fetchers are (CTest passes it; a standalone run finds it).
. "$ROOT/build/msc.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-reference-rebuild-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
[ -n "${DRYDOCK_OBJC:-}" ] && [ -x "$DRYDOCK_OBJC" ] || fail 'DRYDOCK_OBJC (CTest passes it) names no built drydock-objc'
. "$HERE/lib/objc_staged_scripts.sh"
REFSET="$(stage_objc_scripts "$T/staged")/objc-reference-set.sh"
. "$HERE/lib/reference_inputs.sh"
INPUTS=$(reference_inputs_hash "$T/staged" "$HERE/objc-reference-rebuild-test.sh")
reference_stamp_check objc_reference_rebuild "$INPUTS"
REF="$ROOT/reference/objc"
RECIPE="$ROOT/reference/objc-recipes/mavericks-10.9.recipe"
PREFIX=${MAVERGREEN_OBJC_CLANG_PREFIX:-}
if [ -z "$PREFIX" ]; then
  case "$(uname -m)" in x86_64) short=clang22; flavor=native ;; arm64) short=clang22-cross; flavor=cross ;; *) skip "no pinned clang22 for $(uname -m)" ;; esac
  version=$(tr -d '[:space:]' <"$ROOT/components/objc-reference-clang/version")
  PREFIX=$(sh "$SHIPYARD_SCRIPTS/fetch_product_pkg.sh" --asset "mavericks-clang-22-$flavor-$version.pkg" "$short" "$version" \
    "${MAVERICKS_BUILD_ROOT:-${TMPDIR:-/tmp}/mm-build}/objc-reference-$short-$version" 2>"$T/err") || skip "the pinned $short $version cannot be fetched"
fi
for a in $(awk '$1 == "floor-sdk-arch" || $1 == "newer-sdk-arch" { print $2 }' "$RECIPE"); do
  sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch "$a" >/dev/null 2>"$T/err" || skip "the pinned $a SDK cannot be fetched"
done
mkdir "$T/capture"
cp "$REF/floor-runtime.tsv" "$REF/cluster-witnesses.json" "$T/capture/"
sh "$REFSET" build --recipe "$RECIPE" --clang-prefix "$PREFIX" --runtime "$T/capture" --output "$T/rebuilt" >"$T/out" 2>"$T/err" ||
  fail 'building from the committed recipe and capture failed'
diff -r "$T/rebuilt" "$REF" >"$T/diff" 2>&1 || fail "the rebuild from the committed recipe differs from reference/objc: $(head -20 "$T/diff")"
echo "objc-reference-rebuild: reference/objc rebuilds byte-identical from $RECIPE"
if [ "$(uname -r | cut -d. -f1)" = 13 ]; then
  n=0
  for o in "$ROOT/reference/objc-overlays"/*/; do
    o=${o%/}
    sh "$REFSET" overlay-verify --recipe "$ROOT/reference/objc-recipes/${o##*/}.recipe" --clang-prefix "$PREFIX" --references "$REF" "$o" >"$T/out" 2>"$T/err" ||
      fail "the overlay ${o##*/} is not what its recipe makes: $(head -20 "$T/out")"
    n=$((n + 1))
    echo "objc-reference-rebuild: reference/objc-overlays/${o##*/} is byte-identical from its recipe"
  done
  [ "$n" -gt 0 ] || fail 'no overlay to make again'
else echo 'objc-reference-rebuild: the overlays are not made again: that takes 10.9'
fi
. "$HERE/lib/objc_exclusion_check.sh"
exclusion_check "$(dirname "$REFSET")" "$RECIPE" "$PREFIX" "$T/ec" >"$T/flagged" 2>"$T/err" ||
  fail "exclusion reasons that do not state their header's first error in its unit: $(head -20 "$T/flagged")"
echo "objc-reference-rebuild: $(wc -l <"$T/ec/all" | tr -d ' ') parse-failure exclusion reasons end with their first error in their unit"
reference_stamp_write objc_reference_rebuild "$INPUTS"
passed=1
echo 'PASS: objc-reference-rebuild-test.sh'
