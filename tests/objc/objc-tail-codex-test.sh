#!/bin/sh
# platform: macOS-only -- runs the built drydock-objc on the codex-cli #52 artifact a maintainer names, a maintainer
#       test: it skips with exit 77 unless DRYDOCK_CODEX_ARTIFACT names a readable file.
# spec: src/objc/macho-reader.c tail_excuses -- aws-lc's four s2n-bignum tables, after a ret, are read through a lea
#       whose address the walk cannot clear: it first refuses each at an indexed stack read (slot-offset). Without
#       excuses the activation group's sweep meets the edwards table as a foreign entry; with
#       tests/objc/fixtures/codex-tail-excuses.json, pinned to these bytes, all four apply and name that refusal.
# With DRYDOCK_CODEX_INPUTS, a directory of its build's inputs (codex.json, its build evidence; recaulk, the Recaulk
# prefix it linked; codex.dSYM; codex-src, the prepared tree; codex-crates), both strict analyses run as shipyard's
# guard runs them; without it only the excuse lines are asserted.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
skip() { echo "SKIP objc_tail_codex: $*"; exit 77; }
fail() { echo "FAIL: $*" >&2; exit 1; }
A=${DRYDOCK_CODEX_ARTIFACT:-}
[ -n "$A" ] && [ -f "$A" ] && [ -r "$A" ] || skip 'DRYDOCK_CODEX_ARTIFACT does not name a readable file'
[ "$(shasum -a 256 "$A" | cut -c1-64)" = 5810320c081f10592fbad9fc164dcb799ad711365e4e22047411486b3dc9b328 ] ||
  fail "$A is not the #52 artifact the excuses pin"
REF=$ROOT/reference/objc
X=$ROOT/tests/objc/fixtures/codex-tail-excuses.json
REASON="first refusal: indexed stack read (slot-offset); later sinks not evaluated; constant table read by s2n-bignum hand-written asm; prover limit; see drydock-objc(1) LIMITS"
IDS='curve25519_x25519base curve25519_x25519base_alt edwards25519_scalarmulbase edwards25519_scalarmulbase_alt'
# sink ID: the movq (%rsp,%rax,8), %rax at which the walk first refuses ID's tail.
sink() {
  case $1 in
    curve25519_x25519base) echo 0x10f632d9a ;; curve25519_x25519base_alt) echo 0x10f6419d5 ;;
    edwards25519_scalarmulbase) echo 0x10f656fdd ;; edwards25519_scalarmulbase_alt) echo 0x10f665e1a ;;
  esac
}

T=$(mktemp -d "${TMPDIR:-/tmp}/objc-tail-codex.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
# The records scope the artifact by its path under --root, its own directory here, a literal name.
B=$(basename "$A")
case $B in *[\"\\*?[]*) fail "the artifact's name '$B' is not a literal JSON string" ;; esac
awk -v b="$B" -v k='"artifact_glob": "codex"' '{ i = index($0, k); if (i) $0 = substr($0, 1, i - 1) "\"artifact_glob\": \"" b "\"" substr($0, i + length(k)) } 1' \
  "$X" >"$T/x.json"
[ "$(grep -cF "\"artifact_glob\": \"$B\"" "$T/x.json")" = 4 ] || fail 'the fixture does not hold four records'
for id in $IDS; do printf '%s\t%s\t%s\n' "$T/x.json" "$id" "$REASON"; done >"$T/x.list"

# keys REPORT: each finding as SLICE@SITE[/INCOMING] SELECTOR, sorted; a receiver may close differently from one run to another.
keys() { sed -n 's/^ *{"id": "\([^@"]*\)@\(0x[0-9a-fx/]*\):.* \([^ "]*\)\]", "path": .*/\1@\2 \3/p' "$1" | LC_ALL=C sort; }
# analyze NAME [ARGS...]: a strict analysis of the artifact, report $T/NAME.json, stderr $T/NAME.err, exit $rc.
analyze() {
  an=$1; shift
  rc=0; "$DRYDOCK_OBJC" analyze --artifact "$A" --root "$(dirname "$A")" --references "$REF" --report "$T/$an.json" \
    --mode strict "$@" 2>"$T/$an.err" || rc=$?
}
I=${DRYDOCK_CODEX_INPUTS:-}
if [ -n "$I" ]; then
  for f in codex.json recaulk/share/recaulk/objc-source.receipt codex.dSYM codex-src codex-crates; do
    [ -e "$I/$f" ] || fail "DRYDOCK_CODEX_INPUTS has no $f"
  done
  # spec: build/msc.sh -- SHIPYARD_SCRIPTS, where shipyard's fetchers are (CTest passes it; a standalone run finds it).
  . "$ROOT/build/msc.sh" || fail 'no shipyard for the pinned SDK'
  SDK=$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch x86_64) || fail 'no pinned 10.9 SDK'
  set -- --build-evidence "$I/codex.json" --provider-prefix "$I/recaulk" --source-receipt "$I/recaulk/share/recaulk/objc-source.receipt" \
    --source-root "$I/codex-src" --crate-sources "$I/codex-crates" --sdk-root "$SDK" --dsym "$I/codex.dSYM"
  analyze base "$@"
  [ "$rc" = 4 ] || fail "without the excuses: exit $rc, want 4"
  grep -F 'provider-foreign-entry' "$T/base.json" | grep -F '(in _aws_lc_0_45_0_edwards25519_scalarmulbase)' >/dev/null ||
    fail "without the excuses: no aws-lc provider-foreign-entry; $(grep -c '^objc-compat: blocking: ' "$T/base.err") blocking"
  [ "$(grep -c '^objc-compat: blocking: .* unresolved: ' "$T/base.err")" = 23 ] &&
    [ "$(grep -c '^objc-compat: blocking: .* unsupported: ' "$T/base.err")" = 3 ] &&
    [ "$(grep -c '^objc-compat: blocking: ' "$T/base.err")" = 26 ] ||
    fail "without the excuses: $(grep -c '^objc-compat: blocking: ' "$T/base.err") blocking, want 23 unresolved and 3 unsupported"
  echo "without the excuses: exit $rc, 26 blocking (23 unresolved, 3 unsupported), the aws-lc foreign entry present"
  analyze excused "$@" --exceptions "$T/x.list"
  ! grep -F 'provider-foreign-entry' "$T/excused.json" >/dev/null || fail 'with the excuses: a foreign entry is still reported'
  grep -F '"errors": []' "$T/excused.json" >/dev/null || fail 'with the excuses: the report has errors'
  # The excuses only change verdicts: every finding of the run without them is still there, now none blocking.
  keys "$T/base.json" >"$T/base.keys"; keys "$T/excused.json" >"$T/excused.keys"
  [ "$(wc -l <"$T/base.keys" | tr -d ' ')" = 438 ] || fail "without the excuses: $(wc -l <"$T/base.keys" | tr -d ' ') findings, want 438"
  cmp -s "$T/base.keys" "$T/excused.keys" || fail "with the excuses: the findings differ: $(diff "$T/base.keys" "$T/excused.keys" | head -4 | tr '\n' ' ')"
  grep -F '"unsupported": 0, "unresolved": 0}' "$T/excused.json" >/dev/null || fail 'with the excuses: a finding is still blocking'
  echo "with the excuses: exit $rc, $(grep -c '^objc-compat: blocking: ' "$T/excused.err") blocking, no foreign entry"
else
  echo 'no DRYDOCK_CODEX_INPUTS: the excuse lines alone'
  analyze excused --exceptions "$T/x.list"
fi
for id in $IDS; do
  grep -F "objc-compat: deviation: $id applies to the tail of _aws_lc_0_45_0_$id " "$T/excused.err" |
    grep -F "it waives the walk's slot-offset at $(sink "$id"); its prefix leaves unreached padding 0, other 0; it also proves 44 other tails" >/dev/null ||
    fail "with the excuses: stderr says $(grep -F "deviation: $id " "$T/excused.err")"
done
if [ -n "$I" ]; then
  [ "$rc" = 0 ] && ! grep '^objc-compat: blocking: ' "$T/excused.err" >/dev/null ||
    fail "with the excuses: exit $rc, $(grep -c '^objc-compat: blocking: ' "$T/excused.err") blocking"
fi
passed=1
echo 'PASS: objc-tail-codex-test.sh'
