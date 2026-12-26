#!/bin/sh
# platform: host-agnostic -- drydock-codesign over tiny thin and fat Mach-O images built here (codesign_image,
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

for k in signable leftover growable stuck c1 entitled sealed slot4 unsigned sha1 dual stale sha256 swapped arm64 arm64-new arm64-full newline certificate; do
  "$DRYDOCK_CODESIGN_IMAGE" $k $k || { echo "FAIL: cannot build $k"; exit 1; }
done
printf 'not a Mach-O, only text that is long enough to hold a header\n' >text
cp arm64-new arm64e && printf '\2\0\0\200' | dd of=arm64e bs=1 seek=8 conv=notrunc 2>/dev/null
"$DRYDOCK_PATCH_IMAGE" i386 i386 && "$DRYDOCK_MAKEFAT" fat i386 7 3 12 dual 0x01000007 3 12 \
  && "$DRYDOCK_MAKEFAT" fat-stale dual 0x01000007 3 12 stale 0x01000007 8 12 \
  && "$DRYDOCK_MAKEFAT" fat-unsigned dual 0x01000007 3 12 unsigned 0x0100000c 0 12 \
  && "$DRYDOCK_MAKEFAT" fat32 i386 7 3 12 i386 7 4 12 \
  && "$DRYDOCK_MAKEFAT" fat-odd i386 7 3 0 dual 0x01000007 3 0 \
  && "$DRYDOCK_MAKEFAT" fat-new signable 0x01000007 3 12 i386 7 3 12 \
  && "$DRYDOCK_MAKEFAT" fat-arm64 signable 0x01000007 3 12 arm64-new 0x0100000c 0 14 \
  && "$DRYDOCK_MAKEFAT" fat-arm64e signable 0x01000007 3 12 arm64e 0x0100000c 0x80000002 14 \
  && "$DRYDOCK_MAKEFAT" fat-arm64_32 signable 0x01000007 3 12 i386 0x0200000c 1 14 \
  && "$DRYDOCK_MAKEFAT" fat-text-arm64 signable 0x01000007 3 12 text 0x0100000c 0 14 \
  && "$DRYDOCK_MAKEFAT" fat-text signable 0x01000007 3 12 text 0x01000007 8 12 \
  || { echo "FAIL: cannot build the fat files"; exit 1; }
printf '!<arch>\n' >archive
printf '<plist/>' >Info.plist
printf '\372\336\014\001\0\0\0\014\0\0\0\0' >requirements
printf '\372\336\014\001\0\0\0\015\0\0\0\0' >requirements-long
printf '\372\336\014\001' >requirements-short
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
says 'drydock-codesign verify FILE' "... prints the usage"
expect "verify without a file" 2 "" verify
expect "verify with two files" 2 "" verify sha1 dual
expect "verify with an option" 2 "" verify --nope sha1
expect "an unknown verb" 2 "" frobnicate sha1

# ---- sign: OUTPUT is ../o ----
# signs LABEL STDERR ARG...: exit 0, nothing on stdout, all of stderr, and a signature verify accepts
signs() {
  label=$1 text=$2; shift 2
  rm -f ../o
  "$C" sign "$@" ../o >"$T/out" 2>"$T/err"; rc=$?
  printf '%s\n' "$text" >"$T/want"
  if [ "$rc" != 0 ]; then bad "$label: exit $rc"; cat "$T/err"
  elif [ -s "$T/out" ]; then bad "$label: stdout is not empty"
  elif ! cmp -s "$T/err" "$T/want"; then bad "$label: stderr is"; sed 's/^/  | /' "$T/err"
  elif ! "$C" verify ../o >"$T/out"; then bad "$label: verify says $(cat "$T/out")"
  else ok "$label"; fi
}
# stops LABEL WANT PATTERN ARG...: the exit code, a reason, and an OUTPUT that is as it was: absent, then a file
stops() {
  label=$1 want=$2 pattern=$3; shift 3
  rm -f ../o
  "$C" sign "$@" >"$T/out" 2>"$T/err"; rc=$?
  if [ "$rc" != "$want" ]; then bad "$label: exit $rc, not $want"; cat "$T/err"; return; fi
  if ! grep -q -e "$pattern" "$T/err"; then bad "$label: stderr is"; sed 's/^/  | /' "$T/err"; return; fi
  [ ! -e ../o ] || { bad "$label: OUTPUT was written"; return; }
  echo before >../o
  "$C" sign "$@" >/dev/null 2>&1
  [ "$(cat ../o)" = before ] && ok "$label (exit $rc)" || bad "$label: OUTPUT was replaced"
}
I='--identifier org.example.new'
D='signed ad hoc as org.example.new: sha1+sha256, 400 bytes, 400 reserved'
O='signed ad hoc as org.example.new: sha1+sha256, 452 bytes, 464 reserved
../o: __LINKEDIT re-packed, 256 unreferenced bytes dropped'
signs "an unsigned file" "../o: $D" $I signable
cp ../o "$T/once"
rm -f ../again; "$C" sign $I ../o ../again 2>"$T/err" && cmp -s ../again "$T/once" && ok "signing twice is signing once" \
  || bad "signing twice: $(cat "$T/err")"
grep -q '^../again: replaced the signature of org.example.new$' "$T/err" && ok "... and says what it replaced" || bad "said $(cat "$T/err")"
signs "SHA-1 alone, with room" "../o: signed ad hoc as org.example.new: sha1, 200 bytes, 1200 reserved" $I --digest sha1 --room 1000 signable
expect "... has no SHA-256" 0 "../o: ad hoc, identifier org.example.new, sha1, valid" verify ../o
signs "options in another order, and --" "../o: $D" --room 0 $I -- signable
signs "the most room" "../o: signed ad hoc as org.example.new: sha1+sha256, 400 bytes, 1048976 reserved" $I --room 1048576 signable
signs "a requirement by identifier" "../o: signed ad hoc as org.example.new: sha1+sha256, 444 bytes, 448 reserved" $I --requirement identifier signable
signs "the empty requirements from a file" "../o: $D" $I --requirements requirements signable
cmp -s ../o "$T/once" && ok "... are the ones without the option" || bad "an empty requirements file changes the output"
signs "an Info.plist" "../o: $D" $I --info-plist Info.plist signable
cmp -s ../o "$T/once" && bad "an Info.plist leaves no trace" || ok "... changes the signature"
rm -f ../again; "$C" sign $I --info-plist requirements signable ../again 2>/dev/null
cmp -s ../o ../again && bad "two Info.plists, one signature" || ok "... and a changed one changes it again"

signs "a signed file" "../o: $O
../o: replaced the signature of org.example.t" $I dual
signs "a stale signature" "../o: $O
../o: replaced the signature of org.example.t" $I stale
signs "entitlements and flags" "../o: $O
../o: replaced the signature of org.example.t; its entitlements are not kept; its flags (kill, runtime, 0x40000) are not kept" $I entitled
signs "a resource seal" "../o: $O
../o: replaced the signature of org.example.t; its entitlements are not kept; its resource seal is not kept; its flags (kill, runtime, 0x40000) are not kept" $I sealed
signs "a hash in another slot" "../o: $O
../o: replaced a malformed signature; its entitlements are not kept; its resource seal is not kept; its special slot 0x4 is not kept; its flags (kill, runtime, 0x40000) are not kept" $I slot4
signs "a certificate" "../o: $O
../o: replaced the signature of org.example.t; its certificate is not kept" $I certificate
signs "a malformed signature" "../o: $O
../o: replaced a malformed signature" $I newline
signs "an identifier with a terminal's escape in it" "../o: $O
../o: replaced the signature of a\\xc2\\x9b31m" $I c1
signs "bytes in __LINKEDIT that nothing names" "../o: $D
../o: __LINKEDIT re-packed, 1,200 unreferenced bytes dropped" $I leftover
cmp -s ../o "$T/once" && ok "... leave no trace" || bad "unreferenced bytes change the output"

# resigned LABEL WANT ARG...: ../bound, signed again so, says no more than that it was replaced, and WANT
B="$I --requirement identifier --info-plist Info.plist"
rm -f ../bound; "$C" sign $B signable ../bound 2>/dev/null || bad "cannot sign ../bound"
resigned() {
  label=$1 want="../o: replaced the signature of org.example.new$2"; shift 2
  rm -f ../o; "$C" sign "$@" ../bound ../o 2>"$T/err"
  [ "$(sed 1d "$T/err")" = "$want" ] && ok "signed again $label" || { bad "signed again $label"; cat "$T/err"; }
}
resigned "with the same options" "" $B
resigned "with SHA-1 alone" "" $B --digest sha1
resigned "without requirements" "; its requirements are not kept" $I --info-plist Info.plist
resigned "with empty requirements" "; its requirements are not kept" $I --info-plist Info.plist --requirements requirements
resigned "with another identifier in them" "; its requirements are not kept" --identifier other --requirement identifier --info-plist Info.plist
resigned "without Info.plist" "; its Info.plist hash is not kept" $I --requirement identifier
resigned "with another Info.plist" "; its Info.plist hash is not kept" $I --requirement identifier --info-plist requirements
rm -f ../again; "$C" sign $B --digest sha1 ../bound ../again 2>/dev/null && mv ../again ../bound
resigned "with SHA-256 added" "" $B
rm -f ../bound; "$C" sign $I signable ../bound 2>/dev/null
resigned "with requirements and Info.plist where there were none" "" $B

# digest SHA-256 ARG...: OUTPUT's, pinned, because sign writes the same bytes on every host
digest() {
  want=$1; shift
  rm -f ../o; "$C" sign --identifier org.example.t "$@" ../o 2>"$T/err" || { bad "digest of $*"; cat "$T/err"; return; }
  got=$(shasum -a 256 <../o | cut -d' ' -f1)
  [ "$got" = "$want" ] && ok "the same bytes on every host: $*" || bad "$*: SHA-256 $got, not $want"
}
digest 35ac19391c274eabc1ab37f133f00538edf9c3d1096c2774708619e4707085d3 signable
digest 35ac19391c274eabc1ab37f133f00538edf9c3d1096c2774708619e4707085d3 leftover
digest f18b2d4c11d90eb527fa080ce4ef59d2eb6872876a5c4bddc1eed58570a62510 growable
digest 23f1f63556ff7f6de69a172b1edbebf8051ec28cb2dbc1f44c1fdcc74fc843e1 arm64-new
digest a2c63ef16fe6bd09fc2ef84359b5022f0cefbe7327b49251be668516a87347c0 --info-plist Info.plist --requirement identifier signable

X='signed ad hoc as org.example.new: sha256, 384 bytes, 384 reserved'
signs "an arm64 file" "../o: $X" $I arm64-new
expect "... has SHA-256 alone" 0 "../o: ad hoc, identifier org.example.new, sha256, valid" verify ../o
cp ../o "$T/once"
rm -f ../again; "$C" sign $I ../o ../again 2>"$T/err" && cmp -s ../again "$T/once" && ok "signing arm64 twice is signing once" \
  || bad "signing arm64 twice: $(cat "$T/err")"
signs "a signed arm64 file" "../o: signed ad hoc as org.example.new: sha256, 320 bytes, 320 reserved
../o: __LINKEDIT re-packed, 256 unreferenced bytes dropped
../o: replaced the signature of org.example.t" $I arm64
signs "a fat file, x86_64 and arm64" "slice x86_64: $D
slice arm64: $X" $I fat-arm64
expect "... has each by its own rule" 0 "slice x86_64: ad hoc, identifier org.example.new, sha1+sha256, valid
slice arm64: ad hoc, identifier org.example.new, sha256, valid" verify ../o
signs "a fat file, x86_64 and i386" "slice x86_64: $D
slice i386: 32-bit, passed through unchanged with any signature it has" $I fat-new
"$C" sign $I growable ../o 2>"$T/err" && grep -q '^LC_CODE_SIGNATURE: grew the header pad by 4096 bytes' "$T/err" \
  && "$C" verify ../o >/dev/null && ok "a full header grows, and stderr says so" || { bad "a full header"; cat "$T/err"; }

cp signable ../mode && chmod 0751 ../mode && "$C" sign $I ../mode ../o2 2>/dev/null
[ "$(ls -l ../o2 | cut -c1-10)" = -rwxr-x--x ] && ok "OUTPUT has INPUT's mode" || bad "OUTPUT's mode is $(ls -l ../o2)"

U='^usage: drydock-codesign sign --identifier ID'
stops "sign alone" 2 "$U"
stops "no --identifier" 2 "needs --identifier" signable ../o
stops "an unknown option" 2 "unknown option --force" $I --force yes signable ../o
stops "a repeated option" 2 "given twice: --room" $I --room 1 --room 1 signable ../o
stops "an option without its value" 2 "no value for --identifier" --identifier
stops "both kinds of requirement" 2 "exclude each other" $I --requirement identifier --requirements requirements signable ../o
stops "another --requirement" 2 "takes only: identifier" $I --requirement anchor signable ../o
stops "another --digest" 2 "takes only: sha1" $I --digest sha256 signable ../o
long=$(printf '%0255d' 0)
"$C" sign --identifier "$long" signable ../o 2>/dev/null && ok "an identifier of 255 bytes" || bad "an identifier of 255 bytes"
stops "an identifier of 256 bytes" 2 "1 to 255 bytes" --identifier "${long}0" signable ../o
stops "an empty identifier" 2 "1 to 255 bytes" --identifier '' signable ../o
stops "a control byte in the identifier" 2 "1 to 255 bytes" --identifier "$(printf 'a\tb')" signable ../o
for r in '' -1 +1 0x10 1k 1048577 99999999999999999999999; do stops "--room '$r'" 2 "decimal number" $I --room "$r" signable ../o; done
stops "no OUTPUT" 2 "one INPUT and one OUTPUT" $I signable
stops "two OUTPUTs" 2 "one INPUT and one OUTPUT" $I signable ../o ../o
stops "OUTPUT is INPUT" 2 "names a file that is read" $I signable signable
ln -s "$T/in/signable" ../link && ln signable ../hard || bad "cannot link"
stops "OUTPUT is a symlink to INPUT" 2 "names a file that is read" $I signable ../link
stops "OUTPUT is a hard link to INPUT" 2 "names a file that is read" $I signable ../hard
stops "OUTPUT is the Info.plist" 2 "names a file that is read" $I --info-plist Info.plist signable ./Info.plist
stops "OUTPUT is the requirements" 2 "names a file that is read" $I --requirements requirements signable ./requirements
stops "a missing INPUT" 2 "nope: cannot read" $I nope ../o
"$C" sign $I signable ../no/such 2>"$T/err"; rc=$?
[ "$rc" = 2 ] && ok "an OUTPUT that cannot be written (exit 2)" || bad "an OUTPUT that cannot be written: exit $rc"

stops "a missing Info.plist" 1 "nope: cannot read" $I --info-plist nope signable ../o
stops "an empty Info.plist" 1 "empty: empty" $I --info-plist empty signable ../o
stops "a directory as Info.plist" 1 "cannot read" $I --info-plist . signable ../o
stops "missing requirements" 1 "nope: cannot read" $I --requirements nope signable ../o
stops "empty requirements" 1 "empty: empty" $I --requirements empty signable ../o
stops "requirements longer than their file" 1 "requirements-long: not one whole" $I --requirements requirements-long signable ../o
stops "requirements cut short" 1 "requirements-short: not one whole" $I --requirements requirements-short signable ../o
stops "requirements of another kind" 1 "text: not one whole" $I --requirements text signable ../o
stops "--digest sha1 for arm64" 1 "arm64-new: .*--digest sha1.*SHA-256" $I --digest sha1 arm64-new ../o
stops "--digest sha1 for a fat file with an arm64 slice" 1 "slice arm64: .*--digest sha1.*SHA-256" $I --digest sha1 fat-arm64 ../o
grep -q 'signed ad hoc' "$T/err" && bad "... and a refused run says it signed a slice" || ok "... and it says of no slice that it is signed"
stops "an arm64 file with a full header" 1 "no room for the load command" $I arm64-full ../o
stops "an arm64e file" 1 "arm64e: an arm64e image.*use codesign" $I arm64e ../o
stops "a fat file with an arm64e slice" 1 "slice arm64e: an arm64e image.*use codesign" $I fat-arm64e ../o
stops "a fat file with an arm64_32 slice" 1 "slice cputype 0x200000c: an arm64_32 image.*use codesign" $I fat-arm64_32 ../o
stops "an arm64 slice that is no Mach-O" 1 "slice arm64: not a 64-bit Mach-O" $I fat-text-arm64 ../o
stops "an i386 file" 1 "i386: not a 64-bit Mach-O; ../o not written" $I i386 ../o
stops "a fat file of 32-bit slices" 1 "no 64-bit slice" $I fat32 ../o
stops "a text file" 1 "text: not a 64-bit Mach-O" $I text ../o
stops "an empty file" 1 "empty: not a 64-bit Mach-O" $I empty ../o
stops "an archive" 1 "an archive" $I archive ../o
stops "a header that cannot grow" 1 "no room for the load command" $I stuck ../o
stops "an image without sections" 1 "no room for the load command" $I unsigned ../o
cp signable ../object && printf '\1' | dd of=../object bs=1 seek=12 conv=notrunc 2>/dev/null
stops "an object" 1 "an object" $I ../object ../o
cp signable ../cut && printf '\377\377\377\177' | dd of=../cut bs=1 seek=20 conv=notrunc 2>/dev/null
stops "load commands that end past the file" 1 "malformed load commands" $I ../cut ../o
printf '\312\376\272\276\0\0\0\377' >../badfat
stops "a malformed fat file" 1 "malformed fat file" $I ../badfat ../o
printf '\312\376\272\277\0\0\0\0' >../fat64
# a fat file's bytes outside its slices: the table is 48 bytes, x86_64 is at 4096 and i386 at 12288
for at in 48 4095 12287 end; do
  cp fat-new ../stray
  [ $at = end ] && at=$(($(wc -c <fat-new) + 7))
  printf x | dd of=../stray bs=1 seek=$at conv=notrunc 2>/dev/null
  stops "a fat file with a byte at $at, in no slice" 1 "byte at offset $at .*in no slice" $I ../stray ../o
done
cp fat-new ../stray && printf '\0\0\0\0' >>../stray
"$C" sign $I ../stray ../o 2>/dev/null && ok "zeros after the last slice are padding" || bad "zeros after the last slice are refused"
{ dd if=fat-new bs=1 count=8; dd if=fat-new bs=1 skip=28 count=20; dd if=fat-new bs=1 skip=8 count=20; dd if=fat-new bs=1 skip=48; } >../stray 2>/dev/null
"$C" sign $I ../stray ../o 2>/dev/null && "$C" verify ../o >/dev/null && ok "a table in another order than its slices" || bad "a table in another order than its slices"
# an empty i386 slice at the x86_64 one's offset, listed before it and after it
head8() { printf '\312\376\272\276\0\0\0\2'; }
full() { dd if=fat-new bs=1 skip=8 count=20 2>/dev/null; }
none() { printf '\0\0\0\7\0\0\0\3\0\0\20\0\0\0\0\0\0\0\0\14'; }
rest() { dd if=fat-new bs=1 skip=48 count=4048 2>/dev/null; cat signable; }
{ head8; none; full; rest; } >../stray
"$C" sign $I ../stray ../o 2>"$T/err" && "$C" verify ../o >/dev/null && ok "an empty slice before a full one at its offset" || { bad "an empty slice before a full one"; cat "$T/err"; }
{ head8; full; none; rest; } >../stray
"$C" sign $I ../stray ../o 2>"$T/err" && "$C" verify ../o >/dev/null && ok "an empty slice after a full one at its offset" || { bad "an empty slice after a full one"; cat "$T/err"; }
stops "an x86_64 slice that is no Mach-O" 1 "slice x86_64h: not a 64-bit Mach-O" $I fat-text ../o
stops "a 64-bit fat container" 1 "fat_arch_64" $I ../fat64 ../o
left=
for f in "$T"/* "$T"/.[!.]*; do
  case ${f##*/} in
    again|badfat|before|bound|cut|err|fat64|hard|in|link|mode|o|o2|object|once|out|stray|want|'.[!.]*') ;;
    *) left="$left $f" ;;
  esac
done
[ -z "$left" ] && ok "no temporary file is left" || bad "left behind:$left"

"$C" --version >"$T/out" 2>"$T/err" && grep -q '^drydock-codesign [0-9]' "$T/out" && ok "--version" || bad "--version printed '$(cat "$T/out")'"

cksum ./* | cmp -s "$T/before" - && ok "no input was written" || bad "an input changed"

echo "codesign_cli_test: $fail failed"
[ "$fail" -eq 0 ] || exit 1
passed=1
echo 'PASS: codesign_cli_test.sh'
