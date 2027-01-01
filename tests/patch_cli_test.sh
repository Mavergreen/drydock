#!/bin/sh
# platform: host-agnostic -- drydock-patch's verbs over tiny thin and fat Mach-O images built here (tests/patch_image.c
#   and makefat) and manifests this test writes, under a temp --root; the images are never run, and no live /System
#   is touched
#   usage: patch_cli_test.sh   (DRYDOCK_PATCH names the drydock-patch to run, DRYDOCK_MAKEFAT the makefat, and
#          DRYDOCK_PATCH_IMAGE the image writer)
set -u
: "${DRYDOCK_PATCH:?names the built drydock-patch (CTest sets it)}"
: "${DRYDOCK_MAKEFAT:?names the built makefat (CTest sets it)}"
: "${DRYDOCK_PATCH_IMAGE:?names the built patch_image (CTest sets it)}"
P=$DRYDOCK_PATCH
T=$(mktemp -d "${TMPDIR:-/tmp}/patch-cli.XXXXXX") || exit 1
passed=
trap 'rc=$?; chmod -R u+rwx "$T" 2>/dev/null; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM
fail=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=$((fail + 1)); }
sha() { s=$(shasum -a 256 <"$1" 2>/dev/null || sha256sum <"$1"); echo "${s%% *}"; }
hexat() { od -An -tx1 -v -j "$2" -N "$3" "$1" | tr -d ' \n'; }   # FILE OFFSET LENGTH: lowercase hex
put() { printf "$3" | dd of="$1" bs=1 seek="$2" conv=notrunc 2>/dev/null; }   # FILE OFFSET OCTAL-ESCAPED-BYTES
# expect WANT LABEL CMD...: runs CMD, leaving its output in $T/out and $T/err
expect() {
  want=$1 label=$2; shift 2
  "$@" >"$T/out" 2>"$T/err"; rc=$?
  if [ "$rc" = "$want" ]; then ok "$label (exit $rc)"; else bad "$label: exit $rc, not $want"; cat "$T/err" >&2; fi
}
has() { grep -qxF -- "$2" "$1" && ok "$3" || { bad "$3"; sed 's/^/  | /' "$1" >&2; }; }

# Fixtures: a thin x86_64 image and a fat i386+x86_64 one. makefat aligns both slices to 4096, so they start at
# 0x1000 and 0x2000.
mkdir "$T/img"
"$DRYDOCK_PATCH_IMAGE" x86_64 "$T/img/thin" && "$DRYDOCK_PATCH_IMAGE" i386 "$T/img/s0" && "$DRYDOCK_PATCH_IMAGE" x86_64 "$T/img/s1" \
  && "$DRYDOCK_MAKEFAT" "$T/img/fat" "$T/img/s0" 7 3 12 "$T/img/s1" 0x01000007 3 12 \
  || { echo "FAIL: cannot build the images"; exit 1; }
[ "$(hexat "$T/img/fat" 4096 4)" = cefaedfe ] && [ "$(hexat "$T/img/fat" 8192 4)" = cffaedfe ] \
  || { echo "FAIL: the fat image's slices are not where this test expects"; exit 1; }
S0=4096 S1=8192

# Result images, by patching copies.
cp "$T/img/thin" "$T/thin.new" && put "$T/thin.new" 320 '\220\220'
cp "$T/img/fat" "$T/fat.new" && put "$T/fat.new" $((S0 + 320)) '\221\221' && put "$T/fat.new" $((S1 + 324)) '\314\314' \
  && put "$T/fat.new" $((S1 + 352)) '\335\335'

mkmanifest() {  # OUT TARGET BASEFILE RESULTFILE HUNKS: HUNKS is the group and hunk lines
  {
    printf 'format drydock-patch 1\ntarget %s\nsource o/r@abc a.txt:1\n' "$2"
    printf 'base sha256 %s 13F1911\nresult sha256 %s\nsignature unchanged\n' "$(sha "$3")" "$(sha "$4")"
    printf '%s\n' "$5"
  } >"$1"
}
mkmanifest "$T/thin.dpatch" /System/Library/Thin/thin "$T/img/thin" "$T/thin.new" "group CVE-2014-0001 ALAC
hunk x86_64 0x140 $(hexat "$T/img/thin" 320 2) 9090"
mkmanifest "$T/fat.dpatch" /System/Library/Fat/fat "$T/img/fat" "$T/fat.new" "group CVE-2014-0002 CVE-2014-0003
hunk i386 0x140 $(hexat "$T/img/fat" $((S0 + 320)) 2) 9191
hunk x86_64 0x144 $(hexat "$T/img/fat" $((S1 + 324)) 2) cccc
group
hunk x86_64 0x160 $(hexat "$T/img/fat" $((S1 + 352)) 2) dddd"

R=$T/root
fresh() { rm -rf "$R"; mkdir -p "$R/System/Library/Thin" "$R/System/Library/Fat"; cp "$T/img/thin" "$R/System/Library/Thin/thin"; cp "$T/img/fat" "$R/System/Library/Fat/fat"; }
fresh
TH=$R/System/Library/Thin/thin FA=$R/System/Library/Fat/fat

# Usage.
expect 2 "bare run" "$P"
grep -q '^usage: drydock-patch ' "$T/err" && ok "bare run prints usage on stderr" || bad "bare run printed no usage"
[ ! -s "$T/out" ] && ok "bare run writes nothing to stdout" || bad "bare run wrote to stdout"
expect 2 "an unknown verb" "$P" --root "$R" frobnicate "$T/thin.dpatch"
expect 2 "a verb with no manifest" "$P" --root "$R" status
expect 2 "--root with no verb" "$P" --root "$R"
expect 0 "--version" "$P" --version
grep -q '^drydock-patch ' "$T/out" && ok "--version names the tool" || bad "--version printed '$(cat "$T/out")'"

# Manifests: unreadable is 2, refused is 1, and either stops everything before a target is read.
expect 2 "a manifest that does not exist" "$P" --root "$R" status "$T/nope.dpatch"
printf 'format drydock-patch 1\nbogus\n' >"$T/bad.dpatch"
expect 1 "a refused manifest beside a good one" "$P" --root "$R" apply "$T/thin.dpatch" "$T/bad.dpatch"
grep -q "bad.dpatch:2:" "$T/err" && ok "the refusal names FILE:LINE" || bad "the refusal does not name bad.dpatch:2: $(cat "$T/err")"
[ "$(sha "$TH")" = "$(sha "$T/img/thin")" ] && ok "a refused manifest left the good one's target alone" || bad "a target changed"

# Provenance is opt-in before status. A later --provenance is still a filename.
cp "$T/thin.dpatch" "$T/--provenance"
(cd "$T" && "$P" --root "$R" status --provenance) >"$T/out" &&
  printf '%s base %s\n' "$TH" "$(sha "$TH")" | cmp -s - "$T/out" || bad "literal manifest name"
report() { "$P" --root "$R" --provenance status "$@"; }
expect 2 "report needs a manifest" report
for verb in verify apply remove; do
  expect 2 "report rejects $verb" "$P" --root "$R" --provenance "$verb" "$T/thin.dpatch"
done
expect 1 "invalid report input" report "$T/thin.dpatch" "$T/bad.dpatch"
[ "$(cat "$T/err")" = "drydock-patch: input 2: invalid manifest" ] || bad "unsafe parse diagnostic"
expect 2 "missing report input" report "$T/missing"
[ "$(cat "$T/err")" = "drydock-patch: input 1: cannot load manifest" ] || bad "unsafe load diagnostic"
expect 0 "base report" report "$T/thin.dpatch"
cp "$T/out" "$T/base"
tab=$(printf '\t')
has "$T/base" "manifest_sha256$tab$(sha "$T/thin.dpatch")" "exact manifest bytes"
has "$T/base" "state${tab}base" "observed base"
cp -R "$R" "$T/second"
touch -t 200101010101 "$T/second/System/Library/Thin/thin"
touch -t 200101010102 "$T/stamp"
chmod -R a-w "$T/second"
find "$T/second" -print | sort >"$T/tree"
LC_ALL=C "$P" --root "$T/second" --provenance status "$T/--provenance" | cmp -s - "$T/base" || bad "read-only copy differs"
find "$T/second" -print | sort | cmp -s - "$T/tree" || bad "report changed tree"
[ -z "$(find "$T/second/System/Library/Thin/thin" -newer "$T/stamp")" ] || bad "report wrote target"
printf '# comment' >>"$T/--provenance"
expect 0 "changed comment without final newline" report "$T/--provenance"
has "$T/out" "manifest_sha256$tab$(sha "$T/--provenance")" "changed manifest identity"
expect 1 "two descriptions of one target" report "$T/thin.dpatch" "$T/--provenance"
[ ! -s "$T/out" ] || bad "ambiguous report"
[ "$(cat "$T/err")" = "input 2: same target as input 1" ] || bad "unsafe duplicate diagnostic"
rm "$FA"
expect 2 "read error takes precedence over duplicate" report "$T/thin.dpatch" "$T/--provenance" "$T/fat.dpatch"
cp "$T/img/fat" "$FA"
sed 's/^source .*/source "a b" "c d"/' "$T/thin.dpatch" >"$T/quoted"
expect 0 "quoted fields" report "$T/quoted"
has "$T/out" "source${tab}a%20b" "source preserves spaces"
has "$T/out" "terms${tab}c%20d" "terms preserve spaces"

# The thin target's life: base, patched, base.
expect 0 "status at base" "$P" --root "$R" status "$T/thin.dpatch"
has "$T/out" "$TH base $(sha "$T/img/thin")" "status says base, with the hash"
expect 0 "verify at base" "$P" --root "$R" verify "$T/thin.dpatch"
has "$T/out" "hunk 1 x86_64 0x140 2 __TEXT,__text" "verify prints the hunk line"
grep -q '^group 1 (1 hunk): CVE-2014-0001 ALAC$' "$T/out" && ok "verify prints the group line" || bad "verify's group line: $(cat "$T/out")"
[ "$(sha "$TH")" = "$(sha "$T/img/thin")" ] && ok "verify wrote nothing" || bad "verify changed the target"
expect 0 "apply" "$P" --root "$R" apply "$T/thin.dpatch"
[ "$(sha "$TH")" = "$(sha "$T/thin.new")" ] && ok "apply produced the result bytes" || bad "apply did not produce the result"
expect 0 "status after apply" "$P" --root "$R" status "$T/thin.dpatch"
has "$T/out" "$TH patched $(sha "$T/thin.new")" "status says patched"
expect 0 "mixed report" report "$T/thin.dpatch" "$T/fat.dpatch"
[ "$(grep "^state$tab" "$T/out")" = "$(printf 'state\tpatched\nstate\tbase')" ] || bad "mixed states or order"
[ "$(grep "^hunks$tab" "$T/out")" = "$(printf 'hunks\t1\tx86_64\t1\nhunks\t1\tx86_64\t1\nhunks\t1\ti386\t1\nhunks\t2\tx86_64\t1')" ] || bad "thin and fat counts"
has "$T/out" "observed_sha256$tab$(sha "$TH")" "measured patched bytes"
expect 0 "apply again" "$P" --root "$R" apply "$T/thin.dpatch"
grep -q 'already applied' "$T/out" && ok "a second apply says already applied" || bad "no 'already applied': $(cat "$T/out")"
expect 0 "verify at result" "$P" --root "$R" verify "$T/thin.dpatch"
expect 0 "remove" "$P" --root "$R" remove "$T/thin.dpatch"
[ "$(sha "$TH")" = "$(sha "$T/img/thin")" ] && ok "remove restored the base bytes" || bad "remove did not restore the base"
expect 0 "status after remove" "$P" --root "$R" status "$T/thin.dpatch"
has "$T/out" "$TH base $(sha "$T/img/thin")" "status says base again"
expect 0 "report after remove" report "$T/thin.dpatch"
cmp -s "$T/base" "$T/out" || bad "restored bytes differ from base report"
expect 0 "remove again" "$P" --root "$R" remove "$T/thin.dpatch"
grep -q 'already removed' "$T/out" && ok "a second remove says already removed" || bad "no 'already removed'"
[ "$(ls "$R/System/Library/Thin")" = thin ] && ok "no staging file left beside the target" || bad "left: $(ls "$R/System/Library/Thin")"

# Fat target, two manifests in one run; verify's per-hunk and per-group lines.
expect 0 "verify, thin and fat" "$P" --root "$R" verify "$T/thin.dpatch" "$T/fat.dpatch"
[ "$(grep -c '^hunk ' "$T/out")" = 4 ] && ok "one hunk line per hunk" || bad "hunk lines: $(grep -c '^hunk ' "$T/out")"
[ "$(grep -c '^group ' "$T/out")" = 3 ] && ok "one line per group" || bad "group lines: $(grep -c '^group ' "$T/out")"
has "$T/out" "hunk 1 i386 0x140 2 __TEXT,__text" "the i386 hunk is named by its arch"
grep -q '^group 2 (1 hunk): (no labels)$' "$T/out" && ok "a group with no labels says so" || bad "group 2: $(cat "$T/out")"
expect 0 "apply, thin and fat" "$P" --root "$R" apply "$T/thin.dpatch" "$T/fat.dpatch"
[ "$(sha "$FA")" = "$(sha "$T/fat.new")" ] && [ "$(sha "$TH")" = "$(sha "$T/thin.new")" ] && ok "both targets are at their results" || bad "a target is not at its result"
expect 0 "remove, thin and fat" "$P" --root "$R" remove "$T/thin.dpatch" "$T/fat.dpatch"
[ "$(sha "$FA")" = "$(sha "$T/img/fat")" ] && [ "$(sha "$TH")" = "$(sha "$T/img/thin")" ] && ok "both targets are back at base" || bad "a target is not at base"

# A target at neither hash: status says other and exits 1; apply refuses and writes nothing.
put "$FA" 600 '\001'
before=$(sha "$FA")
expect 1 "status of a target at neither hash" "$P" --root "$R" status "$T/fat.dpatch"
grep -q "^$FA other " "$T/out" && ok "status says other" || bad "status: $(cat "$T/out")"
expect 1 "apply to a target at neither hash" "$P" --root "$R" apply "$T/thin.dpatch" "$T/fat.dpatch"
[ "$(sha "$FA")" = "$before" ] && [ "$(sha "$TH")" = "$(sha "$T/img/thin")" ] && ok "the refusal wrote nothing, not even the good target" || bad "something was written"

expect 1 "foreign bytes" report "$T/fat.dpatch"
has "$T/out" "state${tab}other" "other state"
has "$T/out" "observed_sha256$tab$before" "foreign digest"
report "$T/fat.dpatch" >&- 2>"$T/err"
[ "$?" = 2 ] || bad "output failure must override other"
rm "$FA"
expect 2 "partial report" report "$T/thin.dpatch" "$T/fat.dpatch"
[ "$(cat "$T/err")" = "input 2: cannot read target" ] || bad "unsafe target diagnostic"
cmp -s "$T/base" "$T/out" || bad "missing target lost readable report"

# Review Focus 3: a target in a directory its owner cannot write to is refused at the stage with a reason, nothing written.
fresh
if [ "$(id -u)" = 0 ]; then
  echo "SKIP the read-only directory case: root writes through mode 555"
else
  chmod 555 "$R/System/Library/Thin"
  expect 1 "apply into a read-only directory" "$P" --root "$R" apply "$T/thin.dpatch"
  [ "$(sha "$TH")" = "$(sha "$T/img/thin")" ] && ok "the target is unchanged" || bad "the target changed"
  # The reason comes from atomic_write's perror, then the engine names the target and says nothing was written.
  grep -q 'Permission denied' "$T/err" && grep -q 'nothing was written' "$T/err" && ok "stderr gives the reason and says nothing was written" || { bad "stderr: $(cat "$T/err")"; }
  chmod 755 "$R/System/Library/Thin"
fi

# A symlinked target is refused.
fresh
mv "$TH" "$T/elsewhere" && ln -s "$T/elsewhere" "$TH"
expect 1 "apply to a symlink" "$P" --root "$R" apply "$T/thin.dpatch"
[ -L "$TH" ] && ok "the symlink is still a symlink" || bad "the symlink was replaced"

# Staged-only format drydock-patch 2 (temp root with spaces, no live fallback, --provenance refused).
if [ -n "${DRYDOCK_PATCH_MKBSDIFF:-}" ]; then
  VR="$T/staged v2 root"
  VP="$T/v2 payloads"
  VT="$T/v2 tx file"
  VM="$T/v2 set.dpatch"
  mkdir -p "$VR/usr/lib" "$VP"
  # The same entitled input loses its signature in both formats. Only v1
  # inspects the original slices. Hide the final LC_CODE_SIGNATURE via ncmds.
  "$DRYDOCK_CODESIGN_IMAGE" sandbox "$T/v2-old" || exit 1
  cp "$T/v2-old" "$T/unsigned" && put "$T/unsigned" 16 '\010' || exit 1
  mkmanifest "$T/v1-signed" /usr/lib/dep.bin "$T/v2-old" "$T/unsigned" "group
hunk x86_64 0x10 09 08"
  sed 's/^signature unchanged$/signature removed/' "$T/v1-signed" >"$T/v1-loss"
  cp "$T/v2-old" "$VR/usr/lib/dep.bin" || exit 1
  expect 0 "v1 entitlement preflight" "$P" --root "$VR" verify "$T/v1-loss"
  has "$T/err" "$VR/usr/lib/dep.bin [x86_64] warning: removing this signature would discard entitlements including com.apple.security.app-sandbox (true)" "v1 warns"
  cp "$T/img/thin" "$T/v2-new" || exit 1
  printf 'HELPER-BYTES' >"$VP/helper.bin"
  "$DRYDOCK_PATCH_MKBSDIFF" "$T/v2-old" "$T/v2-new" "$VP/dep-fwd.bsdiff" || { echo "FAIL: mkbsdiff fwd"; exit 1; }
  "$DRYDOCK_PATCH_MKBSDIFF" "$T/v2-new" "$T/v2-old" "$VP/dep-rev.bsdiff" || { echo "FAIL: mkbsdiff rev"; exit 1; }
  {
    printf 'format drydock-patch 2\nset cli-v2\nsource o/r@abc notes:1\nbuild 13F1911\n'
    printf 'target /usr/lib/dep.bin after=helper\nid dep\nop delta\n'
    printf 'base sha256 %s %s\nresult sha256 %s %s\n' "$(sha "$T/v2-old")" "$(wc -c <"$T/v2-old" | tr -d ' ')" "$(sha "$T/v2-new")" "$(wc -c <"$T/v2-new" | tr -d ' ')"
    printf 'signature removed\nentitlements strip\ndyld_cache_member no\n'
    printf 'payload forward dep-fwd.bsdiff %s %s\n' "$(wc -c <"$VP/dep-fwd.bsdiff" | tr -d ' ')" "$(sha "$VP/dep-fwd.bsdiff")"
    printf 'payload reverse dep-rev.bsdiff %s %s\n' "$(wc -c <"$VP/dep-rev.bsdiff" | tr -d ' ')" "$(sha "$VP/dep-rev.bsdiff")"
    printf 'target /usr/lib/helper.bin\nid helper\nop add\nbase absent\n'
    printf 'result sha256 %s %s\nsignature unchanged\ndyld_cache_member no\nownership dev.mavergreen.drogue\n' "$(sha "$VP/helper.bin")" "$(wc -c <"$VP/helper.bin" | tr -d ' ')"
    printf 'payload forward helper.bin %s %s\n' "$(wc -c <"$VP/helper.bin" | tr -d ' ')" "$(sha "$VP/helper.bin")"
  } >"$VM"

  # No live fallback; --root / refused; --provenance status refuses v2; --payload-dir refused on v1; mixed v1+v2 refused.
  expect 1 "v2 without --root refused" "$P" status "$VM"
  grep -q 'requires an explicit staged --root' "$T/err" && ok "v2 stderr requires --root" || bad "stderr: $(cat "$T/err")"
  expect 1 "v2 with --root / refused" "$P" --root / status "$VM"
  expect 1 "v2 with --provenance status refused" "$P" --root "$VR" --provenance status "$VM"
  grep -q 'unsupported manifest version' "$T/err" && ok "v2 provenance refusal names version" || bad "stderr: $(cat "$T/err")"
  expect 2 "--provenance with --payload-dir is usage error" "$P" --root "$VR" --payload-dir "$VP" --provenance status "$VM"
  expect 1 "v2 mixed with v1 refused" "$P" --root "$VR" --payload-dir "$VP" status "$VM" "$T/thin.dpatch"
  expect 2 "v1 with --payload-dir is usage error" "$P" --root "$R" --payload-dir "$VP" status "$T/thin.dpatch"
  expect 2 "--payload-dir missing value" "$P" --root "$VR" --payload-dir

  # status, verify (no writes), apply, idempotence, mixed state, remove, idempotence.
  expect 0 "v2 status at base" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" status "$VM"
  grep -q 'dep.bin base ' "$T/out" && grep -q 'helper.bin absent ' "$T/out" && ok "v2 status reports base and absent" || bad "out: $(cat "$T/out")"
  [ ! -e "$VT" ] && ok "v2 status wrote no tx record" || bad "v2 status created tx record"
  expect 0 "v2 verify at base" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" verify "$VM"
  [ ! -s "$T/err" ] || bad "v2 verify emitted a warning: $(cat "$T/err")"
  [ ! -e "$VT" ] && [ ! -e "$VR/usr/lib/helper.bin" ] && ok "v2 verify wrote nothing" || bad "v2 verify wrote files"
  expect 0 "v2 apply under spaced root" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" apply "$VM"
  [ ! -s "$T/err" ] || bad "v2 apply emitted a warning: $(cat "$T/err")"
  [ "$(sha "$VR/usr/lib/dep.bin")" = "$(sha "$T/v2-new")" ] && [ "$(sha "$VR/usr/lib/helper.bin")" = "$(sha "$VP/helper.bin")" ] && ok "v2 apply produced exact bytes" || bad "v2 apply bytes mismatch"
  expect 0 "v2 apply idempotent" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" apply "$VM"
  grep -q 'already applied' "$T/out" && ok "v2 second apply says already applied" || bad "out: $(cat "$T/out")"

  # Mixed state: dep back at base, helper still owned at result -> status 0 reports both, remove restores cleanly.
  cp "$T/v2-old" "$VR/usr/lib/dep.bin"
  expect 0 "v2 mixed state status" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" status "$VM"
  grep -q 'dep.bin base ' "$T/out" && grep -q 'helper.bin result .* owned' "$T/out" && ok "v2 status reports mixed state" || bad "out: $(cat "$T/out")"
  expect 0 "v2 remove from mixed state" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" remove "$VM"
  [ "$(sha "$VR/usr/lib/dep.bin")" = "$(sha "$T/v2-old")" ] && [ ! -e "$VR/usr/lib/helper.bin" ] && ok "v2 remove restored base and unlinked owned helper" || bad "v2 remove failed"
  expect 0 "v2 remove idempotent" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" remove "$VM"
  grep -q 'already removed' "$T/out" && ok "v2 second remove says already removed" || bad "out: $(cat "$T/out")"

  # Exit after the delta commits, before the add. Recover with the normal CLI.
  sed 's/ after=helper$//;s|^target /usr/lib/helper[.]bin$|& after=dep|' "$VM" >"$T/dep-first"
  expect 86 "interrupt before add" "$DRYDOCK_PATCH_INTERRUPT" --root "$VR" --payload-dir "$VP" --tx "$VT" apply "$T/dep-first"
  cmp "$T/v2-new" "$VR/usr/lib/dep.bin" && [ ! -e "$VR/usr/lib/helper.bin" ] || bad "wrong partial state"
  expect 0 "interrupted status" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" status "$T/dep-first"
  grep -q 'dep.bin result .* tx=pending' "$T/out" || bad "missing pending result"
  expect 0 "recover interrupted delta" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" remove "$T/dep-first"
  cmp "$T/v2-old" "$VR/usr/lib/dep.bin" && [ ! -e "$VR/usr/lib/helper.bin" ] || bad "inexact recovery"
  expect 0 "recovered status" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" status "$T/dep-first"
  grep -q 'dep.bin base .* tx=removed' "$T/out" || bad "recovery did not settle receipt"

  # Drift/foreign target exits 1 and refuses apply.
  printf 'DRIFT' >"$VR/usr/lib/dep.bin"
  expect 1 "v2 status on drift" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" status "$VM"
  grep -q 'foreign' "$T/out" && ok "v2 status says foreign" || bad "out: $(cat "$T/out")"
  expect 1 "v2 apply refuses drift" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" apply "$VM"
  cp "$T/v2-old" "$VR/usr/lib/dep.bin" || exit 1

  # Opposite order: the file exists, but the receipt proves only intent.
  expect 86 "interrupt after add" "$DRYDOCK_PATCH_INTERRUPT" --root "$VR" --payload-dir "$VP" --tx "$VT" apply "$VM"
  cp "$VT" "$T/pending" || exit 1
  for verb in status verify apply remove; do
    expect 1 "pending add refuses $verb" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" "$verb" "$VM"
    grep -q 'reconciliation required' "$T/err" || bad "$verb missing reconciliation diagnostic"
    if [ "$verb" = status ]; then
      grep -q 'helper.bin result .* unowned tx=pending' "$T/out" || bad "pending add treated as owned"
    fi
    cmp "$T/pending" "$VT" && cmp "$T/v2-old" "$VR/usr/lib/dep.bin" &&
      cmp "$VP/helper.bin" "$VR/usr/lib/helper.bin" || bad "$verb changed ambiguous state"
  done

  # Neither half of the ownership proof alone is sufficient. A conflicting
  # second row must not let a single applied row override pending intent.
  sed "s/^phase${tab}pending$/phase${tab}committed/" "$T/pending" >"$T/phase-only"
  sed "/^op${tab}/s/${tab}pending$/${tab}applied/" "$T/pending" >"$T/row-only"
  cp "$T/phase-only" "$T/conflict" && grep "^op${tab}helper${tab}" "$T/row-only" >>"$T/conflict" || exit 1
  for tx in phase-only row-only conflict; do
    cp "$T/$tx" "$VT" || exit 1
    expect 1 "refuse $tx receipt" "$P" --root "$VR" --payload-dir "$VP" --tx "$VT" remove "$VM"
    grep -q 'reconciliation required' "$T/err" || bad "$tx missing reconciliation diagnostic"
    cmp "$T/$tx" "$VT" && cmp "$VP/helper.bin" "$VR/usr/lib/helper.bin" || bad "$tx changed ambiguous state"
  done
fi

[ "$fail" -eq 0 ] || { echo "$fail failed"; exit 1; }
passed=1
echo 'PASS: patch_cli_test.sh'
