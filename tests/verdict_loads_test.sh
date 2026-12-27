#!/bin/sh
# platform: host-agnostic -- drydock-verdict's checks 6 and 7 (loads, symbol), --recaulk and --executable, on images
#   built here with clang22 against stub system dylibs under their real install names, on tests/fixtures/verdict's
#   zips, and against the committed floor tables; nothing it builds is run
#   usage: verdict_loads_test.sh INVENTORY_DRIVER LOADS_OPTS_DRIVER   (DRYDOCK_VERDICT names the drydock-verdict to run)
# Report assertions are on the report's exact bytes: one finding per line, compared whole.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
DRV=${1:?usage: verdict_loads_test.sh INVENTORY_DRIVER LOADS_OPTS_DRIVER}
LDRV=${2:?usage: verdict_loads_test.sh INVENTORY_DRIVER LOADS_OPTS_DRIVER}
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
FIX=$ROOT/tests/fixtures/verdict
FLOOR=$ROOT/reference/loads/floor.tsv
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-loads.XXXXXX") || exit 1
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
  (cd "$T/run" && TMPDIR=${VTMP:-$T/stage} "$V" $TABLES --report "$T/$name.json" "$@") >"$T/$name.out" 2>"$T/$name.err"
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
lacks() {  # NAME LABEL PATTERN: NAME has findings, and none matches the extended regex PATTERN
  if [ -z "$(findings "$1" 2>/dev/null)" ]; then bad "$2" "no findings at all"
  elif findings "$1" | grep -qE -- "$3"; then bad "$2" "$(findings "$1" | grep -E -- "$3")"; else ok "$2"; fi
}
exits() {  # NAME LABEL RC
  [ "$vrc" = "$3" ] && ok "$2" || bad "$2" "exit $vrc, wanted $3; stderr $(cat "$T/$1.err")"
}
# finding ADDRESS CHECK SUBJECT SEVERITY EVIDENCE REMEDY [ALTERNATIVES]: one finding as the report writes it
finding() {
  printf '{"address":"%s","alternatives":[%s],"check":"%s","evidence":{%s},"lowered":false,"remedy":%s,"severity":"%s","subject":"%s"}' \
    "$1" "${7:-}" "$2" "$5" "$6" "$4" "$3"
}
# remedy KIND TEXT SPECULATIVE [LINES [PROVIDER [TOOL]]]
remedy() {
  printf '{"kind":"%s","lines":[%s],"provider":%s,"speculative":%s,"text":"%s","tool":%s}' \
    "$1" "${4:-}" "${5:-null}" "$3" "$2" "${6:-null}"
}
NETWORK=/System/Library/Frameworks/Network.framework/Versions/A/Network
METAL=/System/Library/Frameworks/Metal.framework/Versions/A/Metal
MTL=_MTLCreateSystemDefaultDevice
BACKFILL_LIB=$(remedy back-fill "back-fill the library" false "" '"recaulk"')
BACKFILL_SYM=$(remedy back-fill "back-fill the symbol" false "" '"recaulk"')
REBUILD_SHIP=$(remedy rebuild "the input does not ship it" false)
NONE_KNOWN=$(remedy none-known "the member could not be examined" false)

mkdir "$T/run" "$T/build" "$T/stage"
B=$T/build
vt_system "$B/sys" || exit 1
SYS=$B/sys/libSystem.B.dylib
vt_stub "$B/sys" "$B/Network" "$NETWORK" nw || exit 1
printf 'void *MTLCreateSystemDefaultDevice(void) { return 0; }\n' >"$B/metal.c"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name "$METAL" -o "$B/Metal" "$B/metal.c" "$SYS" || exit 1
cd "$T" || exit 1

# ---- missing_framework_no_imports ----
printf 'int main(void) { return 0; }\n' >"$B/p1.c"
"$CC" $VT_FF -nodefaultlibs -o run/p1 "$B/p1.c" "$B/Network" "$SYS" || exit 1
verdict p1 p1
exits p1 "missing_framework_no_imports: exit 1" 1
has p1 "missing_framework_no_imports: a loads blocker, retype weak, not speculative" \
  "$(finding p1 loads "$NETWORK" blocker '"kind":"load","status":"unresolved","via":"absolute"' \
     "$(remedy recipe "load it weakly: nothing from it is bound strongly" false "\"dylib retype $NETWORK weak\"")")"

# ---- weak_missing_system ----
"$CC" $VT_FF -nodefaultlibs -o run/p1w "$B/p1.c" -Wl,-weak_library,"$B/Network" "$SYS" || exit 1
verdict p1w p1w
exits p1w "weak_missing_system: exit 0" 0
has p1w "weak_missing_system: a note" \
  "$(finding p1w loads "$NETWORK" note '"kind":"weak","status":"unresolved","via":"absolute"' null)"

# ---- missing_strong_symbol ----
printf 'void *MTLCreateSystemDefaultDevice(void);\nint main(void) { return MTLCreateSystemDefaultDevice() != 0; }\n' >"$B/p2.c"
"$CC" $VT_FF -nodefaultlibs -o run/p2 "$B/p2.c" "$B/Metal" "$SYS" || exit 1
verdict p2 p2
exits p2 "missing_strong_symbol: exit 1" 1
has p2 "missing_strong_symbol: a symbol blocker, weaken speculative, back-fill the alternative" \
  "$(finding p2 symbol "$MTL from $METAL" blocker '"arch":"x86_64","status":"missing"' \
     "$(remedy recipe "weaken the import; the guard is UNVERIFIED statically" true "\"import weaken $MTL $METAL\"")" "$BACKFILL_SYM")"
has p2 "missing_strong_symbol: a loads blocker, retype speculative, back-fill the alternative" \
  "$(finding p2 loads "$METAL" blocker '"kind":"load","status":"unresolved","via":"absolute"' \
     "$(remedy recipe "load it weakly; what is bound to it strongly still needs a remedy" true "\"dylib retype $METAL weak\"")" \
     "$BACKFILL_LIB")"

# ---- recaulk_redirect ----
mkdir -p "$T/R/lib/sub" "$T/R/bin"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name /usr/local/mavergreen/recaulk/lib/libRecaulkObjC.dylib \
  -o "$T/R/lib/libRecaulkObjC.dylib" "$B/metal.c" "$SYS" || exit 1
printf 'not a dylib\n' >"$T/R/lib/README"
verdict rk --recaulk "$T/R" p2
exits rk "recaulk_redirect: exit 1" 1
RK=@recaulk@/lib/libRecaulkObjC.dylib
has rk "recaulk_redirect: the library replaced, the symbol's remedy adds no line" \
  "$(finding p2 symbol "$MTL from $METAL" blocker '"arch":"x86_64","status":"missing"' \
     "$(remedy recipe "Recaulk's library, loaded in the library's place, exports it" false)")"
grep -qF '"draft_recipe":[{"address":"p2","lines":["dylib replace '"$METAL $RK"'"]}]' "$T/rk.json" \
  && ok "recaulk_redirect: the draft is the one replace" || bad "recaulk_redirect: draft" "$(cat "$T/rk.json")"
has rk "recaulk_redirect: the loads remedy is dylib replace" \
  "$(finding p2 loads "$METAL" blocker '"kind":"load","status":"unresolved","via":"absolute"' \
     "$(remedy recipe "load Recaulk's library in its place: it exports every import from it" false "\"dylib replace $METAL $RK\"")")"
grep -qE '"options":\{"depth":"light","executable":null,"recaulk":\{"dylibs":1,"exports_sha256":"[0-9a-f]{64}"\}\}' "$T/rk.json" \
  && ok "recaulk_redirect: the report records the dylib count and exports digest" || bad "recaulk_redirect: options" "$(cat "$T/rk.json")"
grep -qF "$T/R" "$T/rk.json" "$T/rk.out" && bad "recaulk_redirect: no R path" "$(cat "$T/rk.json")" \
  || ok "recaulk_redirect: the report and summary name no --recaulk path"
lacks rk "recaulk_redirect: no Recaulk-not-checked note" '"check":"recaulk"'
cp -R "$T/R" "$T/R2"
verdict rk2 --recaulk "$T/R2" p2
cmp -s "$T/rk.json" "$T/rk2.json" && ok "recaulk_redirect: the same Recaulk elsewhere, the same report" \
  || bad "recaulk_redirect: location" "$(cmp "$T/rk.json" "$T/rk2.json")"

# ---- recaulk_still_loaded: an import Recaulk lacks keeps the library loaded, weakly, so the others are redirected ----
printf 'void *MTLCreateSystemDefaultDevice(void) { return 0; }\nvoid *MTLOther(void) { return 0; }\n' >"$B/metal2.c"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name "$METAL" -o "$B/Metal2" "$B/metal2.c" "$SYS" || exit 1
printf 'void *MTLCreateSystemDefaultDevice(void);\nvoid *MTLOther(void);\nint main(void) { return MTLCreateSystemDefaultDevice() != MTLOther(); }\n' >"$B/p2b.c"
"$CC" $VT_FF -nodefaultlibs -o run/p2b "$B/p2b.c" "$B/Metal2" "$SYS" || exit 1
verdict rkb --recaulk "$T/R" p2b
has rkb "recaulk_still_loaded: append then redirect what Recaulk exports" \
  "$(finding p2b symbol "$MTL from $METAL" blocker '"arch":"x86_64","status":"missing"' \
     "$(remedy recipe "redirect the import to Recaulk's export" false "\"dylib append $RK\",\"import redirect $MTL $METAL $RK\"")" \
     "$(remedy recipe "weaken the import; the guard is UNVERIFIED statically" true "\"import weaken $MTL $METAL\""),$BACKFILL_SYM")"
has rkb "recaulk_still_loaded: weaken what it does not" \
  "$(finding p2b symbol "_MTLOther from $METAL" blocker '"arch":"x86_64","status":"missing"' \
     "$(remedy recipe "weaken the import; the guard is UNVERIFIED statically" true "\"import weaken _MTLOther $METAL\"")" "$BACKFILL_SYM")"
has rkb "recaulk_still_loaded: the load retyped weak" \
  "$(finding p2b loads "$METAL" blocker '"kind":"load","status":"unresolved","via":"absolute"' \
     "$(remedy recipe "load it weakly; what is bound to it strongly still needs a remedy" true "\"dylib retype $METAL weak\"")" \
     "$BACKFILL_LIB")"

# ---- recaulk_reexport: a library another re-exports whole counts as itself, under lib/ ----
mkdir -p "$T/R3/lib"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name /usr/local/mavergreen/recaulk/lib/libInner.dylib \
  -o "$T/R3/lib/libInner.dylib" "$B/metal.c" "$SYS" || exit 1
printf 'int outer(void) { return 0; }\n' >"$B/outer.c"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name /usr/local/mavergreen/recaulk/lib/libOuter.dylib \
  -o "$T/R3/lib/libOuter.dylib" "$B/outer.c" -Wl,-reexport_library,"$T/R3/lib/libInner.dylib" "$SYS" || exit 1
"$OTOOL" -l "$T/R3/lib/libOuter.dylib" | grep -q LC_REEXPORT_DYLIB || bad "recaulk_reexport: libOuter re-exports" "no LC_REEXPORT_DYLIB"
verdict rk3 --recaulk "$T/R3" p2
has rk3 "recaulk_reexport: the re-exported library is the provider, not the one re-exporting it" \
  "$(finding p2 loads "$METAL" blocker '"kind":"load","status":"unresolved","via":"absolute"' \
     "$(remedy recipe "load Recaulk's library in its place: it exports every import from it" false "\"dylib replace $METAL @recaulk@/lib/libInner.dylib\"")")"
mkdir -p "$T/R4/lib" "$T/R4/other"
cp "$T/R3/lib/libOuter.dylib" "$T/R4/lib/" && cp "$T/R3/lib/libInner.dylib" "$T/R4/other/"
verdict rk4 --recaulk "$T/R4" p2
has rk4 "recaulk_reexport: a whole-library re-export of one outside lib/ is not followed" \
  "$(finding p2 loads "$METAL" blocker '"kind":"load","status":"unresolved","via":"absolute"' \
     "$(remedy recipe "load it weakly; what is bound to it strongly still needs a remedy" true "\"dylib retype $METAL weak\"")" \
     "$BACKFILL_LIB")"

# ---- recaulk_tarball and an empty Recaulk ----
printf 'not really\n' >"$T/run/r.tar.gz"
verdict rtar --recaulk r.tar.gz p2
[ "$vrc" = 2 ] && [ ! -e "$T/rtar.json" ] \
  && grep -qxF 'drydock-verdict: --recaulk names a directory: unpack a standalone archive first' "$T/rtar.err" \
  && ok "recaulk_tarball: exit 2 and the message" || bad "recaulk_tarball" "exit $vrc, $(cat "$T/rtar.err")"
mkdir -p "$T/empty/lib"
verdict rempty --recaulk "$T/empty" p2
[ "$vrc" = 4 ] && [ ! -e "$T/rempty.json" ] && grep -qF 'holds no dylib under lib/' "$T/rempty.err" \
  && ok "recaulk: a directory with no dylib under lib/ exits 4" || bad "recaulk: empty" "exit $vrc, $(cat "$T/rempty.err")"

# ---- clock_gettime ----
cat >"$B/p4.c" <<'EOF'
int clock_gettime(int, void *);
extern int getentropy(void *, unsigned long) __attribute__((weak_import));
int main(void) { return clock_gettime(0, 0) + (getentropy ? getentropy(0, 0) : 0); }
EOF
"$CC" $VT_FF -nodefaultlibs -o run/p4 "$B/p4.c" "$SYS" || exit 1
verdict p4 p4
exits p4 "clock_gettime: exit 1" 1
has p4 "clock_gettime: imported strongly, a blocker" \
  "$(finding p4 symbol "_clock_gettime from /usr/lib/libSystem.B.dylib" blocker '"arch":"x86_64","status":"missing"' \
     "$(remedy recipe "weaken the import; the guard is UNVERIFIED statically" true "\"import weaken _clock_gettime /usr/lib/libSystem.B.dylib\"")" \
     "$BACKFILL_SYM")"
has p4 "clock_gettime: a weak import of an absent symbol, a note" \
  "$(finding p4 symbol "_getentropy from /usr/lib/libSystem.B.dylib" note '"arch":"x86_64","status":"weak-missing"' null)"
lacks p4 "clock_gettime: libSystem itself loads" '"check":"loads"'

# ---- outside_absolute ----
vt_stub "$B/sys" "$B/libfoo.dylib" /usr/local/lib/libfoo.dylib foo || exit 1
printf 'int foo(void);\nint main(void) { return foo(); }\n' >"$B/p6.c"
"$CC" $VT_FF -nodefaultlibs -o run/p6 "$B/p6.c" "$B/libfoo.dylib" "$SYS" || exit 1
verdict p6 p6
exits p6 "outside_absolute: exit 0" 0
has p6 "outside_absolute: speculative, a file outside the input" \
  "$(finding p6 loads /usr/local/lib/libfoo.dylib speculative '"kind":"load","status":"missing","via":"absolute"' \
     "$(remedy none-known "depends on a file outside the input" false)")"
lacks p6 "outside_absolute: no symbol finding for it" '"check":"symbol"'

# ---- app_reached ----
A=$T/run/X.app/Contents
mkdir -p "$A/MacOS" "$A/Frameworks"
vt_stub "$B/sys" "$A/Frameworks/libB.dylib" @executable_path/../Frameworks/libB.dylib fb || exit 1
printf 'int fb(void);\nint fa(void) { return fb(); }\n' >"$B/a.c"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name @rpath/libA.dylib -o "$A/Frameworks/libA.dylib" "$B/a.c" \
  "$A/Frameworks/libB.dylib" "$SYS" || exit 1
printf 'int fa(void);\nint main(void) { return fa(); }\n' >"$B/x.c"
"$CC" $VT_FF -nodefaultlibs -o "$A/MacOS/x" "$B/x.c" "$A/Frameworks/libA.dylib" -rpath @executable_path/../Frameworks "$SYS" || exit 1
verdict app X.app
exits app "app_reached: exit 0" 0
lacks app "app_reached: no loads or symbol finding" '"check":"(loads|symbol)"'

# ---- case_folded: a name found only case-insensitively, as 10.9.5's HFS+ found it ----
printf 'int fa(void);\nint fc(void);\nint main(void) { return fa() + fc(); }\n' >"$B/xc.c"
vt_stub "$B/sys" "$B/libCase.dylib" @executable_path/../Frameworks/libCase.dylib fc || exit 1
"$CC" $VT_FF -nodefaultlibs -o "$A/MacOS/x" "$B/xc.c" "$A/Frameworks/libA.dylib" "$B/libCase.dylib" \
  -rpath @executable_path/../Frameworks "$SYS" || exit 1
cp "$B/libCase.dylib" "$A/Frameworks/libcase.dylib.tmp" && mv "$A/Frameworks/libcase.dylib.tmp" "$A/Frameworks/libcase.dylib"
verdict case X.app
exits case "case_folded: exit 0" 0
has case "case_folded: a note, resolved case-insensitively" \
  "$(finding X.app/Contents/MacOS/x loads @executable_path/../Frameworks/libCase.dylib note \
     '"kind":"load","note":"resolved-case-insensitively","resolved_to":"X.app/Contents/Frameworks/libcase.dylib","status":"found","via":"executable_path"' null)"
rm -f "$A/Frameworks/libcase.dylib"

# ---- missing_rpath_lib ----
vt_stub "$B/sys" "$B/libgone.dylib" @rpath/libgone.dylib g1 || exit 1
vt_stub "$B/sys" "$B/libgone2.dylib" @loader_path/libgone2.dylib g2 || exit 1
printf 'int g1(void);\nint g2(void);\nint main(void) { return g1() + g2(); }\n' >"$B/g.c"
mkdir -p "$T/run/G.app/Contents/MacOS"
"$CC" $VT_FF -nodefaultlibs -o "$T/run/G.app/Contents/MacOS/x" "$B/g.c" "$B/libgone.dylib" "$B/libgone2.dylib" \
  -rpath @executable_path/../Frameworks "$SYS" || exit 1
verdict gone G.app
exits gone "missing_rpath_lib: exit 1" 1
has gone "missing_rpath_lib: @rpath, a blocker: rebuild" \
  "$(finding G.app/Contents/MacOS/x loads @rpath/libgone.dylib blocker '"kind":"load","status":"missing"' "$REBUILD_SHIP")"
has gone "missing_rpath_lib: @loader_path, a blocker: rebuild" \
  "$(finding G.app/Contents/MacOS/x loads @loader_path/libgone2.dylib blocker '"kind":"load","status":"missing","via":"loader_path"' "$REBUILD_SHIP")"
"$CC" $VT_FF -nodefaultlibs -o "$T/run/G.app/Contents/MacOS/x" "$B/g.c" -Wl,-weak_library,"$B/libgone.dylib" \
  -Wl,-weak_library,"$B/libgone2.dylib" -rpath @executable_path/../Frameworks "$SYS" || exit 1
verdict goneweak G.app
exits goneweak "missing_rpath_lib: made weak, exit 0" 0
has goneweak "missing_rpath_lib: weak @rpath, a note" \
  "$(finding G.app/Contents/MacOS/x loads @rpath/libgone.dylib note '"kind":"weak","status":"missing"' null)"
has goneweak "missing_rpath_lib: weak @loader_path, a note" \
  "$(finding G.app/Contents/MacOS/x loads @loader_path/libgone2.dylib note '"kind":"weak","status":"missing","via":"loader_path"' null)"

# ---- link_cycle_on_load_path ----
mkdir -p "$T/run/C.app/Contents/MacOS" "$T/run/C.app/Contents/Frameworks/F.framework"
vt_stub "$B/sys" "$B/F" @rpath/F.framework/F f || exit 1
printf 'int f(void);\nint main(void) { return f(); }\n' >"$B/cf.c"
"$CC" $VT_FF -nodefaultlibs -o "$T/run/C.app/Contents/MacOS/x" "$B/cf.c" "$B/F" -rpath @executable_path/../Frameworks "$SYS" || exit 1
ln -s F "$T/run/C.app/Contents/Frameworks/F.framework/F"
verdict cyc C.app
exits cyc "link_cycle_on_load_path: exit 1" 1
has cyc "link_cycle_on_load_path: a blocker at the link, needed by the executable" \
  "$(finding C.app/Contents/Frameworks/F.framework/F examined "needed by C.app/Contents/MacOS/x" blocker \
     '"load":"@rpath/F.framework/F","problem":"link cycle"' "$(remedy none-known "the member could not be examined" false)")"
lacks cyc "link_cycle_on_load_path: the load itself gets no second finding" '"check":"(loads|symbol)"'

# ---- app_in_zip_symlinked_framework ----
cp "$FIX/app-links.zip" "$T/run/"
verdict zl app-links.zip
exits zl "app_in_zip_symlinked_framework: exit 0" 0
lacks zl "app_in_zip_symlinked_framework: no loads, symbol or examined finding" '"check":"(loads|symbol|examined)"'

# ---- jni_in_jar ----
vt_jni "$B/sys" "$T/jni" || exit 1
cp "$FIX/jni.jar" "$T/run/"
verdict jar jni.jar
exits jar "jni_in_jar: exit 0" 0
has jar "jni_in_jar: libjvm is speculative: name the executable" \
  "$(finding jni.jar!lib/libj.jnilib loads @executable_path/../lib/server/libjvm.dylib speculative \
     '"kind":"load","status":"unknown-context","via":"executable_path"' \
     "$(remedy tool "the loading host is outside the input; name it with --executable" false "" null '"drydock-verdict"')")"
lacks jar "jni_in_jar: no loads or symbol finding for libdep" '"check":"(loads|symbol)".*libdep|libdep.*"check":"(loads|symbol)"'
lacks jar "jni_in_jar: no missing anywhere" '"status":"missing"'
verdict jarx --executable "$T/jni/J/bin/java" jni.jar
exits jarx "jni_in_jar: --executable, exit 0" 0
lacks jarx "jni_in_jar: --executable resolves libjvm" '"check":"(loads|symbol)"'
grep -qE '"executable":\{"name":"java","sha256":"[0-9a-f]{64}"\}' "$T/jarx.json" \
  && ok "jni_in_jar: the report records the executable's name and digest" || bad "jni_in_jar: options" "$(cat "$T/jarx.json")"
grep -qF "$T" "$T/jarx.json" "$T/jarx.out" && bad "jni_in_jar: no host path" "$(cat "$T/jarx.json")" || ok "jni_in_jar: no host path"

# ---- no_slice ----
mkdir -p "$T/run/N.app/Contents/MacOS" "$T/run/N.app/Contents/Frameworks"
vt_stub "$B/sys" "$B/libarm.dylib" @rpath/libarm.dylib fr || exit 1
printf 'int fr(void);\nint main(void) { return fr(); }\n' >"$B/n.c"
"$CC" $VT_FF -nodefaultlibs -o "$T/run/N.app/Contents/MacOS/x" "$B/n.c" "$B/libarm.dylib" -rpath @executable_path/../Frameworks "$SYS" || exit 1
cp "$B/libarm.dylib" "$T/run/N.app/Contents/Frameworks/libarm.dylib"
printf '\014\000\000\001\000\000\000\000' | dd of="$T/run/N.app/Contents/Frameworks/libarm.dylib" bs=1 seek=4 conv=notrunc 2>/dev/null
verdict nos N.app
has nos "no_slice: a loads blocker, rebuild" \
  "$(finding N.app/Contents/MacOS/x loads @rpath/libarm.dylib blocker '"kind":"load","status":"no-slice","via":"rpath:@executable_path/../Frameworks"' \
     "$(remedy rebuild "rebuild it for x86_64" false)")"

# ---- loads_malformed: an LC_LOAD_DYLIB whose name offset lies past its cmdsize ----
lcoff() { "$OTOOL" -l "$1" | awk -v want="$2" '$1 == "cmd" { c = $2 } $1 == "cmdsize" { if (c == want) { print 32 + off; exit } off += $2 }'; }
mkdir -p "$T/run/M"
vt_stub "$B/sys" "$T/run/M/bad.dylib" @rpath/bad.dylib bd "$B/Network" || exit 1
o=$(lcoff "$T/run/M/bad.dylib" LC_LOAD_DYLIB)
[ -n "$o" ] && printf '\377\000\000\000' | dd of="$T/run/M/bad.dylib" bs=1 seek=$((o + 8)) conv=notrunc 2>/dev/null || exit 1
vt_stub "$B/sys" "$T/run/M/good.dylib" @rpath/good.dylib gd "$B/Network" || exit 1
verdict mal M
exits mal "loads_malformed: exit 1" 1
LCNAME="a load command's name lies outside it"
has mal "loads_malformed: examined at it, a fixed reason" \
  "$(finding M/bad.dylib examined "loads: $LCNAME" blocker "\"check\":\"loads\",\"why\":\"$LCNAME\"" "$NONE_KNOWN")"
findings mal | grep -qF "{\"address\":\"M/good.dylib\",\"alternatives\":[],\"check\":\"loads\",\"evidence\":{\"kind\":\"load\",\"status\":\"unresolved\",\"via\":\"absolute\"}" \
  && ok "loads_malformed: the sibling still judged" || bad "loads_malformed: sibling" "$(findings mal)"

# ---- one_image_unmeasurable: a bind stream cut short ----
mkdir -p "$T/run/U"
printf 'int clock_gettime(int, void *);\nint u(void) { return clock_gettime(0, 0); }\n' >"$B/u.c"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name @rpath/one.dylib -o "$T/run/U/one.dylib" "$B/u.c" "$SYS" || exit 1
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name @rpath/two.dylib -o "$T/run/U/two.dylib" "$B/u.c" "$SYS" || exit 1
o=$(lcoff "$T/run/U/one.dylib" LC_DYLD_INFO_ONLY)
[ -n "$o" ] && printf '\003\000\000\000' | dd of="$T/run/U/one.dylib" bs=1 seek=$((o + 20)) conv=notrunc 2>/dev/null || exit 1
verdict um U
exits um "one_image_unmeasurable: exit 1" 1
BINDS="its x86_64 slice's binds are refused"
has um "one_image_unmeasurable: not examined at the broken one, a fixed reason" \
  "$(finding U/one.dylib examined "symbol: $BINDS" blocker "\"check\":\"symbol\",\"why\":\"$BINDS\"" "$NONE_KNOWN")"
has um "one_image_unmeasurable: the other's symbol finding still there" \
  "$(finding U/two.dylib symbol "_clock_gettime from /usr/lib/libSystem.B.dylib" blocker '"arch":"x86_64","status":"missing"' \
     "$(remedy recipe "weaken the import; the guard is UNVERIFIED statically" true "\"import weaken _clock_gettime /usr/lib/libSystem.B.dylib\"")" \
     "$BACKFILL_SYM")"

# ---- bundle_before_executable: a bundle that sorts first does not claim what the executable reaches ----
A2=$T/run/Y.app/Contents
mkdir -p "$A2/MacOS" "$A2/Frameworks"
vt_stub "$B/sys" "$B/libgone.dylib" @executable_path/../Frameworks/libgone.dylib fg || exit 1
printf 'int fg(void);\nint fa(void) { return fg(); }\n' >"$B/ya.c"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name @executable_path/../Frameworks/libA.dylib -o "$A2/Frameworks/libA.dylib" \
  "$B/ya.c" "$B/libgone.dylib" "$SYS" || exit 1
printf 'int fa(void);\nint main(void) { return fa(); }\n' >"$B/yx.c"
"$CC" $VT_FF -nodefaultlibs -o "$A2/MacOS/x" "$B/yx.c" "$A2/Frameworks/libA.dylib" "$SYS" || exit 1
verdict yapp Y.app
exits yapp "bundle_before_executable: without the bundle, exit 1" 1
YGONE=$(finding Y.app/Contents/Frameworks/libA.dylib loads @executable_path/../Frameworks/libgone.dylib blocker \
  '"kind":"load","status":"missing","via":"executable_path"' "$REBUILD_SHIP")
has yapp "bundle_before_executable: without the bundle, libA's blocker" "$YGONE"
printf 'int fa(void);\nint plug(void) { return fa(); }\n' >"$B/yp.c"
vt_stub "$B/sys" "$B/libAl.dylib" @loader_path/libA.dylib fa || exit 1
"$CC" $VT_FF -nodefaultlibs -bundle -o "$A2/Frameworks/P.bundle" "$B/yp.c" "$B/libAl.dylib" "$SYS" || exit 1
verdict ybun Y.app
exits ybun "bundle_before_executable: with P.bundle, still exit 1" 1
has ybun "bundle_before_executable: with P.bundle, libA's blocker kept" "$YGONE"

# ---- loads_fail_elsewhere: a graph that fails at another member names that member's address ----
mkdir -p "$T/run/M2"
cp "$T/run/M/bad.dylib" "$T/run/M2/bad.dylib"
vt_stub "$B/sys" "$B/m2bad.dylib" @loader_path/bad.dylib bd || exit 1
printf 'int bd(void);\nint main(void) { return bd(); }\n' >"$B/m2.c"
"$CC" $VT_FF -nodefaultlibs -o "$T/run/M2/x" "$B/m2.c" "$B/m2bad.dylib" "$SYS" || exit 1
verdict m2 M2
has m2 "loads_fail_elsewhere: examined at the executable, naming the member it failed at" \
  "$(finding M2/x examined "loads: M2/bad.dylib: $LCNAME" blocker "\"check\":\"loads\",\"why\":\"M2/bad.dylib: $LCNAME\"" "$NONE_KNOWN")"
has m2 "loads_fail_elsewhere: and at the member itself" \
  "$(finding M2/bad.dylib examined "loads: $LCNAME" blocker "\"check\":\"loads\",\"why\":\"$LCNAME\"" "$NONE_KNOWN")"
# A caller gets the address inside such a sentence apart, and only there; the report's bytes above don't have it.
why_at() {  # LABEL INPUT WANT: the driver's rows for INPUT
  got=$(cd "$T/run" && "$DRV" --why-at "$ROOT/reference/loads/floor.tsv" "$ROOT/reference/loads/exports.tsv.gz" "$2" 2>"$T/wa.err")
  [ "$got" = "$3" ] && ok "$1" || bad "$1" "got [$got], wanted [$3]; stderr $(cat "$T/wa.err")"
}
why_at "loads_fail_elsewhere: the other member's address is evidence of its own" M2 \
"M2/x	cxx-runtimes	not counted: M2/bad.dylib: $LCNAME	M2/bad.dylib
M2/x	examined	loads: M2/bad.dylib: $LCNAME	M2/bad.dylib
M2/x	weak-defs	not compared: M2/bad.dylib: $LCNAME	M2/bad.dylib"

# ---- executable_malformed: a malformed image in --executable's tree is context, outside the input ----
cp -R "$T/jni/J" "$T/jbad"
o=$(lcoff "$T/jbad/lib/server/libjvm.dylib" LC_ID_DYLIB)
[ -n "$o" ] && printf '\377\000\000\000' | dd of="$T/jbad/lib/server/libjvm.dylib" bs=1 seek=$((o + 8)) conv=notrunc 2>/dev/null || exit 1
verdict jarbad --executable "$T/jbad/bin/java" jni.jar
exits jarbad "executable_malformed: exit 0" 0
has jarbad "executable_malformed: libjvm speculative, a file outside the input" \
  "$(finding jni.jar!lib/libj.jnilib loads @executable_path/../lib/server/libjvm.dylib speculative \
     '"kind":"load","status":"outside","via":"executable_path"' "$(remedy none-known "depends on a file outside the input" false)")"
lacks jarbad "executable_malformed: nothing examined" '"check":"examined"'

# ---- executable_missing: what --executable's tree lacks is not the input's to ship ----
cp -R "$T/jni/J" "$T/jgone" && rm "$T/jgone/lib/server/libjvm.dylib"
verdict jargone --executable "$T/jgone/bin/java" jni.jar
exits jargone "executable_missing: exit 1" 1
has jargone "executable_missing: a blocker that names --executable's tree" \
  "$(finding jni.jar!lib/libj.jnilib loads @executable_path/../lib/server/libjvm.dylib blocker \
     '"kind":"load","status":"missing","via":"executable_path"' "$(remedy none-known "the tree of --executable does not hold it" false)")"

# ---- link_budget: a load through more links than 10.9's dyld follows is a blocker, never outside ----
mkdir -p "$T/run/C/ch"
vt_stub "$B/sys" "$B/chain.dylib" @loader_path/chain.dylib ch || exit 1
cp "$B/chain.dylib" "$T/run/C/real.dylib"
ln -s ch/c1 "$T/run/C/chain.dylib"
k=1; while [ $k -lt 40 ]; do ln -s c$((k + 1)) "$T/run/C/ch/c$k"; k=$((k + 1)); done
ln -s ../real.dylib "$T/run/C/ch/c40"
printf 'int ch(void);\nint main(void) { return ch(); }\n' >"$B/c.c"
"$CC" $VT_FF -nodefaultlibs -o "$T/run/C/x" "$B/c.c" "$B/chain.dylib" "$SYS" || exit 1
verdict chain C
exits chain "link_budget: a 41-link chain, exit 1" 1
has chain "link_budget: a blocker at the chain, more than 32 links" \
  "$(finding C/chain.dylib examined "needed by C/x" blocker '"load":"@loader_path/chain.dylib","problem":"more than 32 links"' \
     "$(remedy none-known "the member could not be examined" false)")"
lacks chain "link_budget: no load finding beside it" '"check":"loads"'

# ---- link_budget_path: the links of every component count, as the kernel counts them ----
mkchain() {  # DIR N: DIR/chain.dylib through N links to DIR/real.dylib
  mkdir -p "$1/ch"
  ln -s ch/c1 "$1/chain.dylib"
  k=1; while [ $k -lt $(($2 - 1)) ]; do ln -s c$((k + 1)) "$1/ch/c$k"; k=$((k + 1)); done
  ln -s ../real.dylib "$1/ch/c$k"
  cp "$B/chain.dylib" "$1/real.dylib"
}
vt_stub "$B/sys" "$B/lchain.dylib" @loader_path/l/chain.dylib ch || exit 1
for n in 31 32; do
  mkdir -p "$T/run/P$n" && mkchain "$T/run/P$n/d" $n && ln -s d "$T/run/P$n/l"
  "$CC" $VT_FF -nodefaultlibs -o "$T/run/P$n/x" "$B/c.c" "$B/lchain.dylib" "$SYS" || exit 1
done
verdict p31 P31
exits p31 "link_budget_path: l and a 31-link chain, 32 links, exit 0" 0
lacks p31 "link_budget_path: 32 links, no loads or examined blocker" '"check":"loads"|"severity":"blocker"'
verdict p32 P32
exits p32 "link_budget_path: l and a 32-link chain, 33 links, exit 1" 1
has p32 "link_budget_path: a blocker at the chain, more than 32 links" \
  "$(finding P32/d/chain.dylib examined "needed by P32/x" blocker '"load":"@loader_path/l/chain.dylib","problem":"more than 32 links"' \
     "$(remedy none-known "the member could not be examined" false)")"
why_at "link_budget_path: the loader's address is evidence of its own" P32 \
  "P32/d/chain.dylib	examined	needed by P32/x	P32/x"

# ---- executable_chain: past the link budget in --executable's tree is context, said as a cycle, not outside ----
cp -R "$T/jni/J" "$T/jch"
mv "$T/jch/lib/server/libjvm.dylib" "$T/jch/lib/real.dylib"
mkdir -p "$T/jch/lib/ch"
ln -s ../ch/c1 "$T/jch/lib/server/libjvm.dylib"
k=1; while [ $k -lt 40 ]; do ln -s c$((k + 1)) "$T/jch/lib/ch/c$k"; k=$((k + 1)); done
ln -s ../real.dylib "$T/jch/lib/ch/c40"
verdict jch --executable "$T/jch/bin/java" jni.jar
exits jch "executable_chain: exit 0" 0
has jch "executable_chain: speculative, status cycle" \
  "$(finding jni.jar!lib/libj.jnilib loads @executable_path/../lib/server/libjvm.dylib speculative \
     '"kind":"load","status":"cycle","via":"executable_path"' \
     "$(remedy none-known "outside the input, its path runs through a link cycle or more than 32 links" false)")"

# ---- executable_hint: a --executable that cannot be the executable is said on stderr ----
cp -R "$T/jni/J" "$T/jarm"
printf '\014\000\000\001\000\000\000\000' | dd of="$T/jarm/bin/java" bs=1 seek=4 conv=notrunc 2>/dev/null
verdict jarm --executable "$T/jarm/bin/java" jni.jar
grep -qxF "drydock-verdict: --executable $T/jarm/bin/java: it has no x86_64 slice; its LC_RPATHs are not searched" "$T/jarm.err" \
  && ok "executable_hint: no x86_64 slice" || bad "executable_hint: no slice" "exit $vrc: $(cat "$T/jarm.err")"
mkdir -p "$T/jout/bin" "$T/elsewhere"
cp "$T/jni/J/bin/java" "$T/elsewhere/java" && ln -s "$T/elsewhere/java" "$T/jout/bin/java"
verdict jout --executable "$T/jout/bin/java" jni.jar
grep -qxF "drydock-verdict: --executable $T/jout/bin/java: it resolves outside its directory's parent, so it is not read and its LC_RPATHs are not searched" "$T/jout.err" \
  && ok "executable_hint: outside its directory's parent" || bad "executable_hint: outside" "exit $vrc: $(cat "$T/jout.err")"
mkdir -p "$T/jtxt/bin" && printf 'not a program\n' >"$T/jtxt/bin/java"
verdict jtxt --executable "$T/jtxt/bin/java" jni.jar
grep -qxF "drydock-verdict: --executable $T/jtxt/bin/java: it cannot be read as a Mach-O; its LC_RPATHs are not searched" "$T/jtxt.err" \
  && ok "executable_hint: not a Mach-O" || bad "executable_hint: not a Mach-O" "exit $vrc: $(cat "$T/jtxt.err")"
mkdir -p "$T/jlnk" && cp -R "$T/jni/J/bin" "$T/jni/J/lib" "$T/jlnk/" && mv "$T/jlnk/bin/java" "$T/jlnk/bin/real-java"
mkdir -p "$T/jlnk/bin/ch" && ln -s ch/c1 "$T/jlnk/bin/java"
k=1; while [ $k -lt 33 ]; do ln -s c$((k + 1)) "$T/jlnk/bin/ch/c$k"; k=$((k + 1)); done
ln -s ../real-java "$T/jlnk/bin/ch/c33"
verdict jlnk --executable "$T/jlnk/bin/java" jni.jar
[ "$vrc" = 4 ] && grep -qxF "drydock-verdict: --executable $T/jlnk/bin/java: it resolves through more than 32 links, so it cannot be read" "$T/jlnk.err" \
  && ok "executable_hint: more than 32 links, exit 4, said so" || bad "executable_hint: links" "exit $vrc: $(cat "$T/jlnk.err")"
rm "$T/jlnk/bin/ch/c32" && ln -s ../real-java "$T/jlnk/bin/ch/c32"   # java and c1..c32: 33 links, which Linux opens
verdict jlnk33 --executable "$T/jlnk/bin/java" jni.jar
[ "$vrc" = 4 ] && grep -qxF "drydock-verdict: --executable $T/jlnk/bin/java: it resolves through more than 32 links, so it cannot be read" "$T/jlnk33.err" \
  && ok "executable_hint: 33 links, exit 4 on every host" || bad "executable_hint: 33 links" "exit $vrc: $(cat "$T/jlnk33.err")"
rm "$T/jlnk/bin/ch/c31" && ln -s ../real-java "$T/jlnk/bin/ch/c31"   # 32 links: read
verdict jlnk32 --executable "$T/jlnk/bin/java" jni.jar
[ "$vrc" != 4 ] && ! grep -q "links" "$T/jlnk32.err" \
  && ok "executable_hint: 32 links, read" || bad "executable_hint: 32 links" "exit $vrc: $(cat "$T/jlnk32.err")"
[ ! -s "$T/jarx.err" ] && ok "executable_hint: a good --executable, nothing said" || bad "executable_hint: good" "$(cat "$T/jarx.err")"

# ---- long_tmpdir: the same reports under a TMPDIR over 900 bytes ----
LONG=$T/l
while [ ${#LONG} -lt 920 ]; do LONG=$LONG/llllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllll; done
mkdir -p "$LONG"
# long_verdict NAME ARG...: verdict under $LONG. Not "VTMP=$LONG verdict": an assignment before a function call
# outlives it in POSIX sh (10.9's /bin/sh, dash), and every later row would run under $LONG.
long_verdict() { VTMP=$LONG; verdict "$@"; VTMP=; }
for run in mal m2 um; do
  case $run in mal) in=M ;; m2) in=M2 ;; um) in=U ;; esac
  long_verdict "$run.long" "$in"
  cmp -s "$T/$run.json" "$T/$run.long.json" && cmp -s "$T/$run.out" "$T/$run.long.out" \
    && ok "long_tmpdir: $in, the same report under a ${#LONG}-byte TMPDIR" || bad "long_tmpdir: $in" "exit $vrc: $(cat "$T/$run.long.err" "$T/$run.long.json")"
done
long_verdict jarbad.long --executable "$T/jbad/bin/java" jni.jar
cmp -s "$T/jarbad.json" "$T/jarbad.long.json" && ok "long_tmpdir: --executable malformed, the same report" \
  || bad "long_tmpdir: --executable malformed" "$(cat "$T/jarbad.long.json")"
# At --depth full each image's drydock-objc report is read back too: the same report under either TMPDIR, and into
# the no_host_path sweep below.
for run in app:X.app zl:app-links.zip jarx:jni.jar; do
  n=full-${run%%:*}
  verdict "$n" --depth full --references "$ROOT/reference/objc" --executable "$T/jni/J/bin/java" "${run#*:}"
  long_verdict "$n.long" --depth full --references "$ROOT/reference/objc" --executable "$T/jni/J/bin/java" "${run#*:}"
  cmp -s "$T/$n.json" "$T/$n.long.json" && grep -qE '"objc_manifest_sha256":"[0-9a-f]{64}"' "$T/$n.json" \
    && ok "long_tmpdir: ${run#*:} at full depth, the same report" \
    || bad "long_tmpdir: ${run#*:} at full depth" "exit $vrc: $(cat "$T/$n.err" "$T/$n.json")"
done
# app-links.zip ships its framework behind Versions/Current: drydock-objc reads it where the loads check found it.
[ "$vrc" != x ] && ! grep -qF '"check":"objc"' "$T/full-zl.json" && grep -qF '"result":"ready-to-try"' "$T/full-zl.json" \
  && ok "long_tmpdir: app-links.zip at full depth, its symlinked framework found: ready to try, no objc finding" \
  || bad "long_tmpdir: app-links.zip objc" "$(cat "$T/full-zl.json")"
grep -qF '"check":"objc","evidence":{"detail":"@executable_path/../Frameworks/libCase.dylib: missing, by the dependency map","loads_finding_at":"X.app/Contents/MacOS/x"},"lowered":false,"remedy":{"kind":"tool"' "$T/full-app.json" \
  && ! grep -q 'libA.dylib: \|libB.dylib: ' "$T/full-app.json" \
  && ok "long_tmpdir: X.app at full depth, objc missing only the library the loads check misses" \
  || bad "long_tmpdir: X.app objc" "$(cat "$T/full-app.json")"
[ -z "$(ls -A "$LONG")" ] && ok "long_tmpdir: no stage left" || bad "long_tmpdir: stage left" "$(ls -A "$LONG")"

# ---- parity: one table, read from the host within the tree's directory and by name, as a directory and as a zip ----
vt_parity "$B/sys" "$T/run/parity" || exit 1
"$LDRV" --floor "$FLOOR" --confine "$T/run/parity" "$T/run/parity/t/bin/x" >"$T/pc.tsv" 2>"$T/pc.err"
"$DRV" --loads parity/t/bin/x "$FLOOR" "$T/run/parity" >"$T/pd.tsv" 2>"$T/pd.err"
cp "$FIX/parity.zip" "$T/run/"
"$DRV" --loads parity.zip!t/bin/x "$FLOOR" "$T/run/parity.zip" >"$T/pz.tsv" 2>"$T/pz.err"
status_of() { awk -F'\t' -v n="$2" -v at="$3" -v col="$4" '$at == n { print $col; exit }' "$1"; }   # FILE NAME NAME_COL STATUS_COL
[ -s "$T/pc.tsv" ] && [ -s "$T/pd.tsv" ] && [ -s "$T/pz.tsv" ] || bad "parity: the three runs" "$(cat "$T/pc.err" "$T/pd.err" "$T/pz.err")"
# @fold: what the host's own volume does with a name differing only in case
: >"$T/CaseProbe"; if [ -e "$T/caseprobe" ]; then FOLD=found; else FOLD=missing; fi; rm -f "$T/CaseProbe"
printf '%s\n' "$VT_PARITY" | while read -r name host byname; do
  [ "$host" = @fold ] && host=$FOLD
  c=$(status_of "$T/pc.tsv" "$name" 4 6)
  d=$(status_of "$T/pd.tsv" "$name" 1 2)
  z=$(status_of "$T/pz.tsv" "$name" 1 2)
  [ "$c" = "$host" ] && [ "$d" = "$byname" ] && [ "$z" = "$byname" ] && echo "PASS parity: $name: $host / $byname / $byname" \
    || echo "FAIL parity: $name: host $c (want $host), directory $d, zip $z (want $byname)"
done >"$T/parity.out"
cat "$T/parity.out"
fails=$((fails + $(grep -c '^FAIL' "$T/parity.out")))
[ "$(grep -c '^PASS' "$T/parity.out")" = "$(printf '%s\n' "$VT_PARITY" | wc -l | tr -d ' ')" ] && ok "parity: every row run" \
  || bad "parity: rows" "$(cat "$T/parity.out")"
"$V" --walk "$T/run/parity.zip" | sed -n 's/^parity\.zip!\([^	]*\)	\([a-z]*\)	.*/\1 \2/p' | sort >"$T/wz"
"$V" --walk "$T/run/parity" | sed -n 's/^parity\/\([^	]*\)	\([a-z]*\)	.*/\1 \2/p' | sort >"$T/wd"
[ -s "$T/wz" ] && cmp -s "$T/wz" "$T/wd" && ok "parity: the committed zip holds the tree built here" \
  || bad "parity: zip and tree differ" "$(diff "$T/wz" "$T/wd")"
for w in parity.zip parity; do
  case $w in *.zip) pre=parity.zip! ;; *) pre=parity/ ;; esac
  "$V" --walk "$T/run/$w" >"$T/wb" 2>/dev/null
  p32=$(awk -F'\t' -v a="${pre}t/lib/pd/c32.dylib" '$1 == a { print $5 }' "$T/wb")
  p33=$(awk -F'\t' -v a="${pre}t/lib/pd/c33.dylib" '$1 == a { print $5 }' "$T/wb")
  [ "$p32" = - ] && [ "$p33" = "too many links" ] && ok "parity: the walk of $w, 32 links resolve, 33 are too many" \
    || bad "parity: walk boundary $w" "32: [$p32], 33: [$p33]"
done

# ---- no_host_path: no report or summary of this file, at either depth, names a host path or a lookup name ----
leaky() {  # FILE: what in it names a host path or a lookup name, a line each kind
  grep -qF -e "$T" "$1" && echo "$1: \$T"
  grep -qF -e /private/ "$1" && echo "$1: /private/"
  grep -qF -e /var/folders "$1" && echo "$1: /var/folders"
  grep -qE '/[0-9]+/' "$1" && echo "$1: a lookup name"
}
printf '%s\n' "{\"x\":\"$T/a\"}" '{"x":"/private/tmp"}' '{"x":"/var/folders/z"}' '{"x":"a/3/x"}' >"$T/seeded"
[ "$(leaky "$T/seeded" | wc -l | tr -d ' ')" = 4 ] && ok "no_host_path: the sweep finds each kind in a seeded file" \
  || bad "no_host_path: positive control" "$(leaky "$T/seeded")"
rm -f "$T/seeded"
leaks=$(for f in "$T"/*.json "$T"/*.out; do leaky "$f"; done)
[ "$(ls "$T"/*.json | wc -l)" -gt 20 ] && [ -z "$leaks" ] && ok "no_host_path: $(ls "$T"/*.json | wc -l | tr -d ' ') reports and summaries" \
  || bad "no_host_path" "$leaks"
[ -z "$(ls -A "$T/stage")" ] && ok "every run removed its stage" || bad "stage left behind" "$(ls -AR "$T/stage")"

echo "verdict_loads_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_loads_test.sh'
