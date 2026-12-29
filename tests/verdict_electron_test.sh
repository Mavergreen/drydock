#!/bin/sh
# platform: host-agnostic -- drydock-verdict on Electron apps built here with clang22: one cause, one blocker for
#   what only the runtime loads, and an ASAR's unpacked entries for another platform; nothing it builds is run
#   usage: verdict_electron_test.sh   (DRYDOCK_VERDICT names the drydock-verdict to run)
# Report assertions are on the report's exact bytes: one finding per line.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-electron.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1: $2"; fails=$((fails + 1)); }
. "$ROOT/tests/lib/toolchain.sh"
. "$ROOT/tests/lib/verdict-trees.sh"
TABLES="--floor $ROOT/reference/loads/floor.tsv --exports $ROOT/reference/loads/exports.tsv.gz"
REFS="--references $ROOT/reference/objc --resource-references $ROOT/reference/resources"

verdict() {  # NAME ARG...: run in $T/run, the report in $T/NAME.json; sets vrc
  name=$1; shift
  rm -f "$T/$name.json"
  (cd "$T/run" && TMPDIR=$T/stage "$V" $TABLES $REFS --report "$T/$name.json" "$@") >"$T/$name.out" 2>"$T/$name.err"
  vrc=$?
}
findings() {  # NAME: the report's findings, one a line
  [ -f "$T/$1.json" ] || return 0
  awk '{ s = s $0 } END {
    i = index(s, "\"findings\":["); if (!i) exit; s = substr(s, i + 12)
    j = index(s, "],\"inputs\":["); s = substr(s, 1, j - 1)
    while ((k = index(s, "},{\"address\":")) > 0) { print substr(s, 1, k); s = substr(s, k + 2) }
    if (s != "") print s }' "$T/$1.json"
}
matches() {  # NAME LABEL PATTERN: some finding matches the extended regex PATTERN
  if findings "$1" | grep -qE -- "$3"; then ok "$2"; else bad "$2" "none matches $3; findings: $(findings "$1")"; fi
}
counts() {  # NAME LABEL PATTERN N: N findings match PATTERN
  got=$(findings "$1" | grep -cE -- "$3")
  [ "$got" = "$4" ] && ok "$2" || bad "$2" "$got match $3, wanted $4: $(findings "$1")"
}
exits() {  # NAME LABEL RC
  [ "$vrc" = "$3" ] && ok "$2" || bad "$2" "exit $vrc, wanted $3; stderr $(cat "$T/$1.err")"
}
le32() { printf "\\$(printf %03o $(($1 & 255)))\\$(printf %03o $(($1 >> 8 & 255)))\\$(printf %03o $(($1 >> 16 & 255)))\\$(printf %03o $(($1 >> 24 & 255)))"; }
mkasar() {  # FILE JSON [DATA]: an ASAR whose header is JSON, DATA after it
  pad=$(( (4 - (${#2} + 4) % 4) % 4 ))
  { le32 4; le32 $((${#2} + 8 + pad)); le32 $((${#2} + 4 + pad)); le32 ${#2}; printf '%s' "$2"
    [ $pad -gt 0 ] && head -c $pad /dev/zero; printf '%s' "${3:-}"; } >"$1"
}
mkdir "$T/run" "$T/stage" "$T/build"
vt_system "$T/build/sys" || exit 1
SYS=$T/build/sys/libSystem.B.dylib

# ---- runtime_only: what only Electron Framework loads cites the electron blocker; what the app loads too is judged ----
A="$T/run/E.app/Contents"
FW=$A/Frameworks
EF="$FW/Electron Framework.framework/Versions/A"
mkdir -p "$A/MacOS" "$A/Resources" "$EF" "$FW/Dep.framework/Versions/A/Resources" "$FW/Both.framework/Versions/A" \
  "$FW/Dep.framework/Versions/A/Libraries"
printf 'int Kept(void) { return 1; }\n' >"$T/build/Kept.c"
"$CC" -mmacosx-version-min=11.0 -nodefaultlibs -dynamiclib -install_name "@rpath/Dep.framework/Versions/A/Libraries/Kept.dylib" \
  -o "$FW/Dep.framework/Versions/A/Libraries/Kept.dylib" "$T/build/Kept.c" "$SYS" || exit 1
for d in Dep Both; do
  printf 'int %s(void) { return 1; }\n' "$d" >"$T/build/$d.c"
  "$CC" -mmacosx-version-min=11.0 -nodefaultlibs -dynamiclib -install_name "@rpath/$d.framework/Versions/A/$d" \
    -o "$FW/$d.framework/Versions/A/$d" "$T/build/$d.c" "$SYS" || exit 1
done
printf 'int main(void) { return 0; }\n' >"$T/build/helper.c"
"$CC" -mmacosx-version-min=11.0 -nodefaultlibs -o "$FW/Dep.framework/Versions/A/Resources/Helper" "$T/build/helper.c" \
  "$SYS" || exit 1
printf 'int Dep(void);\nint Both(void);\nint ef(void) { return Dep() + Both(); }\n' >"$T/build/ef.c"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name '@rpath/Electron Framework.framework/Versions/A/Electron Framework' \
  -o "$EF/Electron Framework" "$T/build/ef.c" "$FW/Dep.framework/Versions/A/Dep" "$FW/Both.framework/Versions/A/Both" \
  "$SYS" || exit 1
printf 'int ef(void);\nint Both(void);\nint Kept(void);\nint main(void) { return ef() + Both() + Kept(); }\n' >"$T/build/m.c"
"$CC" $VT_FF -nodefaultlibs -o "$A/MacOS/E" "$T/build/m.c" "$EF/Electron Framework" "$FW/Both.framework/Versions/A/Both" \
  "$FW/Dep.framework/Versions/A/Libraries/Kept.dylib" -rpath @executable_path/../Frameworks "$SYS" || exit 1
mkasar "$A/Resources/app.asar" '{"files":{"main.js":{"size":3,"offset":"0"}}}' 'x;
'
verdict ro E.app
exits ro "runtime_only: exit 1" 1
counts ro "runtime_only: one electron blocker, at the bundle" '^\{"address":"E.app",.*"check":"electron",.*"severity":"blocker"' 1
DEP='E.app/Contents/Frameworks/Dep.framework/Versions/A'
matches ro "runtime_only: Dep's floor is speculative, citing the electron blocker" \
  "^\\{\"address\":\"$DEP/Dep\",.*\"check\":\"floor\",.*\"electron_finding_at\":\"E.app\".*\"severity\":\"speculative\",\"subject\":\"11.0\"\\}\$"
matches ro "runtime_only: so is the helper in Dep's framework, which nothing loads" \
  "^\\{\"address\":\"$DEP/Resources/Helper\",.*\"check\":\"floor\",.*\"electron_finding_at\":\"E.app\".*\"severity\":\"speculative\""
matches ro "runtime_only: an image in Dep's framework that the main executable loads keeps its floor blocker" \
  "^\\{\"address\":\"$DEP/Libraries/Kept.dylib\",.*\"check\":\"floor\",.*\"severity\":\"blocker\",\"subject\":\"11.0\"\\}\$"
counts ro "runtime_only: no other blocker in Dep's framework" '^\{"address":"E.app/Contents/Frameworks/Dep\.framework/.*"severity":"blocker"' 1
matches ro "runtime_only: Both, which the main executable loads too, keeps its floor blocker" \
  '^\{"address":"E.app/Contents/Frameworks/Both.framework/Versions/A/Both",.*"check":"floor",.*"severity":"blocker","subject":"11.0"\}$'
counts ro "runtime_only: Both cites nothing" '^\{"address":"E.app/Contents/Frameworks/Both\.framework/.*electron_finding_at' 0
counts ro "runtime_only: only Dep's and the helper's floors cite it" '"electron_finding_at"' 2
# Control: the same main executable loading Dep itself, so Dep is no runtime dependent.
"$CC" $VT_FF -nodefaultlibs -o "$A/MacOS/E" "$T/build/m.c" "$EF/Electron Framework" "$FW/Both.framework/Versions/A/Both" \
  "$FW/Dep.framework/Versions/A/Libraries/Kept.dylib" "$FW/Dep.framework/Versions/A/Dep" -rpath @executable_path/../Frameworks "$SYS" || exit 1
verdict both E.app
matches both "runtime_only: once the main executable loads Dep, its floor is a blocker" \
  "^\\{\"address\":\"$DEP/Dep\",.*\"check\":\"floor\",.*\"severity\":\"blocker\",\"subject\":\"11.0\"\\}\$"
counts both "runtime_only: and nothing cites the electron blocker" '"electron_finding_at"' 0
# outside_reentry: the main executable loads Dep by a path that leaves the input and comes back into it, which 10.9's
# dyld resolves to Dep while the app keeps its name: Dep keeps its blockers.
"$CC" -mmacosx-version-min=11.0 -nodefaultlibs -dynamiclib \
  -install_name '@loader_path/../../../E.app/Contents/Frameworks/Dep.framework/Versions/A/Dep' -o "$T/build/DepRe" \
  "$T/build/Dep.c" "$SYS" || exit 1
printf 'int ef(void);\nint Both(void);\nint Kept(void);\nint Dep(void);\nint main(void) { return ef() + Both() + Kept() + Dep(); }\n' \
  >"$T/build/mre.c"
"$CC" $VT_FF -nodefaultlibs -o "$A/MacOS/E" "$T/build/mre.c" "$EF/Electron Framework" "$FW/Both.framework/Versions/A/Both" \
  "$FW/Dep.framework/Versions/A/Libraries/Kept.dylib" "$T/build/DepRe" -rpath @executable_path/../Frameworks "$SYS" || exit 1
verdict re E.app
matches re "outside_reentry: the main executable's load leaves the input" \
  '^\{"address":"E.app/Contents/MacOS/E",.*"check":"loads",.*"severity":"speculative"'
matches re "outside_reentry: Dep, which that load re-enters, keeps its floor blocker" \
  "^\\{\"address\":\"$DEP/Dep\",.*\"check\":\"floor\",.*\"severity\":\"blocker\",\"subject\":\"11.0\"\\}\$"
counts re "outside_reentry: nothing in Dep's framework cites the electron blocker" \
  '^\{"address":"E.app/Contents/Frameworks/Dep\.framework/.*electron_finding_at' 0
rm -rf "$T/run/E.app"

# ---- refused: a main executable and an Electron Framework staging refuses for their chained fixups (more than 32
#      segments) are read for the load graph by their load commands; what the main executable loads keeps its
#      blockers even when the runtime loads it too, and what only the runtime loads cites the electron blocker ----
segs() {  # FILE: C defining 33 ints, each in a segment of its own
  i=0; : >"$1"
  while [ $i -lt 33 ]; do printf 'int s%d __attribute__((section("__S%d,__d"))) = %d;\n' $i $i $i >>"$1"; i=$((i + 1)); done
}
A="$T/run/R.app/Contents"
FW=$A/Frameworks
EF="$FW/Electron Framework.framework/Versions/A"
HA="$FW/R Helper.app/Contents/MacOS"
mkdir -p "$A/MacOS" "$A/Resources" "$EF" "$HA" "$FW/Shared.framework/Versions/A" "$FW/RtOnly.framework/Versions/A"
for d in Shared RtOnly; do
  printf 'int %s(void) { return 1; }\n' "$d" >"$T/build/$d.c"
  "$CC" -mmacosx-version-min=11.0 -nodefaultlibs -dynamiclib -install_name "@rpath/$d.framework/Versions/A/$d" \
    -o "$FW/$d.framework/Versions/A/$d" "$T/build/$d.c" "$SYS" || exit 1
done
segs "$T/build/segs.c"
printf 'int Shared(void);\nint RtOnly(void);\nint ef(void) { return Shared() + RtOnly(); }\n' >"$T/build/ref.c"
"$CC" -mmacosx-version-min=12.0 -Wl,-fixup_chains -nodefaultlibs -dynamiclib \
  -install_name '@rpath/Electron Framework.framework/Versions/A/Electron Framework' -o "$EF/Electron Framework" \
  "$T/build/ref.c" "$T/build/segs.c" "$FW/Shared.framework/Versions/A/Shared" "$FW/RtOnly.framework/Versions/A/RtOnly" \
  "$SYS" || exit 1
printf 'int ef(void);\nint Shared(void);\nint main(void) { return ef() + Shared(); }\n' >"$T/build/rm.c"
"$CC" -mmacosx-version-min=12.0 -Wl,-fixup_chains -nodefaultlibs -o "$A/MacOS/R" "$T/build/rm.c" \
  "$T/build/segs.c" "$EF/Electron Framework" "$FW/Shared.framework/Versions/A/Shared" -rpath @executable_path/../Frameworks \
  "$SYS" || exit 1
printf 'int ef(void);\nint main(void) { return ef(); }\n' >"$T/build/rh.c"
"$CC" $VT_FF -nodefaultlibs -o "$HA/R Helper" "$T/build/rh.c" "$EF/Electron Framework" \
  -rpath @executable_path/../../.. "$SYS" || exit 1
mkasar "$A/Resources/app.asar" '{"files":{"main.js":{"size":3,"offset":"0"}}}' 'x;
'
verdict rf R.app
RF='R.app/Contents/Frameworks'
# Electron Framework is built the same way, and as a runtime member has no finding of its own: RtOnly, which only
# its load commands name, is the evidence that its graph copy was read.
matches rf "refused: the main executable is refused for its chained fixups, so it is read by its load commands alone" \
  '^\{"address":"R.app/Contents/MacOS/R",.*"check":"examined",.*"severity":"blocker","subject":"chained-fixups: more than 32 LC_SEGMENT_64 commands'
matches rf "refused: Shared, which the refused main executable loads, keeps its floor blocker" \
  "^\\{\"address\":\"$RF/Shared.framework/Versions/A/Shared\",.*\"check\":\"floor\",.*\"severity\":\"blocker\",\"subject\":\"11.0\"\\}\$"
matches rf "refused: RtOnly, which only the refused Electron Framework loads, is speculative, citing the electron blocker" \
  "^\\{\"address\":\"$RF/RtOnly.framework/Versions/A/RtOnly\",.*\"check\":\"floor\",.*\"electron_finding_at\":\"R.app\".*\"severity\":\"speculative\",\"subject\":\"11.0\"\\}\$"
counts rf "refused: only RtOnly cites it" '"electron_finding_at"' 1
rm -rf "$T/run/R.app"

# ---- expath: a non-executable image's @executable_path loads resolve against the bundle's main executable, so what
#      an addon loads keeps its blockers though the runtime loads it too. unplaced: a load the graph cannot place
#      keeps every image of its file name, and the image a link of that name ends at; a root whose graph cannot be
#      read, or a member the walk could not read, keeps every blocker ----
# lcpatch FILE nsects: one more section in a thin image's first LC_SEGMENT_64 than its cmdsize holds.
# lcpatch FILE retype TEXT CMD: the LC_LOAD_DYLIB or LC_RPATH whose name holds TEXT made load command CMD. Fails when nothing
# matched, so a fixture cannot go unpatched. Read with od, written with dd: nothing it builds is run.
lcpatch() {
  at=$(od -An -tu1 -v -N65536 "$1" | awk -v op="$2" -v text="${3:-}" '
    function u32(o) { return b[o] + b[o + 1] * 256 + b[o + 2] * 65536 + b[o + 3] * 16777216 }
    { for (i = 1; i <= NF; i++) b[n++] = $i }
    END {
      off = 32
      for (i = 0; i < u32(16) && off + 12 <= n; i++) {
        cmd = u32(off)
        if (op == "nsects" && cmd == 25) { print off + 64, u32(off + 64) + 1; exit }
        if (op == "retype" && (cmd == 12 || cmd == 2147483676)) {
          s = ""
          for (k = off + u32(off + 8); k < n && b[k] != 0; k++) s = s sprintf("%c", b[k])
          if (index(s, text)) { print off, -1; exit }
        }
        off += u32(off + 4)
      }
    }')
  [ -n "$at" ] || return 1
  v=${at#* }; [ "$2" = retype ] && v=$(($4))
  le32 "$v" | dd of="$1" bs=1 seek="${at% *}" conv=notrunc 2>/dev/null
}
mkexpath() {  # APP EXEC OTHER ESCAPE [DYLD]: APP.app, its Info.plist naming CFBundleExecutable EXEC (none when empty), a
  # second executable Other, with an LC_RPATH of its own, when OTHER is 1; Electron Framework loads Squirrel (an
  # @executable_path install name), Decoy's Squirrel and Rt (@rpath), libfoo through its link, and a Squirrel nowhere
  # in the app; Resources/addon.node loads Squirrel, libfoo, a system Squirrel the app lacks; app.asar names an
  # unpacked gone.node the app lacks, which no image can load. ESCAPE:
  #   1: the addon loads a library whose install name holds a TAB
  #   2: the addon holds 100000 bytes more
  #   3: the addon loads libbar, a link leaving the app
  #   4: the addon's load commands are malformed
  #   5: the addon loads T1 and T2, two files with one install id, and libz, whose install id is a system library's,
  #      after that system library; Electron Framework loads T2 and libz
  #   6, 7, 8: the addon's load of Squirrel, its last, is LC_LAZY_LOAD_DYLIB, LC_PREBOUND_DYLIB or LC_LOADFVMLIB
  #   9: the addon is fat, and only its x86_64h slice loads Squirrel
  #   10: the addon loads Dup1's libdup by @rpath, which the main executable's LC_RPATH resolves; Electron Framework
  #       loads Dup2's libdup
  #   11: the main executable has an LC_DYLD_ENVIRONMENT setting DYLD_LIBRARY_PATH
  #   12: the addon loads NonAscii-\303\204.dylib (an A with a diaeresis), which the app lacks
  #   13: Info.plist's LSEnvironment sets DYLD_INSERT_LIBRARIES
  #   14: an XPC service's Info.plist's LSEnvironment sets DYLD_LIBRARY_PATH
  #   15: the addon loads D, whose install id is the name the graph asks e.node by, then e.node, a bundle with no
  #       install id; Electron Framework loads e.node
  #   16: as 12, that load the addon's last, made LC_LAZY_LOAD_DYLIB
  #   17: Info.plist is a link to Resources/info-env.plist
  #   18: Info.plist is named info.plist
  #   19: Info.plist is a link leaving the input
  #   20: Info-macos.plist beside Info.plist names Other as CFBundleExecutable
  #   21: Info-macos.plist beside Info.plist names EXEC too, and holds the LSEnvironment DYLD says; Info.plist's sets
  #       no DYLD_ variable
  # DYLD: 1 when Info.plist's LSEnvironment sets DYLD_INSERT_LIBRARIES
  A="$T/run/$1.app/Contents"
  FW=$A/Frameworks
  EF="$FW/Electron Framework.framework/Versions/A"
  SQ=$FW/Squirrel.framework/Versions/A
  DC=$FW/Decoy.framework/Versions/A
  mkdir -p "$A/MacOS" "$A/Resources" "$EF" "$SQ" "$DC/Libraries" "$T/build/nw" "$T/build/gone" "$T/build/esc"
  plenv='<key>LSEnvironment</key><dict><key>MallocNanoZone</key><string>0</string></dict>'
  { [ "$4" = 13 ] || [ "${5:-}" = 1 ]; } && plenv='<key>LSEnvironment</key><dict><key>DYLD_INSERT_LIBRARIES</key><string>x.dylib</string></dict>'
  wplist() {  # FILE EXEC ENV: a plist naming EXEC, its LSEnvironment ENV
    printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>' \
      '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">' \
      '<plist version="1.0"><dict><key>CFBundleExecutable</key><string>'"$2"'</string>'"$3"'</dict></plist>' >"$1"
  }
  plain='<key>LSEnvironment</key><dict><key>MallocNanoZone</key><string>0</string></dict>'
  case $4 in
    20) wplist "$A/Info.plist" "$2" "$plenv"; wplist "$A/Info-macos.plist" Other "$plain";;
    21) wplist "$A/Info.plist" "$2" "$plain"; wplist "$A/Info-macos.plist" "$2" "$plenv";;
    *) [ -n "$2" ] && wplist "$A/Info.plist" "$2" "$plenv";;
  esac
  case $4 in
    17) mv "$A/Info.plist" "$A/Resources/info-env.plist"; ln -s Resources/info-env.plist "$A/Info.plist";;
    18) mv "$A/Info.plist" "$A/Info.tmp"; mv "$A/Info.tmp" "$A/info.plist";;
    19) rm -f "$A/Info.plist"; ln -s ../../../outside.plist "$A/Info.plist";;
  esac
  [ "$4" = 14 ] && { mkdir -p "$A/XPCServices/Svc.xpc/Contents"
    printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>' '<plist version="1.0"><dict>' \
      '<key>LSEnvironment</key><dict><key>DYLD_LIBRARY_PATH</key><string>/x</string></dict></dict></plist>' \
      >"$A/XPCServices/Svc.xpc/Contents/Info.plist"; }
  lib() {  # FILE INSTALL-NAME SYMBOL: a dylib at macOS 11 defining SYMBOL
    printf 'int %s(void) { return 1; }\n' "$3" >"$T/build/$3.c"
    "$CC" -mmacosx-version-min=11.0 -nodefaultlibs -dynamiclib -install_name "$2" -o "$1" "$T/build/$3.c" "$SYS" || exit 1
  }
  lib "$SQ/Squirrel" @executable_path/../Frameworks/Squirrel.framework/Versions/A/Squirrel Squirrel
  lib "$DC/Squirrel" @rpath/Decoy.framework/Versions/A/Squirrel Decoy
  lib "$DC/Libraries/Rt.dylib" @rpath/Decoy.framework/Versions/A/Libraries/Rt.dylib Rt
  lib "$FW/libfoo.1.dylib" @executable_path/../Frameworks/libfoo.dylib Foo
  ln -s libfoo.1.dylib "$FW/libfoo.dylib"
  lib "$T/build/nw/Squirrel" @loader_path/Nowhere/Squirrel Nw
  lib "$T/build/gone/Squirrel" /System/Library/Frameworks/Gone.framework/Versions/A/Squirrel Gone
  lib "$T/build/esc/Escape.dylib" "$(printf '@loader_path/Es\tcape.dylib')" Esc
  efx=; efc=; adx=; adc=
  if [ "$4" = 5 ]; then
    mkdir -p "$T/build/stub"
    for t in T1 T2; do
      lib "$T/build/stub/$t.dylib" "@executable_path/../Frameworks/$t.dylib" $t
      lib "$FW/$t.dylib" @rpath/Twin.dylib $t
    done
    lib "$T/build/stub/libz.dylib" /usr/lib/libz.1.dylib Zs
    lib "$T/build/stub/Vz.dylib" @executable_path/../Frameworks/libz.dylib Zv
    lib "$FW/libz.dylib" /usr/lib/libz.1.dylib Zv
    efx="$T/build/stub/T2.dylib $T/build/stub/Vz.dylib"; efc=' + T2() + Zv()'
    adx="$T/build/stub/T1.dylib $T/build/stub/T2.dylib $T/build/stub/libz.dylib $T/build/stub/Vz.dylib"
    adc=' + T1() + T2() + Zs() + Zv()'
  fi
  if [ "$4" = 10 ]; then
    mkdir -p "$FW/Dup1" "$FW/Dup2"
    lib "$FW/Dup1/libdup.dylib" @rpath/Dup1/libdup.dylib Dup1
    lib "$FW/Dup2/libdup.dylib" @rpath/Dup2/libdup.dylib Dup2
    efx="$FW/Dup2/libdup.dylib"; efc=' + Dup2()'; adx="$FW/Dup1/libdup.dylib"; adc=' + Dup1()'
  fi
  case $4 in
    12|16)
      mkdir -p "$T/build/stub"
      lib "$T/build/stub/na.dylib" "$(printf '@executable_path/../Frameworks/NonAscii-\303\204.dylib')" NonA
      [ "$4" = 12 ] && { adx="$T/build/stub/na.dylib"; adc=' + NonA()'; };;
    15)
      mkdir -p "$T/build/stub"
      lib "$T/build/stub/D.dylib" @executable_path/../Frameworks/D.dylib Dd
      lib "$FW/D.dylib" /0/Contents/MacOS/../Resources/e.node Dd
      lib "$T/build/stub/E.dylib" @executable_path/../Resources/e.node En
      printf 'int En(void) { return 1; }\n' >"$T/build/en.c"
      "$CC" -mmacosx-version-min=11.0 -nodefaultlibs -bundle -o "$A/Resources/e.node" "$T/build/en.c" "$SYS" || exit 1
      efx="$T/build/stub/E.dylib"; efc=' + En()'
      adx="$T/build/stub/D.dylib $T/build/stub/E.dylib"; adc=' + Dd() + En()';;
  esac
  printf 'int Squirrel(void);\nint Decoy(void);\nint Rt(void);\nint Foo(void);\nint Nw(void);\nint T2(void);\n' \
    >"$T/build/xef.c"
  printf 'int En(void);\n' >>"$T/build/xef.c"
  printf 'int Zv(void);\nint Dup2(void);\nint ef(void) { return Squirrel() + Decoy() + Rt() + Foo() + Nw()%s; }\n' \
    "$efc" >>"$T/build/xef.c"
  "$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name '@rpath/Electron Framework.framework/Versions/A/Electron Framework' \
    -o "$EF/Electron Framework" "$T/build/xef.c" "$SQ/Squirrel" "$DC/Squirrel" "$DC/Libraries/Rt.dylib" \
    "$FW/libfoo.1.dylib" "$T/build/nw/Squirrel" $efx "$SYS" || exit 1
  printf 'int ef(void);\nint main(void) { return ef(); }\n' >"$T/build/xm.c"
  envr=; [ "$4" = 11 ] && envr='-rpath DYLD_LIBRARY_PATH=@executable_path/../Env'
  "$CC" $VT_FF -nodefaultlibs -o "$A/MacOS/$1" "$T/build/xm.c" "$EF/Electron Framework" \
    -rpath @executable_path/../Frameworks $envr "$SYS" || exit 1
  [ "$4" = 11 ] && { lcpatch "$A/MacOS/$1" retype DYLD_LIBRARY_PATH= 0x27 || exit 1; }
  [ "$3" = 1 ] && { "$CC" $VT_FF -nodefaultlibs -o "$A/MacOS/Other" "$T/build/helper.c" -rpath @executable_path/../Wrong \
    "$SYS" || exit 1; }
  esc=; [ "$4" = 1 ] && esc=$T/build/esc/Escape.dylib
  [ "$4" = 3 ] && { lib "$T/build/esc/libbar.dylib" @executable_path/../Frameworks/libbar.dylib Bar
    esc=$T/build/esc/libbar.dylib; ln -s /nonexistent/libbar.dylib "$FW/libbar.dylib"; }
  printf 'int Squirrel(void);\nint Foo(void);\nint Gone(void);\nint T1(void);\nint T2(void);\nint Zs(void);\n' \
    >"$T/build/addon.c"
  sqc='Squirrel() + '
  case $4 in 6|7|8) sqc=;; esac
  printf 'int Zv(void);\nint Dup1(void);\nint NonA(void);\nint Dd(void);\nint En(void);\n' >>"$T/build/addon.c"
  printf 'int addon(void) { return %sFoo() + Gone()%s; }\n' "$sqc" "$adc" >>"$T/build/addon.c"
  [ "$4" = 2 ] && printf 'char pad[100000] = { 1 };\n' >>"$T/build/addon.c"
  "$CC" -mmacosx-version-min=11.0 -nodefaultlibs -bundle -o "$A/Resources/addon.node" \
    "$T/build/addon.c" "$SQ/Squirrel" "$FW/libfoo.1.dylib" "$T/build/gone/Squirrel" $esc $adx "$SYS" || exit 1
  case $4 in
    4) lcpatch "$A/Resources/addon.node" nsects || exit 1;;
    16)
      "$CC" -mmacosx-version-min=11.0 -nodefaultlibs -bundle -o "$A/Resources/addon.node" \
        "$T/build/addon.c" "$SQ/Squirrel" "$FW/libfoo.1.dylib" "$T/build/gone/Squirrel" "$SYS" "$T/build/stub/na.dylib" \
        || exit 1
      lcpatch "$A/Resources/addon.node" retype NonAscii- 0x20 || exit 1;;
    6|7|8)
      "$CC" -mmacosx-version-min=11.0 -nodefaultlibs -bundle -o "$A/Resources/addon.node" "$T/build/addon.c" \
        "$FW/libfoo.1.dylib" "$T/build/gone/Squirrel" "$SYS" "$SQ/Squirrel" || exit 1
      lcpatch "$A/Resources/addon.node" retype Squirrel.framework \
        "$(case $4 in (6) echo 0x20;; (7) echo 0x10;; (8) echo 0x6;; esac)" || exit 1;;
    9)
      printf 'int Foo(void);\nint addon(void) { return Foo(); }\n' >"$T/build/addon64.c"
      "$CC" -mmacosx-version-min=11.0 -nodefaultlibs -bundle -o "$T/build/addon64.node" "$T/build/addon64.c" \
        "$FW/libfoo.1.dylib" "$SYS" || exit 1
      mv "$A/Resources/addon.node" "$T/build/addonh.node"
      printf '\010\000\000\000' | dd of="$T/build/addonh.node" bs=1 seek=8 conv=notrunc 2>/dev/null || exit 1
      "$LIPO" -create "$T/build/addon64.node" "$T/build/addonh.node" -output "$A/Resources/addon.node" || exit 1;;
  esac
  mkasar "$A/Resources/app.asar" '{"files":{"main.js":{"size":3,"offset":"0"},"gone.node":{"size":4,"unpacked":true}}}' 'x;
'
}
floor_is() {  # NAME LABEL ADDRESS SEVERITY: ADDRESS's floor finding has SEVERITY, citing the electron blocker if speculative
  fe=; [ "$4" = speculative ] && fe=".*\"electron_finding_at\":\"${3%%/*}\""
  matches "$1" "$2" "^\\{\"address\":\"$3\",.*\"check\":\"floor\"$fe.*\"severity\":\"$4\",\"subject\":\"11.0\"\\}\$"
}
expath() {  # APP LABEL: Squirrel, which the addon loads, and libfoo keep their blockers; Decoy's Squirrel and Rt cite
  F="$1.app/Contents/Frameworks"
  floor_is "$1" "$2: Squirrel, which the addon loads through @executable_path, keeps its floor blocker" \
    "$F/Squirrel.framework/Versions/A/Squirrel" blocker
  floor_is "$1" "$2: so does libfoo, which the addon loads through a link" "$F/libfoo.1.dylib" blocker
  floor_is "$1" "$2: Decoy's Squirrel, which only the runtime loads, is speculative" \
    "$F/Decoy.framework/Versions/A/Squirrel" speculative
  floor_is "$1" "$2: so is Rt, which only the runtime loads" "$F/Decoy.framework/Versions/A/Libraries/Rt.dylib" speculative
  counts "$1" "$2: only Decoy's Squirrel and Rt cite it" '"electron_finding_at"' 2
  counts "$1" "$2: no note that demotion was not applied" '"subject":"no blocker made speculative"' 0
}
unplaced() {  # APP LABEL: the addon's loads unplaced, Squirrel, Decoy's Squirrel and libfoo keep their blockers
  F="$1.app/Contents/Frameworks"
  floor_is "$1" "$2: Squirrel keeps its floor blocker" "$F/Squirrel.framework/Versions/A/Squirrel" blocker
  floor_is "$1" "$2: so does Decoy's Squirrel, which has the same file name, though Rt in its framework cites" \
    "$F/Decoy.framework/Versions/A/Squirrel" blocker
  floor_is "$1" "$2: so does libfoo, which a link of the load's file name ends at" "$F/libfoo.1.dylib" blocker
  floor_is "$1" "$2: Rt, which only the runtime loads, is speculative" \
    "$F/Decoy.framework/Versions/A/Libraries/Rt.dylib" speculative
  counts "$1" "$2: only Rt cites it" '"electron_finding_at"' 1
  counts "$1" "$2: no note that demotion was not applied" '"subject":"no blocker made speculative"' 0
}
blinded() {  # APP LABEL MEMBER REASON: APP's electron blocker is there and nothing cites it, and one note at APP says
  # demotion was not applied, for REASON at MEMBER, below APP.app
  counts "$1" "$2: one electron blocker, at the bundle" "^\\{\"address\":\"$1.app\",.*\"check\":\"electron\",.*\"severity\":\"blocker\"" 1
  counts "$1" "$2: nothing cites it" '"electron_finding_at"' 0
  matches "$1" "$2: a note says demotion was not applied, and why" \
    "^\\{\"address\":\"$1.app\",\"alternatives\":\\[\\],\"check\":\"electron\",\"evidence\":\\{\"member\":\"$1.app/$3\",\"reason\":\"$4\"\\},\"lowered\":false,\"remedy\":null,\"severity\":\"note\",\"subject\":\"no blocker made speculative\"\\}\$"
  counts "$1" "$2: and only one" '"subject":"no blocker made speculative"' 1
}
mkexpath X X 1 0; verdict X X.app; expath X "expath, Info.plist naming the main executable"
matches X "expath: app.asar's gone.node is missing, and nothing is cited the less" \
  '^\{"address":"X.app/Contents/Resources/app.asar!gone.node",.*"check":"examined",.*"subject":"unpacked file missing"\}$'
rm -rf "$T/run/X.app"
mkexpath Z '' 0 0; verdict Z Z.app; expath Z "expath, no Info.plist and one executable"; rm -rf "$T/run/Z.app"
mkexpath Y '' 1 0; verdict Y Y.app; unplaced Y "unplaced, no Info.plist and two executables"; rm -rf "$T/run/Y.app"
mkexpath W Gone 0 0; verdict W W.app; unplaced W "unplaced, Info.plist naming an executable the app lacks"
rm -rf "$T/run/W.app"
mkexpath V V 1 1; verdict V V.app; exits V "unreadable: exit 1" 1
floor_is V "unreadable: an addon whose graph cannot be read keeps Rt's floor blocker" \
  "V.app/Contents/Frameworks/Decoy.framework/Versions/A/Libraries/Rt.dylib" blocker
blinded V unreadable Contents/Resources/addon.node "an image's load graph cannot be read"
rm -rf "$T/run/V.app"
mkexpath Q '' 1 3; verdict Q Q.app
floor_is Q "unplaced link: a load that ends at a link whose own end cannot be placed keeps Rt's floor blocker" \
  "Q.app/Contents/Frameworks/Decoy.framework/Versions/A/Libraries/Rt.dylib" blocker
blinded Q "unplaced link" Contents/Frameworks/libbar.dylib "a link a load could name cannot be placed"
# The same app with a member over the size limit as well: the note names the reason found first, the unread member.
mv "$T/run/Q.app" "$T/run/G.app"
head -c 100000 /dev/zero >"$T/run/G.app/Contents/Resources/big.bin"
verdict G --limits 8,1000000,90000,68719476736,1000 G.app
blinded G "two reasons" Contents/Resources/big.bin "a member was not read"
rm -rf "$T/run/G.app"
# Every other member of U.app is under 90000 bytes, so the walk reads them all, Electron Framework among them.
mkexpath U U 1 2; verdict U --limits 8,1000000,90000,68719476736,1000 U.app; exits U "unread member: exit 1" 1
matches U "unread member: the addon is over the member size limit, so not examined" \
  '^\{"address":"U.app/Contents/Resources/addon.node",.*"check":"examined",.*"severity":"blocker","subject":"larger than the member size limit"'
counts U "unread member: it is the only member over the limit" '"check":"examined",.*"problem":"larger than the member size limit"' 1
floor_is U "unread member: Squirrel, which the unread addon could load, keeps its floor blocker" \
  "U.app/Contents/Frameworks/Squirrel.framework/Versions/A/Squirrel" blocker
blinded U "unread member" Contents/Resources/addon.node "a member was not read"
rm -rf "$T/run/U.app"
mkexpath M M 1 4; verdict M M.app
matches M "malformed: the addon's load commands are malformed" \
  '^\{"address":"M.app/Contents/Resources/addon.node",.*"check":"examined",.*"subject":"format: malformed load commands"'
floor_is M "malformed: Squirrel, which the malformed addon could load, keeps its floor blocker" \
  "M.app/Contents/Frameworks/Squirrel.framework/Versions/A/Squirrel" blocker
blinded M malformed Contents/Resources/addon.node "an image's load commands cannot be read"
rm -rf "$T/run/M.app"
mkexpath H H 1 9; verdict H H.app
floor_is H "x86_64h: Squirrel, which only the addon's x86_64h slice loads, keeps its floor blocker" \
  "H.app/Contents/Frameworks/Squirrel.framework/Versions/A/Squirrel" blocker
blinded H x86_64h 'Contents/Resources/addon.node!x86_64h' "an image has an x86_64h slice, whose loads are not graphed"
rm -rf "$T/run/H.app"
mkexpath S S 1 5; verdict S S.app; expath S "shared ids"
floor_is S "shared ids: T1, which the addon loads, keeps its floor blocker" "S.app/Contents/Frameworks/T1.dylib" blocker
floor_is S "shared ids: so does T2, which the addon loads too, though T1 has its install id" \
  "S.app/Contents/Frameworks/T2.dylib" blocker
floor_is S "shared ids: so does libz, which the addon loads, though a system library has its install id" \
  "S.app/Contents/Frameworks/libz.dylib" blocker
rm -rf "$T/run/S.app"
for k in 6:LC_LAZY_LOAD_DYLIB 7:LC_PREBOUND_DYLIB 8:LC_LOADFVMLIB; do
  mkexpath L L 1 "${k%%:*}"; verdict L L.app; unplaced L "${k#*:}, a load the graph does not follow"
  rm -rf "$T/run/L.app"
done
NA="a load the graph cannot place names a file with a non-ASCII byte, which case folding does not cover"
mkexpath A A 1 12; verdict A A.app; blinded A "non-ASCII load" Contents/Resources/addon.node "$NA"; rm -rf "$T/run/A.app"
mkexpath B B 1 16; verdict B B.app; blinded B "non-ASCII lazy load" Contents/Resources/addon.node "$NA"; rm -rf "$T/run/B.app"
mkexpath C C 1 13; verdict C C.app
blinded C "LSEnvironment" Contents/Info.plist "an Info.plist's LSEnvironment sets a DYLD_ variable, which the graph does not model"
rm -rf "$T/run/C.app"
mkexpath D D 1 14; verdict D D.app
blinded D "an XPC service's LSEnvironment" Contents/XPCServices/Svc.xpc/Contents/Info.plist \
  "an Info.plist's LSEnvironment sets a DYLD_ variable, which the graph does not model"
rm -rf "$T/run/D.app"
mkexpath K K 1 15; verdict K K.app; expath K "id-less"
floor_is K "id-less: e.node, which has no install id and is asked for by the name D's install id is, keeps its floor blocker" \
  K.app/Contents/Resources/e.node blocker
rm -rf "$T/run/K.app"
# An Info.plist is found as CFBundle finds it: through a link, or named info.plist. Each names the main executable,
# and its LSEnvironment is read; one that cannot be resolved turns demotion off.
mkexpath LK LK 1 17; verdict LK LK.app; expath LK "plist link: the main executable an Info.plist link names"
rm -rf "$T/run/LK.app"
mkexpath LE LE 1 17 1; verdict LE LE.app
blinded LE "plist link LSEnvironment" Contents/Info.plist \
  "an Info.plist's LSEnvironment sets a DYLD_ variable, which the graph does not model"
rm -rf "$T/run/LE.app"
mkexpath FK FK 1 18; verdict FK FK.app; expath FK "info.plist: the main executable info.plist names"
rm -rf "$T/run/FK.app"
mkexpath FE FE 1 18 1; verdict FE FE.app
blinded FE "info.plist LSEnvironment" Contents/info.plist \
  "an Info.plist's LSEnvironment sets a DYLD_ variable, which the graph does not model"
rm -rf "$T/run/FE.app"
mkexpath OL OL 1 19; verdict OL OL.app; exits OL "plist link leaving the input: exit 1" 1
matches OL "plist link leaving the input: an examined blocker at the link" \
  '^\{"address":"OL.app/Contents/Info.plist",.*"check":"examined",.*"severity":"blocker","subject":"info-plist: its link leaves the input"\}$'
blinded OL "plist link leaving the input" Contents/Info.plist "an Info.plist cannot be read for its LSEnvironment"
rm -rf "$T/run/OL.app"
# Every plist 10.9 may read for the bundle is read: Info-macos.plist beside Info.plist, which overrides it on 10.9.5.
mkexpath AG AG 1 21; verdict AG AG.app; expath AG "Info-macos.plist naming the same executable"
rm -rf "$T/run/AG.app"
mkexpath ME ME 1 21 1; verdict ME ME.app
blinded ME "Info-macos.plist LSEnvironment" Contents/Info-macos.plist \
  "an Info.plist's LSEnvironment sets a DYLD_ variable, which the graph does not model"
rm -rf "$T/run/ME.app"
mkexpath DX DX 1 20; verdict DX DX.app
blinded DX "plists naming different executables" Contents/Info.plist "Info.plist candidates name different executables"
rm -rf "$T/run/DX.app"
mkexpath N N 1 11; verdict N N.app
blinded N "dyld environment" Contents/MacOS/N \
  "an executable has an LC_DYLD_ENVIRONMENT, which the graph does not model"
rm -rf "$T/run/N.app"
# Other, which sorts before P, has an LC_RPATH of its own: the main executable is the one Info.plist names.
mkexpath P P 1 10; verdict P P.app
F=P.app/Contents/Frameworks
floor_is P "exec rpath: Dup1's libdup, which the addon loads by @rpath through the main executable's LC_RPATH, keeps its floor blocker" \
  "$F/Dup1/libdup.dylib" blocker
floor_is P "exec rpath: Dup2's libdup, of that file name, which only the runtime loads, is speculative" \
  "$F/Dup2/libdup.dylib" speculative
floor_is P "exec rpath: so is Decoy's Squirrel" "$F/Decoy.framework/Versions/A/Squirrel" speculative
counts P "exec rpath: only Dup2's libdup, Decoy's Squirrel and Rt cite it" '"electron_finding_at"' 3
counts P "exec rpath: no note that demotion was not applied" '"subject":"no blocker made speculative"' 0
rm -rf "$T/run/P.app"

# A broken zip or static archive inside the app cannot be loaded by dyld, so it does not turn demotion off.
mkexpath BZ BZ 1 0
printf 'PK\003\004bad' >"$T/run/BZ.app/Contents/Resources/broken.zip"
printf '!<arch>\nbad' >"$T/run/BZ.app/Contents/Resources/broken.a"
verdict BZ BZ.app
exits BZ "broken zip: exit 1" 1
matches BZ "broken zip: the broken zip itself is an examined blocker" \
  '^\{"address":"BZ.app/Contents/Resources/broken.zip",.*"check":"examined",.*"severity":"blocker"'
expath BZ "broken zip"
rm -rf "$T/run/BZ.app"

# ---- asar_platform: an unpacked entry the input lacks is a note when its prebuild directory names another
#      platform or arch, and a blocker for darwin-x64, a darwin build holding x64, or a path naming none ----
mkdir -p "$T/run/as"
e='{"size":4,"unpacked":true}'
mkasar "$T/run/as/app.asar" "{\"files\":{\"prebuilds\":{\"files\":{\"linux-x64\":{\"files\":{\"a.node\":$e}},\"win32-arm64\":{\"files\":{\"a.node\":$e}},\"darwin-arm64\":{\"files\":{\"a.node\":$e}},\"darwin-x64\":{\"files\":{\"a.node\":$e}},\"darwin-x64+arm64\":{\"files\":{\"a.node\":$e}},\"weird\":{\"files\":{\"a.node\":$e}}}}}}"
verdict asar as
P='as/app.asar!prebuilds'
for d in linux-x64 win32-arm64 darwin-arm64; do
  matches asar "asar_platform: $d is a note, saying the platform" \
    "^\\{\"address\":\"$P/$d/a.node\",.*\"check\":\"examined\",\"evidence\":\\{.*\"platform\":\"$d\".*\"severity\":\"note\""
done
for d in darwin-x64 'darwin-x64+arm64' weird; do
  de=$(printf '%s' "$d" | sed 's/+/\\+/g')
  matches asar "asar_platform: $d is a blocker" \
    "^\\{\"address\":\"$P/$de/a.node\",.*\"check\":\"examined\",.*\"severity\":\"blocker\",\"subject\":\"unpacked file missing\"\\}\$"
done
counts asar "asar_platform: three examined blockers" '"check":"examined",.*"severity":"blocker"' 3

echo "verdict_electron_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_electron_test.sh'
