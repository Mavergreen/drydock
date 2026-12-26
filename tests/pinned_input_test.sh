#!/bin/sh
# platform: host-agnostic -- fetches files this test wrote, by file:// URL, through a copy of the script
# spec: tests/lib/pinned-input.sh header -- a component's input is fetched by name at its pin's version and digest, and
#       fetch-all, which every release runs, never fetches one.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/pinned-input-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/err" ] || cat "$T/err" >&2; exit 1; }
sha() { shasum -a 256 "$1" | cut -c1-64; }
TAB=$(printf '\t')
R="$T/root"
mkdir -p "$R/tests/lib" "$R/tests/data" "$R/components/thing" "$T/up/1.2" "$T/up/1.3"
cp "$ROOT/tests/lib/pinned-input.sh" "$R/tests/lib/"
echo verdict >"$T/up/verdict"; echo one >"$T/up/1.2/thing.dmg"; echo two >"$T/up/1.3/thing.dmg"
echo "verdict.jar${TAB}file://$T/up/verdict${TAB}$(sha "$T/up/verdict")${TAB}8" >"$R/tests/data/verdict-inputs.tsv"
echo "thing-{VERSION}.dmg${TAB}file://$T/up/{VERSION}/thing.dmg${TAB}thing" >"$R/tests/data/component-inputs.tsv"
export DRYDOCK_INPUT_CACHE="$T/cache"
unset DRYDOCK_REQUIRE_INPUTS
pin() { printf 'VERSION=%s\nSHA256=%s\n' "$1" "$2" >"$R/components/thing/version"; }
run() { rc=0; sh "$R/tests/lib/pinned-input.sh" "$@" >"$T/out" 2>"$T/err" || rc=$?; }
refused() {  # refused WHAT STATUS FRAGMENT ARGS...
  _what=$1 _rc=$2 _frag=$3; shift 3
  run "$@"
  [ "$rc" = "$_rc" ] || fail "$_what: exit $rc, want $_rc"
  grep -F -- "$_frag" "$T/err" >/dev/null || fail "$_what: does not say '$_frag'"
  [ ! -s "$T/out" ] || fail "$_what: printed $(cat "$T/out")"
}

pin 1.2 "$(sha "$T/up/1.2/thing.dmg")"
run row thing-1.2.dmg
[ "$rc" = 0 ] && [ "$(cat "$T/out")" = "thing-1.2.dmg${TAB}file://$T/up/1.2/thing.dmg${TAB}$(sha "$T/up/1.2/thing.dmg")${TAB}-" ] || fail "row thing-1.2.dmg: $(cat "$T/out")"
run fetch thing-1.2.dmg
[ "$rc" = 0 ] && [ "$(cat "$T/out")" = "$T/cache/thing-1.2.dmg" ] && cmp -s "$T/cache/thing-1.2.dmg" "$T/up/1.2/thing.dmg" || fail "fetch thing-1.2.dmg: exit $rc"
echo changed >"$T/cache/thing-1.2.dmg"
refused 'a cached file that is not the pinned one' 1 'is not thing-1.2.dmg' fetch thing-1.2.dmg
echo 'PASS: component_fetch'

refused 'a version the pin does not name' 2 'no row thing-1.3.dmg' fetch thing-1.3.dmg
pin 1.3 "$(sha "$T/up/1.2/thing.dmg")"
refused 'a bump of VERSION alone' 1 'is not thing-1.3.dmg' fetch thing-1.3.dmg
[ ! -e "$T/cache/thing-1.3.dmg" ] || fail 'a refused download is in the cache'
pin 1.3 "$(sha "$T/up/1.3/thing.dmg")"
run fetch thing-1.3.dmg
[ "$rc" = 0 ] || fail "a whole bump: exit $rc"
echo 'PASS: component_bump'

pin '1.3/..' "$(sha "$T/up/1.3/thing.dmg")"
refused 'a version that is no version' 1 'components/thing/version' fetch 'thing-1.3/...dmg'
pin 1.3 0123
refused 'a short digest' 1 'components/thing/version' fetch thing-1.3.dmg
echo 'SHA256=x' >"$R/components/thing/version"
refused 'a pin with no version' 1 'components/thing/version' fetch thing-1.3.dmg
rm "$R/components/thing/version"
refused 'no pin' 1 'components/thing/version' fetch thing-1.3.dmg
echo 'PASS: component_pin_malformed'

pin 1.2 "$(sha "$T/up/1.2/thing.dmg")"
rm -rf "$T/cache"
run fetch-all
[ "$rc" = 0 ] && [ "$(cat "$T/out")" = "$T/cache/verdict.jar" ] || fail "fetch-all: exit $rc, printed $(cat "$T/out")"
[ "$(ls -A "$T/cache")" = verdict.jar ] || fail "fetch-all fetched $(ls -A "$T/cache")"
[ "$(grep -c '^[^#]' "$ROOT/tests/data/component-inputs.tsv")" -ge 1 ] || fail 'the real component-inputs.tsv has no row'
grep -v '^#' "$ROOT/tests/data/component-inputs.tsv" | while read -r _ url _; do
  repo=${url%%/releases/*}
  ! grep -F "$repo/" "$ROOT/tests/data/verdict-inputs.tsv" >&2 || fail "verdict-inputs.tsv, which fetch-all reads, has a row from $repo"
done || exit 1
echo 'PASS: fetch_all_omits_components'
passed=1
echo 'PASS: pinned_input_test.sh'
