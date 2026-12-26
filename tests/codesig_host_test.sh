#!/bin/sh
# platform: macOS-only -- macOS's codesign, dyld and kernel judge what drydock-codesign signed; x86_64 fixtures are run
# tests/codesig_host_test.sh -- on x86_64 macOS, codesign accepts what `drydock-codesign sign` writes and it runs. On
# 10.9 with the Command Line Tools, too: it is codesign's own output byte for byte, given the same requirements and
# reserved size; and the kernel kills a program that reads a changed page of a dylib so signed.
#
#   sh tests/codesig_host_test.sh <bindir>
set -u
BIN="${1:?usage: codesig_host_test.sh <bindir>}"
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$ROOT/tests/lib/exec-arch.sh"
gate_test x86_64
. "$ROOT/tests/lib/toolchain.sh"
. "$ROOT/tests/lib/codesign-allocate.sh"
S="$BIN/drydock-codesign"
T=$(mktemp -d "${TMPDIR:-/tmp}/codesig-host.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM
fail=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=$((fail + 1)); }
die() { echo "FAIL: $1"; exit 1; }
cd "$T" || exit 1
# run COMMAND...: out, err and rc; stopped after 30 s
run() { perl -e 'alarm shift; exec @ARGV or exit 127' 30 "$@" >out 2>err; rc=$?; }

printf '#include <stdio.h>\nint main(void) { puts("ran"); return 0; }\n' >prog.c
printf 'const char *text(void) { return "the text in the dylib"; }\n' >lib.c
cat >host.c <<'C'
#include <dlfcn.h>
#include <stdio.h>
int main(int argc, char **argv) {
    void *lib = argc == 2 ? dlopen(argv[1], RTLD_NOW) : NULL;
    const char *(*text)(void) = lib ? (const char *(*)(void))dlsym(lib, "text") : NULL;
    if (!text) { fprintf(stderr, "%s\n", lib ? "no text" : dlerror()); return 3; }
    puts(text());
    return 0;
}
C
printf '<?xml version="1.0"?>\n<plist version="1.0"><dict><key>CFBundleIdentifier</key><string>a.b</string></dict></plist>\n' >Info.plist
"$CC" -o prog prog.c && "$CC" -Wl,-sectcreate,__TEXT,__info_plist,Info.plist -o plisted prog.c && "$CC" -dynamiclib -install_name "$T/lib.dylib" -o lib.dylib lib.c && "$CC" -o host host.c \
  || die "cannot build the fixtures"


# room FILE: the bytes between its load commands and its first section
room() {
  "$OTOOL" -hl "$1" | awk '$1 == "0xfeedfacf" { end = 32 + $7 } $1 == "offset" && $2 > 0 && (!first || $2 < first) { first = $2 }
    END { print first - end }'
}
# full OUT COMMAND...: OUT built with rpaths until its header has no room for one more 16-byte command
full() {
  out=$1 left=99999 tries=0; shift
  set -- "$@" -Wl,-headerpad,0
  while "$@" -o "$out" && left=$(room "$out") && [ "$left" -ge 16 ] && [ $tries -lt 40 ]; do
    n=$((left - left % 8)); [ $n -le 512 ] || n=512
    tries=$((tries + 1))
    set -- "$@" -Wl,-rpath,"/$(printf "%0$((n - 14))d" $tries)"      # 12 bytes, this path and its NUL: n in all
  done
  [ "$left" -ge 0 ] && [ "$left" -lt 16 ] || die "cannot fill the header of $out: $left bytes left"
}
full tight "$HOST_CC" prog.c
full tight.dylib "$HOST_CC" -dynamiclib -install_name "$T/lib.dylib" lib.c

for f in prog plisted lib.dylib tight tight.dylib; do
  for how in "" "--digest sha1" "--room 20000"; do
    "$S" sign --identifier org.example.t --requirement identifier $how $f signed 2>err || bad "$f $how: $(cat err)"
    case $f in tight*) grep -q 'grew the header pad' err && ok "$f $how: its header grew" || bad "$f $how: its header did not grow: $(cat err)" ;; esac
    codesign -v signed 2>err && ok "$f $how: codesign -v accepts it" || bad "$f $how: codesign -v says $(cat err)"
    codesign -d -r- signed >out 2>err
    grep -qx 'designated => identifier "org.example.t"' out && ok "$f $how: codesign shows its requirement" \
      || bad "$f $how: codesign shows $(cat out err)"
    if [ $f = "${f%.dylib}" ]; then run ./signed; else run ./host "$T/signed"; fi
    case "$rc $(cat out)" in "0 ran"|"0 the text in the dylib") ok "$f $how: runs" ;; *) bad "$f $how: exit $rc: $(cat out err)" ;; esac
  done
done

# A bundle has no seal, so only --ignore-resources can accept it; Info.plist is judged all the same.
mkdir -p T.app/Contents/MacOS && printf '<?xml version="1.0"?>\n<plist version="1.0"><dict><key>CFBundleExecutable</key><string>prog</string><key>CFBundlePackageType</key><string>APPL</string></dict></plist>\n' >T.app/Contents/Info.plist
bundle() {  # WANT WHAT: codesign's word on T.app
  codesign -v --ignore-resources T.app 2>err && got=yes || got=no
  [ $got = "$1" ] && ok "a bundle $2: codesign says $got" || bad "a bundle $2: codesign says $got: $(cat err)"
}
"$S" sign --identifier org.example.t --info-plist T.app/Contents/Info.plist prog T.app/Contents/MacOS/prog 2>/dev/null
bundle yes "signed with --info-plist"
printf ' ' >>T.app/Contents/Info.plist
bundle no "whose Info.plist changed"
"$S" sign --identifier org.example.t prog T.app/Contents/MacOS/prog 2>/dev/null
bundle no "signed without --info-plist"

# Plain codesign -v judges every slice, and sign leaves a 32-bit one as it is.
fat32() {
"$CC" -arch i386 -c -o i386.o lib.c && "$LIPO" -create prog i386.o -output fat || die "cannot build a fat file"
"$S" sign --identifier org.example.t fat signed 2>err || bad "a fat file: $(cat err)"
codesign -v signed 2>err && bad "codesign -v accepts a fat file whose i386 slice is unsigned" \
  || { grep -q 'not signed at all' err && ok "codesign -v refuses a fat file for its unsigned i386 slice" || bad "codesign -v says $(cat err)"; }
codesign -v -a x86_64 signed 2>err && ok "... and -a x86_64 accepts it" || bad "codesign -v -a x86_64 says $(cat err)"
}

oracle() {
cat >requirements.c <<'C'
/* requirements FILE OUT: the requirements blob, slot 2, of a thin 64-bit file's signature */
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
static unsigned be(const unsigned char *p) { return (unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
int main(int argc, char **argv) {
    unsigned char *b = malloc(1 << 20), *p = b + sizeof(struct mach_header_64), *sig = NULL;
    FILE *f = argc == 3 ? fopen(argv[1], "rb") : NULL;
    unsigned i;
    if (!f || !b || !fread(b, 1, 1 << 20, f)) return 2;
    for (i = 0; i < ((struct mach_header_64 *)b)->ncmds; i++, p += ((struct load_command *)p)->cmdsize)
        if (((struct load_command *)p)->cmd == LC_CODE_SIGNATURE) sig = b + ((struct linkedit_data_command *)p)->dataoff;
    for (i = 0; sig && i < be(sig + 8); i++) {
        if (be(sig + 12 + 8 * i) != 2) continue;
        p = sig + be(sig + 16 + 8 * i);
        f = fopen(argv[2], "wb");
        return !f || fwrite(p, 1, be(p + 4), f) != be(p + 4) || fclose(f);
    }
    return 1;
}
C
"$HOST_CC" -o requirements requirements.c || die "cannot build the requirements reader"
for f in prog plisted lib.dylib; do
  for id in t abcde org.example.t org.example.long1; do
    for r in "" "designated => identifier \"$id\"" "library => identifier \"libSystem.B\" and anchor apple"; do
      cp $f theirs && codesign -s - -i $id ${r:+-r="$r"} theirs 2>err && ./requirements theirs blob || { bad "codesign -s: $(cat err)"; continue; }
      "$S" sign --identifier $id --requirements blob --digest sha1 --room 8996 $f ours 2>err || bad "sign: $(cat err)"
      cmp ours theirs >out 2>&1 && ok "$f as $id, requirements '$r': codesign's own bytes" || bad "$f as $id, requirements '$r': $(cat out)"
      case $r in designated*) ;; *) continue ;; esac
      "$S" sign --identifier $id --requirement identifier --digest sha1 --room 8996 $f ours 2>err || bad "sign: $(cat err)"
      cmp ours theirs >out 2>&1 && ok "... and without the blob" || bad "$f as $id, --requirement identifier: $(cat out)"
    done
  done
done
# codesign signs a signed file anew where its load command is, as sign does
"$S" sign --identifier org.example.other --room 100 prog signed 2>/dev/null
cp signed theirs && codesign -f -s - -i org.example.t theirs 2>/dev/null && ./requirements theirs blob
"$S" sign --identifier org.example.t --requirements blob --digest sha1 --room 8996 signed ours 2>err
cmp ours theirs >out 2>&1 && ok "a signed program signed again: codesign's own bytes" || bad "a signed program signed again: $(cat out err)"

cat >entitlements.plist <<'P'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>org.example.key</key><true/></dict></plist>
P
cp prog theirs && codesign -s - -i org.example.old -o kill --entitlements entitlements.plist theirs 2>/dev/null || die "codesign cannot sign"
"$S" sign --identifier org.example.t theirs ours 2>err
grep -qx 'ours: replaced the signature of org.example.old; its entitlements are not kept; its flags (kill) are not kept' err \
  && ok "what is lost of codesign's signature is said" || bad "replacing codesign's signature said $(cat err)"
}

enforcement() {
cat >quiet.c <<'C'
/* quiet COMMAND...: runs it for 20 s at most and exits as sh would say it did. Its crash exceptions are answered here,
 * so that an expected kill leaves no crash report. */
#include <mach/mach.h>
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>
static mach_port_t port;
static void *answer(void *unused) {
    struct { mach_msg_header_t head; char rest[1024]; } in;
    struct { mach_msg_header_t head; NDR_record_t ndr; kern_return_t handled; } out;
    while (!mach_msg(&in.head, MACH_RCV_MSG, 0, sizeof in, port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL)) {
        out.head = in.head;
        out.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(in.head.msgh_bits), 0);
        out.head.msgh_local_port = MACH_PORT_NULL;
        out.head.msgh_size = sizeof out;
        out.head.msgh_id = in.head.msgh_id + 100;
        out.ndr = NDR_record;
        out.handled = KERN_SUCCESS;
        mach_msg(&out.head, MACH_SEND_MSG, sizeof out, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
    }
    return unused;
}
int main(int argc, char **argv) {
    pthread_t thread;
    int status;
    pid_t child;
    if (argc < 2 || mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) ||
        mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) ||
        task_set_exception_ports(mach_task_self(), EXC_MASK_BAD_ACCESS | EXC_MASK_CRASH, port, EXCEPTION_DEFAULT,
                                 THREAD_STATE_NONE) ||
        (child = fork()) < 0)
        return 125;
    if (!child) { alarm(20); execv(argv[1], argv + 1); _exit(127); }     /* it inherits the exception ports */
    if (pthread_create(&thread, NULL, answer, NULL) || waitpid(child, &status, 0) != child) return 125;
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}
C
"$HOST_CC" -o quiet quiet.c || die "cannot build the exception catcher"
[ "$("$OTOOL" -l lib.dylib | awk '$1 == "sdk" { print $2 }')" = 10.9 ] && ok "the dylib's sdk is 10.9, so dyld registers its signature" \
  || bad "the dylib's sdk is not 10.9"
cp host killer && codesign -s - -o kill killer 2>/dev/null || die "codesign cannot sign the host"
at=$("$STRINGS" -t d lib.dylib | awk '/the text in the dylib/ { print $1; exit }')
[ -n "$at" ] || die "no text in the dylib"
for how in "" "--digest sha1"; do
  rm -f good.dylib flipped.dylib
  "$S" sign --identifier org.example.lib $how lib.dylib good.dylib 2>/dev/null
  cp good.dylib flipped.dylib && printf T | dd of=flipped.dylib bs=1 seek="$at" conv=notrunc 2>/dev/null
  run ./quiet ./killer "$T/good.dylib"
  [ "$rc $(cat out)" = "0 the text in the dylib" ] && ok "dylib $how: a kill-flag program reads it" || bad "dylib $how: exit $rc: $(cat out err)"
  run ./host "$T/flipped.dylib"
  [ "$rc $(cat out)" = "0 The text in the dylib" ] && ok "dylib $how: changed, a program without the flag still reads it" \
    || bad "dylib $how, changed: exit $rc: $(cat out err)"
  run ./quiet ./killer "$T/flipped.dylib"
  [ "$rc" = 137 ] && [ ! -s out ] && ok "dylib $how: changed, the kernel kills the kill-flag program" \
    || bad "dylib $how, changed: a kill-flag program exits $rc: $(cat out err)"
done
}

case $(sw_vers -productVersion) in
  10.9|10.9.*)
    fat32
    if codesign_allocate_path >/dev/null; then
      oracle
      enforcement
    else
      echo "N/A the codesign oracle: no codesign_allocate on this host, so codesign cannot sign"
      echo "N/A enforcement: no codesign_allocate on this host, so codesign cannot sign"
    fi ;;
  *) echo "SKIP the codesign oracle, enforcement and 32-bit slices: they are 10.9's; this is not 10.9" ;;
esac
echo "codesig_host_test: $fail failed"
[ "$fail" -eq 0 ] || exit 1
passed=1
echo 'PASS: codesig_host_test.sh'
