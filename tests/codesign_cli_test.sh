#!/bin/sh
# platform: host-agnostic -- drydock-codesign verify over tiny thin and fat Mach-O images built here (codesign_image,
#   patch_image and makefat); the images are never run
#   usage: codesign_cli_test.sh   (DRYDOCK_CODESIGN names the drydock-codesign to run, and DRYDOCK_CODESIGN_IMAGE,
#          DRYDOCK_PATCH_IMAGE and DRYDOCK_MAKEFAT the image writers)
set -u
: "${DRYDOCK_CODESIGN:?names the built drydock-codesign (CTest sets it)}"
: "${DRYDOCK_CODESIGN_IMAGE:?names the built codesign_image (CTest sets it)}"
: "${DRYDOCK_PATCH_IMAGE:?names the built patch_image (CTest sets it)}"
: "${DRYDOCK_MAKEFAT:?names the built makefat (CTest sets it)}"
C=$DRYDOCK_CODESIGN
T=$(mktemp -d "${TMPDIR:-/tmp}/codesign-cli.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM
fail=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=$((fail + 1)); }
mkdir "$T/in" && cd "$T/in" || exit 1      # FILE is printed as given, so the images are named plainly

# expect LABEL WANT STDOUT ARG...: the exit code, all of stdout, and something on stderr exactly when the exit is above 1
expect() {
  label=$1 want=$2 text=$3; shift 3
  "$C" "$@" >"$T/out" 2>"$T/err"; rc=$?
  if [ -n "$text" ]; then printf '%s\n' "$text" >"$T/want"; else : >"$T/want"; fi
  if [ "$rc" != "$want" ]; then bad "$label: exit $rc, not $want"; cat "$T/err"
  elif ! cmp -s "$T/out" "$T/want"; then bad "$label: stdout is"; sed 's/^/  | /' "$T/out"
  elif [ "$want" -gt 1 ] && [ ! -s "$T/err" ]; then bad "$label: exit $rc without a word on stderr"
  elif [ "$want" -le 1 ] && [ -s "$T/err" ]; then bad "$label: stderr says $(cat "$T/err")"
  else ok "$label (exit $rc)"; fi
}
says() { grep -q -- "$1" "$T/err" && ok "$2" || { bad "$2"; cat "$T/err"; }; }

for k in unsigned sha1 dual stale sha256 swapped arm64 newline certificate; do
  "$DRYDOCK_CODESIGN_IMAGE" $k $k || { echo "FAIL: cannot build $k"; exit 1; }
done
"$DRYDOCK_PATCH_IMAGE" i386 i386 && "$DRYDOCK_MAKEFAT" fat i386 7 3 12 dual 0x01000007 3 12 \
  && "$DRYDOCK_MAKEFAT" fat-stale dual 0x01000007 3 12 stale 0x01000007 8 12 \
  && "$DRYDOCK_MAKEFAT" fat-unsigned dual 0x01000007 3 12 unsigned 0x0100000c 0 12 \
  && "$DRYDOCK_MAKEFAT" fat32 i386 7 3 12 i386 7 4 12 \
  && "$DRYDOCK_MAKEFAT" fat-odd i386 7 3 0 dual 0x01000007 3 0 \
  || { echo "FAIL: cannot build the fat files"; exit 1; }
printf 'not a Mach-O, only text that is long enough to hold a header\n' >text
: >empty
cksum ./* >"$T/before"

A='identifier org.example.t'
expect "an unsigned file" 1 "unsigned: not signed" verify unsigned
expect "SHA-1 alone" 0 "sha1: ad hoc, $A, sha1, valid" verify sha1
expect "SHA-1 and SHA-256" 0 "dual: ad hoc, $A, sha1+sha256, valid" verify dual
expect "SHA-256 alone" 0 "sha256: ad hoc, $A, sha256, valid; 10.9 does not enforce it" verify sha256
expect "SHA-256 in slot 0, SHA-1 beside it" 0 "swapped: ad hoc, $A, sha1+sha256, valid; 10.9 does not enforce it" verify swapped
expect "SHA-256 alone for arm64, which 10.9 cannot run" 0 "arm64: ad hoc, $A, sha256, valid" verify arm64
expect "a changed page" 1 "stale: ad hoc, $A, sha1+sha256, stale (page 2)" verify stale
expect "a certificate" 0 "certificate: certificate, $A, sha1, valid" verify certificate
expect "a newline in the identifier forges no line" 1 "newline: malformed (a control byte in the identifier)" verify newline
expect "a fat file, i386 and x86_64" 0 "slice i386: not checked: 32-bit
slice x86_64: ad hoc, $A, sha1+sha256, valid" verify fat
expect "one stale slice of two" 1 "slice x86_64: ad hoc, $A, sha1+sha256, valid
slice x86_64h: ad hoc, $A, sha1+sha256, stale (page 2)" verify fat-stale
expect "one unsigned slice of two" 1 "slice x86_64: ad hoc, $A, sha1+sha256, valid
slice arm64: not signed" verify fat-unsigned
expect "slices at odd offsets" 0 "slice i386: not checked: 32-bit
slice x86_64: ad hoc, $A, sha1+sha256, valid" verify fat-odd
expect "a file after --" 0 "sha1: ad hoc, $A, sha1, valid" verify -- sha1

cp dual cut-commands && printf '\377\377\377\177' | dd of=cut-commands bs=1 seek=20 conv=notrunc 2>/dev/null
expect "load commands that end past the file" 1 "cut-commands: malformed (its load commands)" verify cut-commands
rm -f cut-commands

expect "an i386 file" 3 "i386: not checked: 32-bit" verify i386
says 'no 64-bit Mach-O' "... says why"
expect "a fat file of 32-bit slices" 3 "slice i386: not checked: 32-bit
slice cputype 0x7: not checked: 32-bit" verify fat32
expect "a text file" 3 "text: not checked: not a 64-bit Mach-O" verify text
says 'text: no 64-bit Mach-O' "... says why"
expect "an empty file" 3 "empty: not checked: not a 64-bit Mach-O" verify empty
expect "a missing file" 3 "" verify nope
says '^drydock-codesign: nope: cannot read: ' "... names the file"
expect "a directory" 3 "" verify .

expect "bare run" 2 ""
says '^usage: drydock-codesign verify FILE' "... prints the usage"
expect "verify without a file" 2 "" verify
expect "verify with two files" 2 "" verify sha1 dual
expect "verify with an option" 2 "" verify --nope sha1
expect "an unknown verb" 2 "" frobnicate sha1
"$C" --version >"$T/out" 2>"$T/err" && grep -q '^drydock-codesign [0-9]' "$T/out" && ok "--version" || bad "--version printed '$(cat "$T/out")'"

cksum ./* | cmp -s "$T/before" - && ok "no input was written" || bad "an input changed"

echo "codesign_cli_test: $fail failed"
[ "$fail" -eq 0 ] || exit 1
passed=1
echo 'PASS: codesign_cli_test.sh'
