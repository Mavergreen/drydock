#!/bin/sh
# platform: macOS-only -- 10.9's codesign is the oracle, on 10.9's own programs
# tests/codesig_sweep_test.sh -- drydock-codesign verify says "valid" of a file exactly where codesign -v accepts it:
# up to 200 programs of /bin and /usr/bin, and copies of one unsigned, changed, and added to.
#
#   sh tests/codesig_sweep_test.sh <bindir>
set -u
BIN="${1:?usage: codesig_sweep_test.sh <bindir>}"
case $(sw_vers -productVersion 2>/dev/null) in
  10.9|10.9.*) ;;
  *) echo "SKIP: these are 10.9's programs and codesign; this is not 10.9"; exit 77 ;;
esac
T=$(mktemp -d "${TMPDIR:-/tmp}/codesig-sweep.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM
fail=0 compared=0 valid=0 differ=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=$((fail + 1)); }

# compare FILE: sets ours and theirs to yes or no; fails when they differ, or FILE cannot be judged
compare() {
  "$BIN/drydock-codesign" verify "$1" >"$T/out" 2>&1; rc=$?
  case $rc in 0) ours=yes ;; 1) ours=no ;; *) ours="exit $rc" ;; esac
  /usr/bin/codesign -v "$1" >"$T/codesign" 2>&1 && theirs=yes || theirs=no
  compared=$((compared + 1))
  [ "$ours" != yes ] || valid=$((valid + 1))
  [ "$ours" = "$theirs" ] && return
  differ=$((differ + 1))
  bad "$1: ours $ours, codesign's $theirs: $(cat "$T/out" "$T/codesign")"
}

for f in /bin/* /usr/bin/*; do
  [ "$compared" -lt 200 ] || break
  [ -f "$f" ] && [ ! -L "$f" ] && [ -r "$f" ] || continue
  case $(od -An -tx1 -N4 "$f" | tr -d ' \n') in cffaedfe|cafebabe) ;; *) continue ;; esac
  compare "$f"
done
[ "$compared" -ge 50 ] && [ "$valid" -ge 50 ] && ok "$compared programs compared, $valid valid, $differ differing" \
  || bad "only $compared programs compared, $valid of them valid"

no() {  # FILE WHAT WANT: both say no, and ours says WANT
  compare "$1"
  [ "$ours$theirs" = nono ] && grep -q "$3" "$T/out" && ok "$2: both say no" \
    || bad "$2: ours $ours, codesign's $theirs: $(cat "$T/out")"
}
cp /bin/ls "$T/ls" && chmod u+w "$T/ls" || exit 1
compare "$T/ls"
[ "$ours$theirs" = yesyes ] && ok "a copy of /bin/ls: both say yes" || bad "a copy of /bin/ls: ours $ours, codesign's $theirs"
echo 'load-command delete codesig' | "$BIN/drydock-macho-rewrite" "$T/ls" "$T/unsigned" >/dev/null 2>"$T/err" || bad "cannot unsign ls: $(cat "$T/err")"
no "$T/unsigned" "an unsigned program" 'not signed$'
cp "$T/ls" "$T/changed"
[ "$(od -An -tx1 -j 8200 -N 1 "$T/ls" | tr -d ' ')" = 5a ] && b='\245' || b='\132'
printf "$b" | dd of="$T/changed" bs=1 seek=8200 conv=notrunc 2>/dev/null
no "$T/changed" "a byte of page 2 changed" 'stale (page 2)$'
cp "$T/ls" "$T/longer" && printf '0123456789abcdef' >>"$T/longer"
no "$T/longer" "16 bytes added" 'stale (16 bytes follow it)$'

echo "codesig_sweep_test: $fail failed"
[ "$fail" -eq 0 ] || exit 1
passed=1
echo 'PASS: codesig_sweep_test.sh'
