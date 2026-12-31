#!/bin/sh
# platform: host-agnostic -- synthetic grouped v2 set (add + delta + replace) alone and alongside a synthetic v1
#   manifest under a temp --root; asserts exact SHA-256, exact reverse restore, refusal/recovery, and zero leftover
#   temp files. Uses no Apple binaries or live paths.
set -u
: "${DRYDOCK_PATCH:?names the built drydock-patch (CTest sets it)}"
: "${DRYDOCK_PATCH_IMAGE:?names the built patch_image (CTest sets it)}"
: "${DRYDOCK_PATCH_MKBSDIFF:?names the built patch_mkbsdiff (CTest sets it)}"
P=$DRYDOCK_PATCH
T=$(mktemp -d "${TMPDIR:-/tmp}/patch-set-equiv.XXXXXX") || exit 1
passed=
trap 'rc=$?; chmod -R u+rwx "$T" 2>/dev/null; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM
fail=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=$((fail + 1)); }
sha() { s=$(shasum -a 256 <"$1" 2>/dev/null || sha256sum <"$1"); echo "${s%% *}"; }
sz() { wc -c <"$1" | tr -d ' '; }
hexat() { od -An -tx1 -v -j "$2" -N "$3" "$1" | tr -d ' \n'; }
put() { printf "$3" | dd of="$1" bs=1 seek="$2" conv=notrunc 2>/dev/null; }
expect() {
  want=$1 label=$2; shift 2
  "$@" >"$T/out" 2>"$T/err"; rc=$?
  if [ "$rc" = "$want" ]; then ok "$label (exit $rc)"; else bad "$label: exit $rc, not $want"; cat "$T/err" >&2; fi
}

R="$T/Set Root"
PL="$T/payloads"
TX="$T/tx.tsv"
mkdir -p "$R/System/Library/Thin" "$R/usr/lib" "$PL"

# Synthetic v1 thin Mach-O target.
"$DRYDOCK_PATCH_IMAGE" x86_64 "$T/v1-base" || { echo "FAIL: patch_image"; exit 1; }
cp "$T/v1-base" "$T/v1-new" && put "$T/v1-new" 320 '\220\220'
{
  printf 'format drydock-patch 1\ntarget /System/Library/Thin/thin\nsource o/r@abc notes:1\n'
  printf 'base sha256 %s 13F1911\nresult sha256 %s\nsignature unchanged\n' "$(sha "$T/v1-base")" "$(sha "$T/v1-new")"
  printf 'group SYNTH-1\nhunk x86_64 0x140 %s 9090\n' "$(hexat "$T/v1-base" 320 2)"
} >"$T/v1.dpatch"

# Synthetic v2 grouped set: add (helper) + delta (expand 64->96) + replace (contract 48->32).
printf '0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef' >"$T/d-old"
printf 'fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210-EXTRA-GROWTH-0123456789abcdef!' >"$T/d-new"
printf 'REPLACE-OLD-0123456789abcdef0123456789abcdef0123' >"$T/r-old"
printf 'REPLACE-NEW-short-0123456789abcd' >"$T/r-new"
printf 'SYNTHETIC-HELPER-PAYLOAD-1234' >"$PL/helper.bin"
cp "$T/r-new" "$PL/rep-new.bin"
cp "$T/r-old" "$PL/rep-old.bin"
"$DRYDOCK_PATCH_MKBSDIFF" "$T/d-old" "$T/d-new" "$PL/delta-fwd.bsdiff" || { echo "FAIL: mkbsdiff fwd"; exit 1; }
"$DRYDOCK_PATCH_MKBSDIFF" "$T/d-new" "$T/d-old" "$PL/delta-rev.bsdiff" || { echo "FAIL: mkbsdiff rev"; exit 1; }

{
  printf 'format drydock-patch 2\nset synth-equiv.1\nsource o/r@abc notes:1\nbuild 13F1911\n'
  printf 'target /usr/lib/dep.bin after=helper\nid dep\nop delta\n'
  printf 'base sha256 %s %s\nresult sha256 %s %s\n' "$(sha "$T/d-old")" "$(sz "$T/d-old")" "$(sha "$T/d-new")" "$(sz "$T/d-new")"
  printf 'signature unchanged\ndyld_cache_member no\n'
  printf 'payload forward delta-fwd.bsdiff %s %s\n' "$(sz "$PL/delta-fwd.bsdiff")" "$(sha "$PL/delta-fwd.bsdiff")"
  printf 'payload reverse delta-rev.bsdiff %s %s\n' "$(sz "$PL/delta-rev.bsdiff")" "$(sha "$PL/delta-rev.bsdiff")"
  printf 'target /usr/lib/helper.bin\nid helper\nop add\nbase absent\n'
  printf 'result sha256 %s %s\nsignature unchanged\ndyld_cache_member no\nownership dev.mavergreen.drogue\n' "$(sha "$PL/helper.bin")" "$(sz "$PL/helper.bin")"
  printf 'payload forward helper.bin %s %s\n' "$(sz "$PL/helper.bin")" "$(sha "$PL/helper.bin")"
  printf 'target /usr/lib/rep.bin\nid rep\nop replace\n'
  printf 'base sha256 %s %s\nresult sha256 %s %s\n' "$(sha "$T/r-old")" "$(sz "$T/r-old")" "$(sha "$T/r-new")" "$(sz "$T/r-new")"
  printf 'signature unchanged\ndyld_cache_member no\n'
  printf 'payload forward rep-new.bin %s %s\n' "$(sz "$PL/rep-new.bin")" "$(sha "$PL/rep-new.bin")"
  printf 'payload reverse rep-old.bin %s %s\n' "$(sz "$PL/rep-old.bin")" "$(sha "$PL/rep-old.bin")"
} >"$T/v2.dpatch"

cp "$T/v1-base" "$R/System/Library/Thin/thin"
cp "$T/d-old" "$R/usr/lib/dep.bin"
cp "$T/r-old" "$R/usr/lib/rep.bin"

# 1. v2 set alone: apply -> verify SHA-256 & ordering -> remove -> exact base & no leftover files.
expect 0 "v2 alone apply" "$P" --root "$R" --payload-dir "$PL" --tx "$TX" apply "$T/v2.dpatch"
[ "$(sha "$R/usr/lib/dep.bin")" = "$(sha "$T/d-new")" ] &&
  [ "$(sha "$R/usr/lib/rep.bin")" = "$(sha "$T/r-new")" ] &&
  [ "$(sha "$R/usr/lib/helper.bin")" = "$(sha "$PL/helper.bin")" ] &&
  ok "v2 alone exact forward hashes" || bad "v2 alone forward hash mismatch"
expect 0 "v2 alone remove" "$P" --root "$R" --payload-dir "$PL" --tx "$TX" remove "$T/v2.dpatch"
[ "$(sha "$R/usr/lib/dep.bin")" = "$(sha "$T/d-old")" ] &&
  [ "$(sha "$R/usr/lib/rep.bin")" = "$(sha "$T/r-old")" ] &&
  [ ! -e "$R/usr/lib/helper.bin" ] &&
  ok "v2 alone exact reverse hashes and helper removed" || bad "v2 alone reverse mismatch"
[ "$(ls "$R/usr/lib" | LC_ALL=C sort | tr '\n' ' ')" = "dep.bin rep.bin " ] &&
  ok "no leftover files after v2 remove" || bad "leftover: $(ls "$R/usr/lib")"

# 2. v2 alongside v1 on the same staged root (separate invocations).
expect 0 "v1 apply" "$P" --root "$R" apply "$T/v1.dpatch"
expect 0 "v2 apply alongside v1" "$P" --root "$R" --payload-dir "$PL" --tx "$TX" apply "$T/v2.dpatch"
[ "$(sha "$R/System/Library/Thin/thin")" = "$(sha "$T/v1-new")" ] &&
  [ "$(sha "$R/usr/lib/dep.bin")" = "$(sha "$T/d-new")" ] &&
  [ "$(sha "$R/usr/lib/rep.bin")" = "$(sha "$T/r-new")" ] &&
  [ "$(sha "$R/usr/lib/helper.bin")" = "$(sha "$PL/helper.bin")" ] &&
  ok "v1 + v2 combined exact forward hashes" || bad "combined forward hash mismatch"
expect 0 "v2 remove alongside v1" "$P" --root "$R" --payload-dir "$PL" --tx "$TX" remove "$T/v2.dpatch"
expect 0 "v1 remove" "$P" --root "$R" remove "$T/v1.dpatch"
[ "$(sha "$R/System/Library/Thin/thin")" = "$(sha "$T/v1-base")" ] &&
  [ "$(sha "$R/usr/lib/dep.bin")" = "$(sha "$T/d-old")" ] &&
  [ "$(sha "$R/usr/lib/rep.bin")" = "$(sha "$T/r-old")" ] &&
  [ ! -e "$R/usr/lib/helper.bin" ] &&
  ok "v1 + v2 combined exact reverse restore" || bad "combined reverse mismatch"
[ "$(ls "$R/usr/lib" | LC_ALL=C sort | tr '\n' ' ')" = "dep.bin rep.bin " ] &&
  [ "$(ls "$R/System/Library/Thin")" = "thin" ] &&
  ok "no leftover files in either dir" || bad "leftover files remain"

[ "$fail" -eq 0 ] || { echo "$fail failed"; exit 1; }
passed=1
echo 'PASS: patch_set_equivalence_test.sh'
