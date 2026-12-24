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
"$CC" -mmacosx-version-min=12.0 -Wl,-fixup_chains -nodefaultlibs -o "$A/MacOS/R" "$T/build/rm.c" "$T/build/segs.c" \
  "$EF/Electron Framework" "$FW/Shared.framework/Versions/A/Shared" -rpath @executable_path/../Frameworks "$SYS" || exit 1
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
mkexpath() {  # APP EXEC OTHER ESCAPE: APP.app, its Info.plist naming CFBundleExecutable EXEC (none when empty), a
  # second executable Other when OTHER is 1; Electron Framework loads Squirrel (an @executable_path install name),
  # Decoy's Squirrel and Rt (@rpath), libfoo through its link, and a Squirrel nowhere in the app; Resources/addon.node
  # loads Squirrel, libfoo, a system Squirrel the app lacks; app.asar names an unpacked gone.node the app
  # lacks, which no image can load; when ESCAPE is 1, a library whose install name holds a
  # TAB; when ESCAPE is 2, the addon holds 100000 bytes more; when ESCAPE is 3, it loads libbar, a link leaving the app
  A="$T/run/$1.app/Contents"
  FW=$A/Frameworks
  EF="$FW/Electron Framework.framework/Versions/A"
  SQ=$FW/Squirrel.framework/Versions/A
  DC=$FW/Decoy.framework/Versions/A
  mkdir -p "$A/MacOS" "$A/Resources" "$EF" "$SQ" "$DC/Libraries" "$T/build/nw" "$T/build/gone" "$T/build/esc"
  [ -n "$2" ] && printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>' \
    '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">' \
    '<plist version="1.0"><dict><key>CFBundleExecutable</key><string>'"$2"'</string></dict></plist>' >"$A/Info.plist"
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
  printf 'int Squirrel(void);\nint Decoy(void);\nint Rt(void);\nint Foo(void);\nint Nw(void);\n' >"$T/build/xef.c"
  printf 'int ef(void) { return Squirrel() + Decoy() + Rt() + Foo() + Nw(); }\n' >>"$T/build/xef.c"
  "$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name '@rpath/Electron Framework.framework/Versions/A/Electron Framework' \
    -o "$EF/Electron Framework" "$T/build/xef.c" "$SQ/Squirrel" "$DC/Squirrel" "$DC/Libraries/Rt.dylib" \
    "$FW/libfoo.1.dylib" "$T/build/nw/Squirrel" "$SYS" || exit 1
  printf 'int ef(void);\nint main(void) { return ef(); }\n' >"$T/build/xm.c"
  "$CC" $VT_FF -nodefaultlibs -o "$A/MacOS/$1" "$T/build/xm.c" "$EF/Electron Framework" \
    -rpath @executable_path/../Frameworks "$SYS" || exit 1
  [ "$3" = 1 ] && { "$CC" $VT_FF -nodefaultlibs -o "$A/MacOS/Other" "$T/build/helper.c" "$SYS" || exit 1; }
  esc=; [ "$4" = 1 ] && esc=$T/build/esc/Escape.dylib
  [ "$4" = 3 ] && { lib "$T/build/esc/libbar.dylib" @executable_path/../Frameworks/libbar.dylib Bar
    esc=$T/build/esc/libbar.dylib; ln -s /nonexistent/libbar.dylib "$FW/libbar.dylib"; }
  printf 'int Squirrel(void);\nint Foo(void);\nint Gone(void);\nint addon(void) { return Squirrel() + Foo() + Gone(); }\n' \
    >"$T/build/addon.c"
  [ "$4" = 2 ] && printf 'char pad[100000] = { 1 };\n' >>"$T/build/addon.c"
  "$CC" -mmacosx-version-min=11.0 -nodefaultlibs -bundle -o "$A/Resources/addon.node" "$T/build/addon.c" \
    "$SQ/Squirrel" "$FW/libfoo.1.dylib" "$T/build/gone/Squirrel" $esc "$SYS" || exit 1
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
counts V "unreadable: nothing cites it" '"electron_finding_at"' 0
rm -rf "$T/run/V.app"
mkexpath Q '' 1 3; verdict Q Q.app
floor_is Q "unplaced link: a load that ends at a link whose own end cannot be placed keeps Rt's floor blocker" \
  "Q.app/Contents/Frameworks/Decoy.framework/Versions/A/Libraries/Rt.dylib" blocker
counts Q "unplaced link: nothing cites it" '"electron_finding_at"' 0
rm -rf "$T/run/Q.app"
# Every other member of U.app is under 90000 bytes, so the walk reads them all, Electron Framework among them.
mkexpath U U 1 2; verdict U --limits 8,1000000,90000,68719476736,1000 U.app; exits U "unread member: exit 1" 1
matches U "unread member: the addon is over the member size limit, so not examined" \
  '^\{"address":"U.app/Contents/Resources/addon.node",.*"check":"examined",.*"severity":"blocker","subject":"larger than the member size limit"'
counts U "unread member: it is the only member over the limit" '"check":"examined",.*"problem":"larger than the member size limit"' 1
floor_is U "unread member: Squirrel, which the unread addon could load, keeps its floor blocker" \
  "U.app/Contents/Frameworks/Squirrel.framework/Versions/A/Squirrel" blocker
counts U "unread member: nothing cites it" '"electron_finding_at"' 0
rm -rf "$T/run/U.app"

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
