#!/bin/sh
# platform: host-agnostic -- hashes a hand-made staged tree; checks and writes stamps in a temp dir
# spec: tests/objc/lib/reference_inputs.sh header -- the hash moves with everything the reference tests can read and
#   with nothing else, and only a pass writes the stamp that lets the next run skip.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/refinputs.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

# A checkout: the libs a test sources, an unrelated file; a staged tree reaching shipyard's scripts and the
# checkout's tools and reference by links, as stage_objc_scripts lays it out; two tool binaries.
R="$T/root"
mkdir -p "$R/tests/lib" "$R/tests/objc/lib" "$R/tools" "$R/reference/objc" "$R/components/clang" "$T/shipyard" "$T/st/scripts" "$T/bin"
for f in tests/lib/a.sh tests/objc/lib/b.sh tools/inv.m reference/objc/x.tsv components/clang/version README.md; do echo "$f" > "$R/$f"; done
echo 'test body' > "$R/tests/objc/the-test.sh"
mkdir -p "$R/tests/objc/fixtures" "$R/build" "$T/receipts" "$T/cc/bin"
echo fx > "$R/tests/objc/fixtures/f.h"; echo msc > "$R/build/msc.sh"; echo r > "$T/receipts/com.apple.pkg.A.plist"
printf '#!/bin/sh\necho cc-1\n' > "$T/cc/bin/clang"; chmod +x "$T/cc/bin/clang"
echo fetch > "$T/shipyard/fetch_sdk.sh"
ln -s "$T/shipyard/fetch_sdk.sh" "$T/st/scripts/fetch_sdk.sh"
echo refset > "$T/st/scripts/objc-reference-set.sh"
for d in tools reference components; do ln -s "$R/$d" "$T/st/$d"; done
echo objc > "$T/bin/drydock-objc"; echo dmr > "$T/bin/drydock-macho-rewrite"

unset CLANG22 MAVERGREEN_OBJC_CLANG_PREFIX DRYDOCK_REFERENCE_STAMPS DRYDOCK_OBJC_FORCE  # ctest sets some; the cases below set and unset them
ROOT=$R; export DRYDOCK_HOST_CLANG="$T/cc/bin/clang" DRYDOCK_RECEIPTS="$T/receipts" DRYDOCK_OBJC="$T/bin/drydock-objc" DRYDOCK_MACHO_REWRITE="$T/bin/drydock-macho-rewrite" DRYDOCK_SYSTEM_VERSION="$T/SystemVersion.plist"
echo 13F1911 > "$DRYDOCK_SYSTEM_VERSION"
. "$HERE/objc/lib/reference_inputs.sh"
h() { reference_inputs_hash "$T/st" "$R/tests/objc/the-test.sh"; }
h0=$(h)
[ ${#h0} -eq 64 ] && pass "the hash is one sha256" || flunk "the hash is '$h0'"
[ "$(h)" = "$h0" ] && pass "the same inputs hash alike" || flunk "two hashes of the same inputs differ"

moves() {  # WHAT CMD: CMD changes an input, so the hash must move; it is then undone by the caller's next line
  eval "$2"; [ "$(h)" != "$h0" ] && pass "the hash moves with $1" || flunk "the hash ignores $1"
}
moves "a shipyard script reached through the stage's link" 'echo x >> "$T/shipyard/fetch_sdk.sh"'; echo fetch > "$T/shipyard/fetch_sdk.sh"
moves "a copied script" 'echo x >> "$T/st/scripts/objc-reference-set.sh"'; echo refset > "$T/st/scripts/objc-reference-set.sh"
moves "a file under reference/" 'echo x >> "$R/reference/objc/x.tsv"'; echo reference/objc/x.tsv > "$R/reference/objc/x.tsv"
moves "a new file under tools/" 'echo y > "$R/tools/new.m"'; rm "$R/tools/new.m"
moves "the clang pin" 'echo x >> "$R/components/clang/version"'; echo components/clang/version > "$R/components/clang/version"
moves "the test script" 'echo x >> "$R/tests/objc/the-test.sh"'; echo 'test body' > "$R/tests/objc/the-test.sh"
moves "a sourced test lib" 'echo x >> "$R/tests/objc/lib/b.sh"'; echo tests/objc/lib/b.sh > "$R/tests/objc/lib/b.sh"
moves "drydock-objc" 'echo x >> "$T/bin/drydock-objc"'; echo objc > "$T/bin/drydock-objc"
moves "drydock-macho-rewrite" 'echo x >> "$T/bin/drydock-macho-rewrite"'; echo dmr > "$T/bin/drydock-macho-rewrite"
moves "the host's OS build" 'echo 13F34 > "$DRYDOCK_SYSTEM_VERSION"'; echo 13F1911 > "$DRYDOCK_SYSTEM_VERSION"
h1=$(reference_inputs_hash "$T/no-such-stage" "$R/tests/objc/the-test.sh" 2>/dev/null); sleep 1
h2=$(reference_inputs_hash "$T/no-such-stage" "$R/tests/objc/the-test.sh" 2>/dev/null)
[ "$h1" != "$h2" ] && pass "an unreadable staged tree never hashes alike twice, so it never skips" || flunk "an unreadable stage hashes alike"
moves "a fixture beside the test" 'echo x >> "$R/tests/objc/fixtures/f.h"'; echo fx > "$R/tests/objc/fixtures/f.h"
moves "build/msc.sh" 'echo x >> "$R/build/msc.sh"'; echo msc > "$R/build/msc.sh"
moves "the host clang's version" 'printf "#!/bin/sh\\necho cc-2\\n" > "$T/cc/bin/clang"'; printf '#!/bin/sh\necho cc-1\n' > "$T/cc/bin/clang"
moves "the clang22 fixtures are built with" 'CLANG22=/other/clang22'; unset CLANG22
moves "an installed package (a system update keeping the OS build)" 'echo s > "$T/receipts/com.apple.pkg.B.plist"'; rm "$T/receipts/com.apple.pkg.B.plist"
moves "a clang prefix override" 'MAVERGREEN_OBJC_CLANG_PREFIX=/elsewhere'; unset MAVERGREEN_OBJC_CLANG_PREFIX
[ "$(h)" = "$h0" ] && pass "undoing each change restores the hash" || flunk "the hash did not return"
echo x >> "$R/README.md"
[ "$(h)" = "$h0" ] && pass "an unrelated file leaves the hash alone" || flunk "an unrelated file moved the hash"

# The stamp: none, so the check runs on; a pass writes it, so the next check skips (77); FORCE runs on.
check() { (reference_stamp_check the-test "$1") > "$T/out" 2>&1; }
unset DRYDOCK_REFERENCE_STAMPS
check "$h0"; rc=$?
[ "$rc" = 0 ] && pass "with no stamp directory (a run outside ctest) it runs" || flunk "no stamp dir: exit $rc"
reference_stamp_write the-test "$h0"
left=$(cd "$T" && for f in *; do case $f in (root|shipyard|st|bin|out|receipts|cc|SystemVersion.plist) ;; (*) echo "$f" ;; esac; done)
[ -z "$left" ] && [ ! -e the-test ] \
  && pass "with no stamp directory nothing is written" || flunk "a stamp was written somewhere without a stamp dir"
export DRYDOCK_REFERENCE_STAMPS="$T/stamps"
check "$h0"; rc=$?
[ "$rc" = 0 ] && pass "with no stamp yet it runs" || flunk "no stamp: exit $rc"
reference_stamp_write the-test "$h0"
check "$h0"; rc=$?
[ "$rc" = 77 ] && grep -q '^SKIP the-test: inputs unchanged since the pass at ' "$T/out" \
  && pass "after a pass, the same inputs skip, saying so" || flunk "same inputs: exit $rc, $(cat "$T/out")"
check "0000$h0"; rc=$?
[ "$rc" = 0 ] && pass "other inputs run" || flunk "other inputs: exit $rc"
DRYDOCK_OBJC_FORCE=1 check "$h0"; rc=$?
[ "$rc" = 0 ] && pass "DRYDOCK_OBJC_FORCE=1 runs" || flunk "force: exit $rc"

[ "$fails" = 0 ] || exit 1
passed=1
echo 'PASS: reference_inputs_test.sh'
