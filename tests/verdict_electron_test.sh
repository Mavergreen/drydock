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
