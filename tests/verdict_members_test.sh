#!/bin/sh
# platform: host-agnostic -- drydock-verdict's checks of the other members: Info.plist (XML, and binary written by a
#   helper CMake builds against bplist.c), a bundle's executable link, nibs through drydock-resources
#   check on committed NIBArchive fixtures, Assets.car and Electron apps; nothing it builds is run but that helper
#   usage: verdict_members_test.sh   (DRYDOCK_VERDICT names the drydock-verdict to run, DRYDOCK_MKBPLIST the bplist writer)
# Report assertions are on the report's exact bytes: one finding per line.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
: "${DRYDOCK_MKBPLIST:?names the built bplist writer (CTest sets it)}"
V=$DRYDOCK_VERDICT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-members.XXXXXX") || exit 1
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
NIBS=$ROOT/tests/resources/fixtures/nib

# verdict NAME ARG...: run in $T/run, the report in $T/NAME.json; sets vrc.
verdict() {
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
has() {  # NAME LABEL FINDING: FINDING is one of NAME's findings, exactly
  if findings "$1" | grep -qxF -- "$3"; then ok "$2"; else bad "$2" "no finding $3; findings: $(findings "$1")"; fi
}
matches() {  # NAME LABEL PATTERN: some finding of NAME matches the extended regex PATTERN
  if findings "$1" | grep -qE -- "$3"; then ok "$2"; else bad "$2" "none matches $3; findings: $(findings "$1")"; fi
}
lacks() {  # NAME LABEL PATTERN: NAME has findings, and none matches the extended regex PATTERN
  if [ -z "$(findings "$1")" ]; then bad "$2" "no findings at all"
  elif findings "$1" | grep -qE -- "$3"; then bad "$2" "$(findings "$1" | grep -E -- "$3")"; else ok "$2"; fi
}
counts() {  # NAME LABEL PATTERN N: N of NAME's findings match the extended regex PATTERN
  got=$(findings "$1" | grep -cE -- "$3")
  [ "$got" = "$4" ] && ok "$2" || bad "$2" "$got match $3, wanted $4: $(findings "$1")"
}
exits() {  # NAME LABEL RC
  [ "$vrc" = "$3" ] && ok "$2" || bad "$2" "exit $vrc, wanted $3; stderr $(cat "$T/$1.err")"
}
NONE_KNOWN='{"kind":"none-known","lines":[],"provider":null,"speculative":false,"text":"the member could not be examined","tool":null}'
PLIST_REMEDY='{"kind":"none-known","lines":[],"provider":null,"speculative":false,"text":"set LSMinimumSystemVersion to 10.9 by hand: no Drydock statement edits Info.plist in this release","tool":null}'
# examined ADDRESS CHECK WHY: the examined blocker vd_not_examined writes
examined() {
  printf '{"address":"%s","alternatives":[],"check":"examined","evidence":{"check":"%s","why":"%s"},"lowered":false,"remedy":%s,"severity":"blocker","subject":"%s: %s"}' \
    "$1" "$2" "$3" "$NONE_KNOWN" "$2" "$3"
}
# xml_plist FILE BODY: an XML Info.plist, Apple's header, whose dict holds BODY
xml_plist() {
  mkdir -p "$(dirname "$1")"
  cat >"$1" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleIdentifier</key>
	<string>org.example.x</string>
$2
</dict>
</plist>
EOF
}
mkdir "$T/run" "$T/stage" "$T/build"

# A binary plist {KEY: VALUE}, written by bplist.c itself: DRYDOCK_MKBPLIST OUT KEY VALUE.
MKBPLIST=$DRYDOCK_MKBPLIST

# ---- plist_version_compare (Review Focus 5): compared as numbers, never as text ----
k=0
for form in xml binary; do
  for v in 10.10 11 10.9.5 10.9 ten; do
    k=$((k + 1))
    d=pv$k
    if [ $form = xml ]; then
      xml_plist "$T/run/$d/X.app/Contents/Info.plist" "	<key>LSMinimumSystemVersion</key>
	<string>$v</string>"
    else
      mkdir -p "$T/run/$d/X.app/Contents"
      "$MKBPLIST" "$T/run/$d/X.app/Contents/Info.plist" LSMinimumSystemVersion "$v" || exit 1
      [ "$(head -c 8 "$T/run/$d/X.app/Contents/Info.plist")" = bplist00 ] || { bad "plist_version_compare: $v binary" "not a bplist"; continue; }
    fi
    verdict $d $d
    a=$d/X.app/Contents/Info.plist
    case $v in
      10.10|11)
        exits $d "plist_version_compare: $form $v blocks" 1
        has $d "plist_version_compare: $form $v, the blocker" "{\"address\":\"$a\",\"alternatives\":[],\"check\":\"info-plist\",\"evidence\":{\"value\":\"$v\"},\"lowered\":false,\"remedy\":$PLIST_REMEDY,\"severity\":\"blocker\",\"subject\":\"LSMinimumSystemVersion $v\"}";;
      ten)
        exits $d "plist_version_compare: $form $v blocks" 1
        has $d "plist_version_compare: $form $v is not examined" "$(examined "$a" info-plist "LSMinimumSystemVersion is not a version")";;
      *)
        exits $d "plist_version_compare: $form $v is ready to try" 0
        lacks $d "plist_version_compare: $form $v, no finding at the plist" "\"address\":\"$a\"";;
    esac
  done
done
lacks pv3 "plist_version_compare: a checked Info.plist is out of the out-of-scope count" '"plist":"'

# ---- plist_by_arch: 10.9.5's LaunchServices launched a thin x86_64 app whatever its x86_64 entry said ----
xml_plist "$T/run/ba1/X.app/Contents/Info.plist" '	<key>LSMinimumSystemVersionByArchitecture</key>
	<dict><key>x86_64</key><string>10.12</string><key>arm64</key><string>11.0</string></dict>'
verdict ba1 ba1
exits ba1 "plist_by_arch: an x86_64 entry of 10.12 does not block" 0
has ba1 "plist_by_arch: it is a note naming x86_64 10.12" '{"address":"ba1/X.app/Contents/Info.plist","alternatives":[],"check":"info-plist","evidence":{"value":"10.12"},"lowered":false,"remedy":null,"severity":"note","subject":"LSMinimumSystemVersionByArchitecture x86_64 10.12"}'
counts ba1 "plist_by_arch: one finding at the plist, none for arm64" '"address":"ba1/X.app/Contents/Info.plist"' 1
xml_plist "$T/run/ba2/X.app/Contents/Info.plist" '	<key>LSMinimumSystemVersionByArchitecture</key>
	<dict><key>arm64</key><string>11.0</string></dict>'
verdict ba2 ba2
exits ba2 "plist_by_arch: arm64 alone is ready to try" 0
lacks ba2 "plist_by_arch: arm64 alone, no finding at the plist" '"address":"ba2/X.app/Contents/Info.plist"'
xml_plist "$T/run/ba3/X.app/Contents/Info.plist" '	<key>LSMinimumSystemVersionByArchitecture</key>
	<dict><key>x86_64</key><integer>11</integer></dict>'
verdict ba3 ba3
exits ba3 "plist_by_arch: a value that is not a dictionary of strings does not block" 0
has ba3 "plist_by_arch: it is a note" '{"address":"ba3/X.app/Contents/Info.plist","alternatives":[],"check":"info-plist","evidence":{},"lowered":false,"remedy":null,"severity":"note","subject":"LSMinimumSystemVersionByArchitecture is not a dictionary of strings"}'

# ---- plist_forms: the last of a key twice wins, as CoreFoundation's; ASCII plists; malformed ones are examined ----
xml_plist "$T/run/dup/X.app/Contents/Info.plist" '	<key>LSMinimumSystemVersion</key><string>10.9</string>
	<key>LSMinimumSystemVersion</key><string>10.&#x31;0</string>'
verdict dup dup
has dup "plist_forms: a key twice, the last judged, its character reference decoded" "{\"address\":\"dup/X.app/Contents/Info.plist\",\"alternatives\":[],\"check\":\"info-plist\",\"evidence\":{\"value\":\"10.10\"},\"lowered\":false,\"remedy\":$PLIST_REMEDY,\"severity\":\"blocker\",\"subject\":\"LSMinimumSystemVersion 10.10\"}"
mkdir -p "$T/run/asc/X.app/Contents"
printf '{ CFBundleIdentifier = org.example.x; LSMinimumSystemVersion = "10.11"; }\n' >"$T/run/asc/X.app/Contents/Info.plist"
verdict asc asc
matches asc "plist_forms: an ASCII plist is read" '"check":"info-plist".*"subject":"LSMinimumSystemVersion 10.11"'
xml_plist "$T/run/num/X.app/Contents/Info.plist" '	<key>LSMinimumSystemVersion</key><integer>11</integer>'
verdict num num
has num "plist_forms: a version that is not a string is not examined" "$(examined num/X.app/Contents/Info.plist info-plist "LSMinimumSystemVersion is not a string")"
mkdir -p "$T/run/mal/A.app/Contents" "$T/run/mal/B.app/Contents" "$T/run/mal/C.app/Contents"
printf '<?xml version="1.0"?><plist><dict><key>LSMinimumSystemVersion</key><string>10.10</string>' >"$T/run/mal/A.app/Contents/Info.plist"
head -c 20 "$T/run/pv6/X.app/Contents/Info.plist" >"$T/run/mal/B.app/Contents/Info.plist"
printf '<plist><array/></plist>' >"$T/run/mal/C.app/Contents/Info.plist"
verdict mal mal
exits mal "plist_forms: malformed plists block" 1
matches mal "plist_forms: a truncated XML plist is examined, at its address" '^\{"address":"mal/A.app/Contents/Info.plist","alternatives":\[\],"check":"examined","evidence":\{"check":"info-plist","why":"malformed-xml-plist: an element never closed at [0-9]+"\}'
matches mal "plist_forms: a truncated binary plist is examined" '^\{"address":"mal/B.app/Contents/Info.plist","alternatives":\[\],"check":"examined","evidence":\{"check":"info-plist","why":"malformed-bplist: '
has mal "plist_forms: a plist that is not a dictionary is examined" "$(examined mal/C.app/Contents/Info.plist info-plist "the property list is not a dictionary")"

# ---- plist_as_cfbundle: an Info.plist that is a link is read where the link ends, and info.plist is read as
#      Info.plist; one that cannot be resolved or read is examined. 10.9.5's LaunchServices refused (-10825) a bundle
#      whose Info.plist, a link or named info.plist, said 10.15, and launched it when the link's plist said 10.9 ----
mkdir -p "$T/run/pl/L.app/Contents/Resources" "$T/run/pl9/L.app/Contents/Resources"
xml_plist "$T/run/pl/L.app/Contents/Resources/app-info.plist" '	<key>LSMinimumSystemVersion</key><string>10.15</string>'
ln -s Resources/app-info.plist "$T/run/pl/L.app/Contents/Info.plist"
verdict pl pl
exits pl "plist_as_cfbundle: an Info.plist link to a plist at 10.15 blocks" 1
has pl "plist_as_cfbundle: the blocker is at the link, naming the plist it ends at" "{\"address\":\"pl/L.app/Contents/Info.plist\",\"alternatives\":[],\"check\":\"info-plist\",\"evidence\":{\"target\":\"pl/L.app/Contents/Resources/app-info.plist\",\"value\":\"10.15\"},\"lowered\":false,\"remedy\":$PLIST_REMEDY,\"severity\":\"blocker\",\"subject\":\"LSMinimumSystemVersion 10.15\"}"
xml_plist "$T/run/pl9/L.app/Contents/Resources/app-info.plist" '	<key>LSMinimumSystemVersion</key><string>10.9</string>'
ln -s Resources/app-info.plist "$T/run/pl9/L.app/Contents/Info.plist"
verdict pl9 pl9
exits pl9 "plist_as_cfbundle: control, the same link to a plist at 10.9 is ready to try" 0
lacks pl9 "plist_as_cfbundle: control, no finding at the link" '"address":"pl9/L.app/Contents/Info.plist"'
xml_plist "$T/run/plf/F.app/Contents/info.plist" '	<key>LSMinimumSystemVersion</key><string>10.15</string>'
verdict plf plf
exits plf "plist_as_cfbundle: info.plist at 10.15 blocks" 1
has plf "plist_as_cfbundle: the blocker is at info.plist" "{\"address\":\"plf/F.app/Contents/info.plist\",\"alternatives\":[],\"check\":\"info-plist\",\"evidence\":{\"value\":\"10.15\"},\"lowered\":false,\"remedy\":$PLIST_REMEDY,\"severity\":\"blocker\",\"subject\":\"LSMinimumSystemVersion 10.15\"}"
lacks plf "plist_as_cfbundle: a checked info.plist is out of the out-of-scope count" '"plist":"'
mkdir -p "$T/run/plb/O.app/Contents" "$T/run/plb/C.app/Contents" "$T/run/plb/N.app/Contents/Resources"
ln -s ../../../nowhere.plist "$T/run/plb/O.app/Contents/Info.plist"
ln -s Info.plist "$T/run/plb/C.app/Contents/Info.plist"
xml_plist "$T/run/plb/N.app/Contents/Resources/meta" '	<key>LSMinimumSystemVersion</key><string>10.9</string>'
ln -s Resources/meta "$T/run/plb/N.app/Contents/Info.plist"
verdict plb plb
exits plb "plist_as_cfbundle: Info.plist links that cannot be resolved or read block" 1
has plb "plist_as_cfbundle: a link leaving the input is examined" "$(examined plb/O.app/Contents/Info.plist info-plist "its link leaves the input")"
has plb "plist_as_cfbundle: a link cycle is examined" "$(examined plb/C.app/Contents/Info.plist info-plist "its link is a cycle")"
has plb "plist_as_cfbundle: a link to a file not read as a property list is examined" "$(examined plb/N.app/Contents/Info.plist info-plist "its link ends at a member not read as a property list")"
for a in O C N; do
  counts plb "plist_as_cfbundle: $a.app's link has that blocker alone, no note beside it" "\"address\":\"plb/$a.app/Contents/Info.plist\"" 1
done

# ---- plist_candidates: every plist 10.9 may read for a bundle is judged, and any one that blocks, blocks. On 10.9.5,
#      `open -W` refused (-10825) an app whose Info.plist said 10.9 and Info-macos.plist 10.15, and launched one whose
#      Info-macosx.plist said 10.15, which is not judged; a zip's info.plist, extracted after its Info.plist, replaced
#      it on HFS+ ----
xml_plist "$T/run/cm/M.app/Contents/Info.plist" '	<key>LSMinimumSystemVersion</key><string>10.9</string>'
xml_plist "$T/run/cm/M.app/Contents/Info-macos.plist" '	<key>LSMinimumSystemVersion</key><string>10.15</string>'
verdict cm cm
exits cm "plist_candidates: Info-macos.plist at 10.15 beside Info.plist at 10.9 blocks" 1
has cm "plist_candidates: the blocker is at Info-macos.plist" "{\"address\":\"cm/M.app/Contents/Info-macos.plist\",\"alternatives\":[],\"check\":\"info-plist\",\"evidence\":{\"value\":\"10.15\"},\"lowered\":false,\"remedy\":$PLIST_REMEDY,\"severity\":\"blocker\",\"subject\":\"LSMinimumSystemVersion 10.15\"}"
xml_plist "$T/run/cx/M.app/Contents/Info.plist" '	<key>LSMinimumSystemVersion</key><string>10.9</string>'
xml_plist "$T/run/cx/M.app/Contents/Info-macosx.plist" '	<key>LSMinimumSystemVersion</key><string>10.15</string>'
verdict cx cx
exits cx "plist_candidates: control, Info-macosx.plist, which 10.9.5 ignored, is not judged" 0
# zle32 N: N as four little-endian bytes; zle16 N: two
zle16() { printf "\\$(printf %03o $(($1 & 255)))\\$(printf %03o $(($1 >> 8 & 255)))"; }
zle32() { zle16 $(($1 & 65535)); zle16 $(($1 >> 16 & 65535)); }
# zip_stored OUT NAME FILE...: a zip of each FILE stored as NAME, in that order; each CRC-32 is gzip's trailer's
zip_stored() {
  out=$1; shift
  : >"$out"; : >"$out.cd"; nz=0
  while [ $# -ge 2 ]; do
    zsz=$(wc -c <"$2" | tr -d ' '); off=$(wc -c <"$out" | tr -d ' ')
    gzip -9nc "$2" | tail -c 8 | head -c 4 >"$out.crc"
    { zle32 67324752; zle16 20; zle16 0; zle16 0; zle16 0; zle16 33; cat "$out.crc"; zle32 "$zsz"; zle32 "$zsz"
      zle16 ${#1}; zle16 0; printf '%s' "$1"; cat "$2"; } >>"$out"
    { zle32 33639248; zle16 798; zle16 20; zle16 0; zle16 0; zle16 0; zle16 33; cat "$out.crc"; zle32 "$zsz"
      zle32 "$zsz"; zle16 ${#1}; zle16 0; zle16 0; zle16 0; zle16 0; zle32 2175008768; zle32 "$off"
      printf '%s' "$1"; } >>"$out.cd"
    nz=$((nz + 1)); shift 2
  done
  cdoff=$(wc -c <"$out" | tr -d ' '); cdsz=$(wc -c <"$out.cd" | tr -d ' ')
  { cat "$out.cd"; zle32 101010256; zle16 0; zle16 0; zle16 $nz; zle16 $nz; zle32 "$cdsz"; zle32 "$cdoff"; zle16 0; } >>"$out"
  rm -f "$out.cd" "$out.crc"
}
xml_plist "$T/build/p9" '	<key>LSMinimumSystemVersion</key><string>10.9</string>'
xml_plist "$T/build/p15" '	<key>LSMinimumSystemVersion</key><string>10.15</string>'
zip_stored "$T/run/cz.zip" Z.app/Contents/Info.plist "$T/build/p9" Z.app/Contents/info.plist "$T/build/p15"
verdict cz cz.zip
exits cz "plist_candidates: a zip's info.plist at 10.15 beside its Info.plist at 10.9 blocks" 1
has cz "plist_candidates: the blocker is at info.plist" "{\"address\":\"cz.zip!Z.app/Contents/info.plist\",\"alternatives\":[],\"check\":\"info-plist\",\"evidence\":{\"value\":\"10.15\"},\"lowered\":false,\"remedy\":$PLIST_REMEDY,\"severity\":\"blocker\",\"subject\":\"LSMinimumSystemVersion 10.15\"}"
zip_stored "$T/run/cz9.zip" Z.app/Contents/Info.plist "$T/build/p9" Z.app/Contents/info.plist "$T/build/p9"
verdict cz9 cz9.zip
exits cz9 "plist_candidates: control, the same zip with both at 10.9 is ready to try, so the zip is read" 0
lacks cz9 "plist_candidates: control, no examined finding in it" '"check":"examined"'

# ---- bundle_exec_link: a bundle's executable that is a link out of the input, or a cycle, blocks ----
for kind in leaves cycle; do
  mkdir -p "$T/run/$kind/E.app/Contents/MacOS"
  xml_plist "$T/run/$kind/E.app/Contents/Info.plist" '	<key>CFBundleExecutable</key><string>E</string>'
  if [ $kind = leaves ]; then ln -s ../../../outside "$T/run/$kind/E.app/Contents/MacOS/E"; problem="link leaves the input"
  else ln -s E "$T/run/$kind/E.app/Contents/MacOS/E"; problem="link cycle"; fi
  (cd "$T/run/$kind" && TMPDIR=$T/stage "$V" $TABLES $REFS --report "$T/bel-$kind.json" E.app) >"$T/bel-$kind.out" 2>"$T/bel-$kind.err"
  vrc=$?
  exits bel-$kind "bundle_exec_link: $problem, exit 1" 1
  has bel-$kind "bundle_exec_link: $problem is an examined blocker at the link" "{\"address\":\"E.app/Contents/MacOS/E\",\"alternatives\":[],\"check\":\"examined\",\"evidence\":{\"problem\":\"$problem\"},\"lowered\":false,\"remedy\":$NONE_KNOWN,\"severity\":\"blocker\",\"subject\":\"the bundle's executable\"}"
  counts bel-$kind "bundle_exec_link: $problem, no note beside it" '"address":"E.app/Contents/MacOS/E"' 1
done
mkdir -p "$T/run/other/E.app/Contents/MacOS"
xml_plist "$T/run/other/E.app/Contents/Info.plist" '	<key>CFBundleExecutable</key><string>E</string>'
ln -s ../../../../outside "$T/run/other/E.app/Contents/MacOS/Helper"
verdict other other
has other "bundle_exec_link: a link that is not the executable stays a note" '{"address":"other/E.app/Contents/MacOS/Helper","alternatives":[],"check":"examined","evidence":{"kind":"link","problem":"link leaves the input"},"lowered":false,"remedy":null,"severity":"note","subject":"link leaves the input"}'

# ---- nibarchive: drydock-resources check, run in a child, each finding at its nib ----
mkdir -p "$T/run/X.app/Contents/Resources/Base.lproj" "$T/run/X.app/Contents/Resources/K.nib"
cp "$NIBS/values.nib" "$T/run/X.app/Contents/Resources/Base.lproj/M.nib"
cp "$NIBS/values.nib" "$T/run/X.app/Contents/Resources/K.nib/keyedobjects.nib"
M=X.app/Contents/Resources/Base.lproj/M.nib
verdict nib X.app
exits nib "nibarchive: exit 1" 1
has nib "nibarchive: the NIBArchive blocker, remedy drydock-resources convert" "{\"address\":\"$M\",\"alternatives\":[],\"check\":\"nibs\",\"evidence\":{\"severity\":\"will-adapt\"},\"lowered\":false,\"remedy\":{\"kind\":\"tool\",\"lines\":[],\"provider\":null,\"speculative\":false,\"text\":\"drydock-resources convert rewrites it as a keyed archive 10.9 reads\",\"tool\":\"drydock-resources convert\"},\"severity\":\"blocker\",\"subject\":\"nibarchive-format NIBArchive\"}"
has nib "nibarchive: an ordinary finding, remedy none-known" "{\"address\":\"$M\",\"alternatives\":[],\"check\":\"nibs\",\"evidence\":{\"severity\":\"finding\"},\"lowered\":false,\"remedy\":{\"kind\":\"none-known\",\"lines\":[],\"provider\":null,\"speculative\":false,\"text\":\"drydock-resources cannot adapt this for 10.9\",\"tool\":null},\"severity\":\"blocker\",\"subject\":\"unknown-key NSChildControllerCreationSelectorName\"}"
matches nib "nibarchive: a nib directory's keyedobjects.nib, at its address" '^\{"address":"X.app/Contents/Resources/K.nib/keyedobjects.nib","alternatives":\[\],"check":"nibs",'
lacks nib "nibarchive: nibs are out of the out-of-scope count" '"nib":"'
mkdir -p "$T/run/X.app/Contents/Resources/S.storyboardc"
cp "$NIBS/Main.storyboardc/"* "$T/run/X.app/Contents/Resources/S.storyboardc/"
verdict sb X.app
has sb "storyboard: a .storyboardc blocks, at its own address" '{"address":"X.app/Contents/Resources/S.storyboardc","alternatives":[],"check":"nibs","evidence":{"severity":"finding"},"lowered":false,"remedy":{"kind":"none-known","lines":[],"provider":null,"speculative":false,"text":"drydock-resources cannot adapt this for 10.9","tool":null},"severity":"blocker","subject":"storyboard NSStoryboard"}'
matches sb "storyboard: its nibs' findings are speculative, citing it: 10.9 loads none of them" '^\{"address":"X.app/Contents/Resources/S.storyboardc/DDFixtureScene.nib","alternatives":\[\],"check":"nibs","evidence":\{"severity":"will-adapt","storyboard_finding_at":"X.app/Contents/Resources/S.storyboardc"\},"lowered":false,"remedy":\{"kind":"tool".*"severity":"speculative","subject":"nibarchive-format NIBArchive"\}$'
counts sb "storyboard: no blocker inside it" '"address":"X.app/Contents/Resources/S.storyboardc/.*"severity":"blocker"' 0
rm -rf "$T/run/X.app"

mkdir -p "$T/run/badnib/Y.app/Contents/Resources" "$T/run/badnib/Z.app/Contents/Resources"
printf 'NIBArchive\001\000\000' >"$T/run/badnib/Y.app/Contents/Resources/Bad.nib"
cp "$NIBS/values.nib" "$T/run/badnib/Y.app/Contents/Resources/Good.nib"
verdict badnib badnib
exits badnib "malformed_nib: exit 1" 1
has badnib "malformed_nib: drydock-resources exits 4, so the bad nib is examined" "$(examined badnib/Y.app/Contents/Resources/Bad.nib nibs "drydock-resources could not read every nib")"
has badnib "malformed_nib: and so is every nib checked with it" "$(examined badnib/Y.app/Contents/Resources/Good.nib nibs "drydock-resources could not read every nib")"

mkdir -p "$T/run/norefs/X.app/Contents/Resources"
cp "$NIBS/values.nib" "$T/run/norefs/X.app/Contents/Resources/M.nib"
(cd "$T/run" && TMPDIR=$T/stage "$V" $TABLES --references "$T/none" --resource-references "$T/none" norefs) >"$T/norefs.out" 2>"$T/norefs.err"
vrc=$?
exits norefs "no_references: nibs with no reference set to read cannot be measured" 4
grep -qF 'cannot check the nibs' "$T/norefs.err" && ok "no_references: said on stderr" || bad "no_references: stderr" "$(cat "$T/norefs.err")"

# ---- assets: Assets.car is a note, never a blocker ----
mkdir -p "$T/run/as/X.app/Contents/Resources"
printf 'BOMStore\377\377\377\377 truncated' >"$T/run/as/X.app/Contents/Resources/Assets.car"
verdict as as
exits as "assets: exit 0" 0
has as "assets: a note at Assets.car" '{"address":"as/X.app/Contents/Resources/Assets.car","alternatives":[],"check":"assets-car","evidence":{},"lowered":false,"remedy":null,"severity":"note","subject":"not checked: no check exists yet"}'
lacks as "assets: Assets.car is out of the out-of-scope count" '"car":"'

# ---- electron_dir: one blocker at the bundle, the runtime's images counted in one note, not judged ----
# le32 N: N as four little-endian bytes
le32() { printf "\\$(printf %03o $(($1 & 255)))\\$(printf %03o $(($1 >> 8 & 255)))\\$(printf %03o $(($1 >> 16 & 255)))\\$(printf %03o $(($1 >> 24 & 255)))"; }
mkasar() {  # FILE: an ASAR holding main.js
  j='{"files":{"main.js":{"size":3,"offset":"0"}}}'
  pad=$(( (4 - (${#j} + 4) % 4) % 4 ))
  { le32 4; le32 $((${#j} + 8 + pad)); le32 $((${#j} + 4 + pad)); le32 ${#j}; printf '%s' "$j"
    [ $pad -gt 0 ] && head -c $pad /dev/zero; printf 'x;\n'; } >"$1"
}
F="$T/run/E.app/Contents/Frameworks/Electron Framework.framework/Versions/A"
mkdir -p "$F" "$T/run/E.app/Contents/Resources" "$T/run/E.app/Contents/Frameworks/E Helper (GPU).app/Contents/MacOS" \
  "$T/run/E.app/Contents/Resources/app.asar.unpacked"
printf 'int f(void) { return 0; }\n' >"$T/build/f.c"
"$CC" -mmacosx-version-min=11.0 -nodefaultlibs -dynamiclib -install_name @rpath/x -o "$F/Electron Framework" "$T/build/f.c" || exit 1
cp "$F/Electron Framework" "$T/run/E.app/Contents/Frameworks/E Helper (GPU).app/Contents/MacOS/E Helper (GPU)"
cp "$F/Electron Framework" "$T/run/E.app/Contents/Resources/app.asar.unpacked/addon.node"
xml_plist "$F/Resources/Info.plist" '	<key>LSMinimumSystemVersion</key><string>11.0</string>'
mkasar "$T/run/E.app/Contents/Resources/app.asar"
verdict electron E.app
exits electron "electron_dir: exit 1" 1
has electron "electron_dir: one blocker at the bundle" '{"address":"E.app","alternatives":[],"check":"electron","evidence":{"found":["E.app/Contents/Frameworks/Electron Framework.framework","E.app/Contents/Resources/app.asar"]},"lowered":false,"remedy":{"kind":"none-known","lines":[],"provider":null,"speculative":false,"text":"convert with drydock-electron convert, which does not exist yet (phase 7)","tool":null},"severity":"blocker","subject":"Electron app"}'
counts electron "electron_dir: exactly one electron blocker" '"check":"electron".*"severity":"blocker"' 1
has electron "electron_dir: the runtime's members counted in one note" '{"address":"E.app","alternatives":[],"check":"electron","evidence":{"images":"2","resources":"1"},"lowered":false,"remedy":null,"severity":"note","subject":"the Electron runtime, not judged member by member"}'
lacks electron "electron_dir: no finding inside the framework or a helper" '"address":"E.app/Contents/Frameworks/'
matches electron "electron_dir: a native addon is judged as usual" '"address":"E.app/Contents/Resources/app.asar.unpacked/addon.node","alternatives":\[\],"check":"floor"'
F2="$T/run/H.app/Contents/Frameworks/H Helper.app/Contents/MacOS"
mkdir -p "$F2"
cp "$F/Electron Framework" "$F2/H Helper"
verdict helper H.app
matches helper "electron_dir: without Electron, a * Helper*.app is judged as usual" '"address":"H.app/Contents/Frameworks/H Helper.app/Contents/MacOS/H Helper","alternatives":\[\],"check":"floor"'
lacks helper "electron_dir: and is no Electron app" '"check":"electron"'
# A main executable that loads the runtime, which loads a system library the floor lacks: the load resolves, and
# the runtime is still not judged, through the loads graph nor by any check over it.
M="$T/run/M.app/Contents"
MF="$M/Frameworks/Electron Framework.framework/Versions/A"
mkdir -p "$MF" "$M/MacOS" "$M/Resources"
vt_system "$T/build/sys" || exit 1
printf 'void *MTLCreateSystemDefaultDevice(void) { return 0; }\n' >"$T/build/metal.c"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name /System/Library/Frameworks/Metal.framework/Versions/A/Metal \
  -o "$T/build/Metal" "$T/build/metal.c" "$T/build/sys/libSystem.B.dylib" || exit 1
printf 'void *MTLCreateSystemDefaultDevice(void);\nint ef(void) { return MTLCreateSystemDefaultDevice() != 0; }\n' \
  >"$T/build/ef.c"
"$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name '@rpath/Electron Framework.framework/Electron Framework' \
  -o "$MF/Electron Framework" "$T/build/ef.c" "$T/build/Metal" "$T/build/sys/libSystem.B.dylib" || exit 1
ln -s A "$M/Frameworks/Electron Framework.framework/Versions/Current"
ln -s "Versions/Current/Electron Framework" "$M/Frameworks/Electron Framework.framework/Electron Framework"
printf 'int ef(void);\nint main(void) { return ef(); }\n' >"$T/build/m.c"
"$CC" $VT_FF -nodefaultlibs -o "$M/MacOS/M" "$T/build/m.c" "$MF/Electron Framework" \
  -rpath @executable_path/../Frameworks "$T/build/sys/libSystem.B.dylib" || exit 1
mkasar "$M/Resources/app.asar"
verdict electron_main M.app
exits electron_main "electron_dir: with a main executable, exit 1" 1
counts electron_main "electron_dir: with a main executable, exactly one blocker, the Electron one" '"severity":"blocker"' 1
counts electron_main "electron_dir: with a main executable, that blocker is electron's" \
  '"check":"electron".*"severity":"blocker"' 1
lacks electron_main "electron_dir: no finding inside the runtime it loads" '"address":"M.app/Contents/Frameworks/'
lacks electron_main "electron_dir: no loads, symbol or runtime finding" \
  '"check":"(loads|symbol|weak-defs|cxx-runtimes|swift-runtime)".*"severity":"(blocker|speculative)"'
lacks electron_main "electron_dir: the main executable's load of the runtime is not missing" \
  '"address":"M.app/Contents/MacOS/M".*"check":"(loads|examined)"'
if grep -F 'M.app/Contents/Frameworks/' "$T/electron_main.out" >/dev/null; then
  bad "electron_dir: no draft recipe line under the runtime" "$(cat "$T/electron_main.out")"
elif grep -F 'M.app' "$T/electron_main.out" >/dev/null; then ok "electron_dir: no draft recipe line under the runtime"
else bad "electron_dir: no draft recipe line under the runtime" "no summary: $(cat "$T/electron_main.out")"; fi
verdict electron_full --depth full M.app
counts electron_full "electron_dir: at full depth, exactly one blocker, the Electron one" '"severity":"blocker"' 1
lacks electron_full "electron_dir: at full depth, no finding inside the runtime" '"address":"M.app/Contents/Frameworks/'

# ---- no_report_leak: no host path, no stage file name, in any report or summary here ----
STAGED='(^|[^0-9A-Za-z_])([mfbd][0-9]+h?|res-[0-9]+)([^0-9A-Za-z_]|$)'   # a staged file's or the nib tree's name
leaky() {  # FILE: each kind of leak in it, a line each
  grep -qF -e "$T" "$1" && echo "$1: \$T"
  grep -qF -e /private/ "$1" && echo "$1: /private/"
  grep -qF -e /var/folders "$1" && echo "$1: /var/folders"
  grep -qE "$STAGED" "$1" && echo "$1: a stage name"
}
printf '%s\n' "{\"x\":\"$T/a\"}" '{"x":"/private/tmp"}' '{"x":"/var/folders/z"}' '{"x":"d3.nib/f12.nib"}' >"$T/seeded"
[ "$(leaky "$T/seeded" | wc -l | tr -d ' ')" = 4 ] && ok "no_report_leak: the sweep finds each kind in a seeded file" \
  || bad "no_report_leak: positive control" "$(leaky "$T/seeded")"
rm -f "$T/seeded"
leaks=$(for f in "$T"/*.json "$T"/*.out; do leaky "$f"; done)
[ "$(ls "$T"/*.json | wc -l)" -gt 20 ] && [ -z "$leaks" ] && ok "no_report_leak: $(ls "$T"/*.json | wc -l | tr -d ' ') reports and summaries" \
  || bad "no_report_leak" "$leaks"
[ -z "$(ls -A "$T/stage")" ] && ok "every run removed its stage" || bad "stage left behind" "$(ls -AR "$T/stage")"

echo "verdict_members_test: $fails failure(s)"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: verdict_members_test.sh'
