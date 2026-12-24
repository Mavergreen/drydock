#!/bin/sh
# platform: host-agnostic -- drydock-verdict's check 9 (cxx-runtimes, weak-defs, swift-runtime) on images built here
#   with clang22 against a stub libSystem under its real install name, and the committed floor tables; nothing it
#   builds is run
#   usage: verdict_runtimes_test.sh   (DRYDOCK_VERDICT names the drydock-verdict to run)
# Report assertions are on the report's exact bytes: one finding per line, compared whole.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
FLOOR=$ROOT/reference/loads/floor.tsv
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-runtimes.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }
. "$ROOT/tests/lib/toolchain.sh"
. "$ROOT/tests/lib/verdict-trees.sh"
TABLES="--floor $FLOOR --exports $ROOT/reference/loads/exports.tsv.gz"

# verdict NAME ARG...: run in $T/run, the report in $T/NAME.json; sets vrc.
verdict() {
  name=$1; shift
  rm -f "$T/$name.json"
  (cd "$T/run" && TMPDIR=$T/stage "$V" $TABLES --report "$T/$name.json" "$@") >"$T/$name.out" 2>"$T/$name.err"
  vrc=$?
}
findings() {  # NAME: the report's findings, one a line
  awk '{ s = s $0 } END {
    i = index(s, "\"findings\":["); if (!i) exit; s = substr(s, i + 12)
    j = index(s, "],\"inputs\":["); s = substr(s, 1, j - 1)
    while ((k = index(s, "},{\"address\":")) > 0) { print substr(s, 1, k); s = substr(s, k + 2) }
    if (s != "") print s }' "$T/$1.json"
}
has() {  # NAME LABEL FINDING: FINDING is one of NAME's findings, exactly
  if findings "$1" | grep -qxF -- "$3"; then ok "$2"; else bad "$2" "no finding $3; findings: $(findings "$1")"; fi
}
has_re() {  # NAME LABEL PATTERN: one of NAME's findings matches the extended regex PATTERN
  if findings "$1" | grep -qE -- "$3"; then ok "$2"; else bad "$2" "no finding matching $3; findings: $(findings "$1")"; fi
}
lacks() {  # NAME LABEL PATTERN: NAME has findings, and none matches the extended regex PATTERN
  if [ -z "$(findings "$1" 2>/dev/null)" ]; then bad "$2" "no findings at all"
  elif findings "$1" | grep -qE -- "$3"; then bad "$2" "$(findings "$1" | grep -E -- "$3")"; else ok "$2"; fi
}
exits() {  # NAME LABEL RC
  [ "$vrc" = "$3" ] && ok "$2" || bad "$2" "exit $vrc, wanted $3; stderr $(cat "$T/$1.err")"
}
# finding ADDRESS CHECK SUBJECT SEVERITY EVIDENCE REMEDY: one finding as the report writes it
finding() {
  printf '{"address":"%s","alternatives":[],"check":"%s","evidence":{%s},"lowered":false,"remedy":%s,"severity":"%s","subject":"%s"}' \
    "$1" "$2" "$5" "$6" "$4" "$3"
}
# remedy KIND TEXT SPECULATIVE [LINES [PROVIDER [TOOL]]]
remedy() {
  printf '{"kind":"%s","lines":[%s],"provider":%s,"speculative":%s,"text":"%s","tool":%s}' \
    "$1" "${4:-}" "${5:-null}" "$3" "$2" "${6:-null}"
}
# floor_note INPUT IMAGES: the one note for INPUT. The committed floor's libSystem reaches 36 floor images.
floor_note() { finding "$1" weak-defs "36 floor images not compared" note "\"images\":\"$2\"" null; }
blockers() {  # NAME LABEL N: NAME has N blockers
  got=$(findings "$1" | grep -c '"severity":"blocker"')
  [ "$got" = "$3" ] && ok "$2" || bad "$2" "$got blockers, wanted $3: $(findings "$1" | grep '"severity":"blocker"')"
}
# cites NAME LABEL ADDRESS CHECK SUBJECT AT TEXT: CHECK's speculative finding citing the loads blocker at each of AT
cites() {
  has "$1" "$2" "$(finding "$3" "$4" "$5" speculative "\"loads_finding_at\":[$6]" \
    "$(remedy tool "$7" false "" null '"drydock-verdict"')")"
}
UNREAD="the loads finding for each says how to supply it; drydock-verdict then compares it"
FAILED="the loads finding says why its loads cannot be read; drydock-verdict then reads them"

mkdir "$T/run" "$T/build" "$T/stage"
B=$T/build
vt_system "$B/sys" || exit 1
SYS=$B/sys/libSystem.B.dylib
cd "$T" || exit 1

# ---- weak_defs_cli_unchanged: weak_def_test, run beside this test in the same ctest set, pins weak-defs' output ----

# ---- collision: the program defines operator new strongly; the shipped libw defines it weakly ----
# Linked against a libw without it, so the linker announces nothing: a library upgraded under the program.
mkdir -p run/W/bin run/W/lib
printf 'int w(void) { return 0; }\n' >"$B/wlink.c"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name @rpath/libw.dylib -o "$B/libw-link.dylib" "$B/wlink.c" "$SYS" || exit 1
cat >"$B/w.c" <<'EOF'
void *opnew(unsigned long n) __asm__("__Znwm");
__attribute__((weak)) void *opnew(unsigned long n) { return (void *)n; }
int w(void) { return opnew(1) != 0; }
EOF
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name @rpath/libw.dylib -o run/W/lib/libw.dylib "$B/w.c" "$SYS" || exit 1
cat >"$B/p.c" <<'EOF'
void *opnew(unsigned long n) __asm__("__Znwm");
void *opnew(unsigned long n) { return (void *)(n + 1); }
int w(void);
int main(void) { return w() + (opnew(0) != 0); }
EOF
"$CC" $VT_FF -nodefaultlibs -o run/W/bin/p "$B/p.c" "$B/libw-link.dylib" -rpath @loader_path/../lib "$SYS" || exit 1
"$NM" -m run/W/lib/libw.dylib | grep -q 'weak external __Znwm$' && "$NM" -gU run/W/bin/p | grep -q ' __Znwm$' \
  && ok "collision: libw defines __Znwm weakly, the program strongly (precondition)" \
  || bad "collision: precondition" "$("$NM" -m run/W/lib/libw.dylib run/W/bin/p)"
verdict w W
wrc=$vrc
exits w "collision: exit 1" 1
has w "collision: a weak-defs blocker whose line names libw relative to the input" \
  "$(finding W/bin/p weak-defs "unannounced strong definitions" blocker '"libraries":["W/lib/libw.dylib"],"symbols":["__Znwm"]' \
     "$(remedy recipe "announce the definitions a library also defines weakly" false '"weak-def announce-colliding lib/libw.dylib"')")"
has w "collision: one floor note for the input, its two images counted" "$(floor_note W 2)"
lacks w "collision: no floor note at an image" '"address":"W/[^"]*","alternatives":\[\],"check":"weak-defs".*floor images'

lacks w "collision: no weak-defs blocker at libw, which collides with nothing" '"address":"W/lib/libw.dylib".*"check":"weak-defs".*"severity":"blocker"'

# ---- two_cxxabi: two shipped libc++abi.1.dylib, each with ___cxa_throw, reached by one executable ----
# Beside the floor's own: its libSystem reaches /usr/lib/libc++abi.dylib through libxpc and libobjc, as 10.9.5's does
# (otool -L /usr/lib/system/libxpc.dylib names /usr/lib/libobjc.A.dylib, which loads /usr/lib/libc++abi.dylib).
mkdir -p run/C/bin run/C/lib/a run/C/lib/b
for x in a b; do
  printf 'void *__cxa_throw(void) { return 0; }\nint f%s(void) { return 1; }\n' "$x" >"$B/abi$x.c"
  "$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name "@rpath/$x/libc++abi.1.dylib" -o "run/C/lib/$x/libc++abi.1.dylib" \
    "$B/abi$x.c" "$SYS" || exit 1
done
printf 'int fa(void);\nint fb(void);\nint main(void) { return fa() + fb(); }\n' >"$B/c.c"
"$CC" $VT_FF -nodefaultlibs -o run/C/bin/x "$B/c.c" run/C/lib/a/libc++abi.1.dylib run/C/lib/b/libc++abi.1.dylib \
  -rpath @loader_path/../lib "$SYS" || exit 1
verdict cx C
exits cx "two_cxxabi: exit 1" 1
has cx "two_cxxabi: a cxx-runtimes blocker at the executable, naming both" \
  "$(finding C/bin/x cxx-runtimes "/usr/lib/libc++abi.dylib, @rpath/a/libc++abi.1.dylib, @rpath/b/libc++abi.1.dylib" blocker \
     '"runtimes":["/usr/lib/libc++abi.dylib","C/lib/a/libc++abi.1.dylib","C/lib/b/libc++abi.1.dylib"]' \
     "$(remedy rebuild "a process may load one C++ ABI runtime: rebuild against one" false)")"
lacks cx "two_cxxabi: no cxx-runtimes finding at either library, which no root is" '"address":"C/lib/[ab]/[^"]*","alternatives":\[\],"check":"cxx-runtimes"'

# ---- swift: a load of the system's Swift runtime, which 10.9 lacks, and an embedded one ----
mkdir -p run/S run/E/bin run/E/lib
vt_stub "$B/sys" "$B/libswiftCore.dylib" /usr/lib/swift/libswiftCore.dylib swc || exit 1
printf 'int swc(void);\nint main(void) { return swc(); }\n' >"$B/s.c"
"$CC" $VT_FF -nodefaultlibs -o run/S/p "$B/s.c" "$B/libswiftCore.dylib" "$SYS" || exit 1
verdict sw S
exits sw "swift: exit 1" 1
has sw "swift: a swift-runtime blocker, back-filled by swift-runtime" \
  "$(finding S/p swift-runtime /usr/lib/swift/libswiftCore.dylib blocker '"status":"missing"' \
     "$(remedy back-fill "needs Mavergreen's swift-runtime" false "" '"swift-runtime"')")"
lacks sw "swift: no loads or symbol finding for it" '"check":"(loads|symbol)".*swift'
vt_stub "$B/sys" run/E/lib/libswiftCore.dylib @rpath/libswiftCore.dylib swc || exit 1
"$CC" $VT_FF -nodefaultlibs -o run/E/bin/e "$B/s.c" run/E/lib/libswiftCore.dylib -rpath @loader_path/../lib "$SYS" || exit 1
verdict emb E
exits emb "swift: embedded, exit 0" 0
has emb "swift: an embedded libswiftCore.dylib found is a note" \
  "$(finding E/bin/e swift-runtime @rpath/libswiftCore.dylib note '"resolved_to":"E/lib/libswiftCore.dylib"' null)"

# ---- runtime_errors ----
lcoff() { "$OTOOL" -l "$1" | awk -v want="$2" '$1 == "cmd" { c = $2 } $1 == "cmdsize" { if (c == want) { print 32 + off; exit } off += $2 }'; }
# weak_def_test's refusals are weak-def announce's, or a FILE or LIB that is not a Mach-O, which the verdict never
# stages; so the weak-bind stream is cut instead (weak_bind_size, at 28 in LC_DYLD_INFO_ONLY), as
# verdict_loads_test's one_image_unmeasurable cuts the bind stream.
mkdir -p run/R1
vt_stub "$B/sys" run/R1/libr.dylib @rpath/libr.dylib r || exit 1
o=$(lcoff run/R1/libr.dylib LC_DYLD_INFO_ONLY)
[ -n "$o" ] && printf '\377\377\377\177' | dd of=run/R1/libr.dylib bs=1 seek=$((o + 28)) conv=notrunc 2>/dev/null || exit 1
verdict r1 R1
exits r1 "runtime_errors: weak-defs refused, exit 1" 1
has_re r1 "runtime_errors: weak-defs refused is examined at the image" \
  '^\{"address":"R1/libr.dylib","alternatives":\[\],"check":"examined","evidence":\{"check":"weak-defs",.*"subject":"weak-defs: '

# A root whose non-weak load is a zero-byte libz.dylib, loaded by @rpath: not staged, so the lookup finds no image
# there and the load is no-slice, the loads check's blocker. cxx-runtimes adds none (MLD_UNRESOLVED); weak-defs did not
# compare it.
mkdir -p run/R2
vt_stub "$B/sys" "$B/libz.dylib" @rpath/libz.dylib z || exit 1
printf 'int z(void);\nint main(void) { return z(); }\n' >"$B/z.c"
"$CC" $VT_FF -nodefaultlibs -o run/R2/x "$B/z.c" "$B/libz.dylib" -rpath @loader_path/. "$SYS" || exit 1
: >run/R2/libz.dylib
verdict r2 R2
exits r2 "runtime_errors: zero-byte libz, exit 1" 1
has r2 "runtime_errors: zero-byte libz, the loads check's no-slice blocker" \
  "$(finding R2/x loads @rpath/libz.dylib blocker '"kind":"load","status":"no-slice","via":"rpath:@loader_path/."' \
     "$(remedy rebuild "rebuild it for x86_64" false)")"
lacks r2 "runtime_errors: zero-byte libz, no cxx-runtimes finding" '"cxx-runtimes'
cites r2 "runtime_errors: zero-byte libz, weak-defs speculative, citing the loads blocker" \
  R2/x weak-defs "1 load not read, so not compared" '"R2/x"' "$UNREAD"
blockers r2 "runtime_errors: zero-byte libz, one cause, one blocker" 1
# A root whose graph cannot be read: its load of libbad.dylib, whose LC_LOAD_DYLIB's name lies outside it, as
# verdict_loads_test's loads_fail_elsewhere builds it. cxx-runtimes is not examined at the root, naming libbad.
mkdir -p run/R3
vt_stub "$B/sys" run/R3/libbad.dylib @rpath/libbad.dylib bd "$B/libz.dylib" || exit 1
o=$(lcoff run/R3/libbad.dylib LC_LOAD_DYLIB)
[ -n "$o" ] && printf '\377\000\000\000' | dd of=run/R3/libbad.dylib bs=1 seek=$((o + 8)) conv=notrunc 2>/dev/null || exit 1
printf 'int bd(void);\nint main(void) { return bd(); }\n' >"$B/r3.c"
"$CC" $VT_FF -nodefaultlibs -o run/R3/x "$B/r3.c" run/R3/libbad.dylib -rpath @loader_path/. "$SYS" || exit 1
verdict r3 R3
exits r3 "runtime_errors: a root's graph unreadable, exit 1" 1
LCNAME="a load command's name lies outside it"
cites r3 "runtime_errors: cxx-runtimes speculative at the root, citing its loads examined, naming the member" \
  R3/x cxx-runtimes "not counted: R3/libbad.dylib: $LCNAME" '"R3/x"' "$FAILED"
cites r3 "runtime_errors: weak-defs speculative there too" \
  R3/x weak-defs "not compared: R3/libbad.dylib: $LCNAME" '"R3/x"' "$FAILED"
cites r3 "runtime_errors: and at libbad itself" R3/libbad.dylib weak-defs "not compared: $LCNAME" '"R3/libbad.dylib"' "$FAILED"
# The loads check's examined blockers at R3/x and at libbad are the only ones (verdict_loads' loads_fail_elsewhere).
blockers r3 "runtime_errors: a malformed graph, the loads check's examined blockers only" 2
lacks r3 "runtime_errors: no examined but the loads check's" '"check":"examined","evidence":\{"check":"(cxx-runtimes|weak-defs)"'


# A weak load not shipped: not compared, speculative.
mkdir -p run/R4
vt_stub "$B/sys" "$B/libgone.dylib" @rpath/libgone.dylib g || exit 1
printf 'int g(void) __attribute__((weak_import));\nint main(void) { return g ? g() : 0; }\n' >"$B/g.c"
"$CC" $VT_FF -nodefaultlibs -o run/R4/x "$B/g.c" -Wl,-weak_library,"$B/libgone.dylib" -rpath @loader_path/. "$SYS" || exit 1
verdict r4 R4
has r4 "runtime_errors: a weak load unread is speculative weak-defs" \
  "$(finding R4/x weak-defs "1 load not read, so not compared" speculative '' \
     "$(remedy none-known "its definitions could not be compared; the loads check says why it was not read" false)")"
has r4 "runtime_errors: the floor note" "$(floor_note R4 1)"

# A strong load not shipped: not examined.
mkdir -p run/R5
"$CC" $VT_FF -nodefaultlibs -o run/R5/x "$B/z.c" "$B/libz.dylib" -rpath @loader_path/. "$SYS" || exit 1
verdict r5 R5
cites r5 "runtime_errors: a strong load unread is speculative, citing its loads blocker" \
  R5/x weak-defs "1 load not read, so not compared" '"R5/x"' "$UNREAD"
blockers r5 "runtime_errors: a strong load unread, one blocker" 1

# M3: the subject counts only the loads that failed the call, not a system library the floor lacks beside them.
NETWORK=/System/Library/Frameworks/Network.framework/Versions/A/Network
vt_stub "$B/sys" "$B/Network" "$NETWORK" nw || exit 1
mkdir -p run/R7
printf 'int z(void);\nint nw(void);\nint main(void) { return z() + nw(); }\n' >"$B/r7.c"
"$CC" $VT_FF -nodefaultlibs -o run/R7/x "$B/r7.c" "$B/libz.dylib" "$B/Network" -rpath @loader_path/. "$SYS" || exit 1
verdict r7 R7
cites r7 "runtime_errors: one missing load beside a system one the floor lacks, 1 load" \
  R7/x weak-defs "1 load not read, so not compared" '"R7/x"' "$UNREAD"
# ... and a graph that fails after a missing load is said by its malformation, not by the count.
mkdir -p run/R8
cp run/R3/libbad.dylib run/R8/libbad.dylib
printf 'int z(void);\nint bd(void);\nint main(void) { return z() + bd(); }\n' >"$B/r8.c"
"$CC" $VT_FF -nodefaultlibs -o run/R8/x "$B/r8.c" "$B/libz.dylib" run/R8/libbad.dylib -rpath @loader_path/. "$SYS" || exit 1
verdict r8 R8
cites r8 "runtime_errors: a missing load, then a malformed one: the malformation" \
  R8/x weak-defs "not compared: R8/libbad.dylib: $LCNAME" '"R8/x"' "$FAILED"

# The reviewer's Swift app: @rpath/libswiftCore.dylib over LC_RPATH /usr/lib/swift and the app's Frameworks, which
# ships none. The loads check's blocker is the only one.
mkdir -p run/A.app/Contents/MacOS
vt_stub "$B/sys" "$B/rswift.dylib" @rpath/libswiftCore.dylib swc || exit 1
"$CC" $VT_FF -nodefaultlibs -o run/A.app/Contents/MacOS/a "$B/s.c" "$B/rswift.dylib" -rpath /usr/lib/swift \
  -rpath @executable_path/../Frameworks "$SYS" || exit 1
verdict aswift A.app
exits aswift "swift_rpath: exit 1" 1
blockers aswift "swift_rpath: one cause, one blocker" 1
has_re aswift "swift_rpath: the loads check's" '"check":"loads".*"severity":"blocker","subject":"@rpath/libswiftCore.dylib"'
cites aswift "swift_rpath: weak-defs speculative, citing it" \
  A.app/Contents/MacOS/a weak-defs "1 load not read, so not compared" '"A.app/Contents/MacOS/a"' "$UNREAD"

# A load by an absolute path off the system: outside the input, so not compared, speculative.
mkdir -p run/R6
vt_stub "$B/sys" "$B/libfoo.dylib" /usr/local/lib/libfoo.dylib foo || exit 1
printf 'int foo(void);\nint main(void) { return foo(); }\n' >"$B/r6.c"
"$CC" $VT_FF -nodefaultlibs -o run/R6/x "$B/r6.c" "$B/libfoo.dylib" "$SYS" || exit 1
verdict r6 R6
exits r6 "runtime_errors: an outside load, exit 0" 0
has r6 "runtime_errors: an outside load is speculative weak-defs" \
  "$(finding R6/x weak-defs "1 load not read, so not compared" speculative '' \
     "$(remedy none-known "its definitions could not be compared; the loads check says why it was not read" false)")"

# ---- location: the same input elsewhere, under another TMPDIR, gives the same bytes ----
mkdir -p "$T/far/a/b"
cp -R run/W "$T/far/a/b/W"
(cd / && TMPDIR=$T/stage "$V" $TABLES --report "$T/w2.json" "$T/far/a/b/W") >"$T/w2.out" 2>"$T/w2.err"; w2rc=$?
[ "$w2rc" = "$wrc" ] && cmp -s "$T/w.json" "$T/w2.json" && cmp -s "$T/w.out" "$T/w2.out" \
  && ok "location: W elsewhere, the same exit, report and summary" \
  || bad "location: W" "exit $w2rc, wanted $wrc; $(cmp "$T/w.json" "$T/w2.json"; cat "$T/w2.err")"

# ---- no_host_path: no report or summary names a host path or a lookup name ----
leaky() {  # FILE: what in it names a host path or a lookup name, a line each kind
  grep -qF -e "$T" "$1" && echo "$1: \$T"
  grep -qF -e /private/ "$1" && echo "$1: /private/"
  grep -qF -e /var/folders "$1" && echo "$1: /var/folders"
  grep -qE '/[0-9]+/' "$1" && echo "$1: a lookup name"
  grep -qE '"m[0-9]+h?"|/m[0-9]+h?"' "$1" && echo "$1: a stage name"
}
printf '%s\n' "{\"x\":\"$T/a\"}" '{"x":"/private/tmp"}' '{"x":"/var/folders/z"}' '{"x":"a/3/x"}' '{"x":"m12"}' >"$T/seeded"
[ "$(leaky "$T/seeded" | wc -l | tr -d ' ')" = 5 ] && ok "no_host_path: the sweep finds each kind in a seeded file" \
  || bad "no_host_path: positive control" "$(leaky "$T/seeded")"
rm -f "$T/seeded"
leaks=$(for f in "$T"/*.json "$T"/*.out; do leaky "$f"; done)
[ "$(ls "$T"/*.json | wc -l)" -ge 8 ] && [ -z "$leaks" ] && ok "no_host_path: $(ls "$T"/*.json | wc -l | tr -d ' ') reports and summaries" \
  || bad "no_host_path" "$leaks"
[ -z "$(ls -A "$T/stage")" ] && ok "every run removed its stage" || bad "stage left behind" "$(ls -AR "$T/stage")"

echo "verdict_runtimes_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_runtimes_test.sh'
