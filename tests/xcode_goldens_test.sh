#!/bin/sh
# platform: host-agnostic -- reads the committed fixtures under tests/xcode/fixtures and lays them out in a temp dir
# spec: every fixture holds what the Xcode project reader's tests read, as scripts/xcode-goldens.sh recorded it on 10.9:
#   project.xcodeproj/project.pbxproj; skeleton.txt (relative paths, a directory ending in /); targets.txt (the
#   targets in export order, empty only for a fixture listed in NO_TARGETS); exit.export and exit.inputs (each
#   tool's exit status, one integer and a newline); golden.export.txt (mulle-xcode-to-cmake's stdout, empty when
#   it printed nothing, recorded on failure too); golden.inputs.json (the file mavericks-xcode-inputs wrote, ABSENT
#   when it wrote none, as on each of its refusals); and either golden.plist.txt (Foundation's reading, as
#   scripts/plist-canon.py writes it) or, where plutil cannot parse the project, exit.plist with plutil's status.
#   TOOLS names the two tools' sources the goldens came from. No golden holds a host path.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
FX=$HERE/xcode/fixtures
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-goldens.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }
. "$HERE/xcode/lib/skeleton.sh"
NO_TARGETS='mulle-no-target-named'

is_status() {  # FILE: one integer and a newline
  [ -f "$1" ] && [ "$(wc -l <"$1" | tr -d ' ')" = 1 ] && grep -qxE '[0-9]+' "$1"
}
problems() {  # ROOT: what each fixture under ROOT lacks, one line each, naming the fixture and the file
  [ -f "$1/TOOLS" ] || echo "TOOLS: missing"
  if [ -f "$1/TOOLS" ]; then
    [ "$(wc -l <"$1/TOOLS" | tr -d ' ')" = 2 ] &&
      grep -qxE 'mulle-xcode-to-cmake DIGEST=[0-9a-f]{40}' "$1/TOOLS" &&
      grep -qxE 'xcode-project-inputs\.m SHA256=[0-9a-f]{64}' "$1/TOOLS" || echo "TOOLS: not the two tool lines"
  fi
  for d in "$1"/*/; do
    n=$(basename "$d")
    for f in project.xcodeproj/project.pbxproj skeleton.txt targets.txt golden.export.txt exit.export exit.inputs; do
      [ -f "$d/$f" ] || echo "$n: missing $f"
    done
    for f in exit.export exit.inputs exit.plist; do
      [ ! -e "$d/$f" ] || is_status "$d/$f" || echo "$n: $f is not one exit status"
    done
    if is_status "$d/exit.inputs" && [ "$(cat "$d/exit.inputs")" = 0 ]; then
      [ -f "$d/golden.inputs.json" ] || echo "$n: missing golden.inputs.json, though mavericks-xcode-inputs exited 0"
    fi
    if [ -e "$d/exit.plist" ]; then
      [ "$(cat "$d/exit.plist")" != 0 ] || echo "$n: exit.plist says plutil succeeded"
      [ ! -e "$d/golden.plist.txt" ] || echo "$n: both golden.plist.txt and exit.plist"
    else
      [ -f "$d/golden.plist.txt" ] || echo "$n: missing golden.plist.txt (or exit.plist)"
    fi
    case " $NO_TARGETS " in
      *" $n "*) [ ! -s "$d/targets.txt" ] || echo "$n: targets.txt is listed as empty but is not" ;;
      *) [ -s "$d/targets.txt" ] || echo "$n: targets.txt is empty" ;;
    esac
    [ ! -f "$d/skeleton.txt" ] || awk -v n="$n" '
      $0 == "" || /^\// || /(^|\/)\.\.(\/|$)/ { print n ": skeleton.txt line " NR " is not a relative path without ..: " $0 }' "$d/skeleton.txt"
    for f in golden.export.txt golden.inputs.json; do
      [ ! -f "$d/$f" ] || ! grep -qE '/(private|tmp|Users|var/folders)/' "$d/$f" || echo "$n: $f holds a host path"
    done
  done
}

problems "$FX" >"$T/said"
count=$(ls -d "$FX"/*/ 2>/dev/null | wc -l | tr -d ' ')
[ "$count" -gt 0 ] && pass "there are $count fixtures" || flunk "no fixtures under $FX"
[ ! -s "$T/said" ] && pass "every fixture holds its files and goldens" || flunk "fixtures lack: $(cat "$T/said")"

# Positive controls: the check names what a scratch copy lacks.
cp -R "$FX" "$T/copy"
rm "$T/copy/mulle-lone-target/golden.export.txt"
printf '1\n2\n' >"$T/copy/mulle-two-targets/exit.inputs"
echo /abs/path >>"$T/copy/mulle-nested-groups/skeleton.txt"
problems "$T/copy" >"$T/said"
for want in 'mulle-lone-target: missing golden.export.txt' 'mulle-two-targets: exit.inputs is not one exit status' \
  'mulle-nested-groups: skeleton.txt line'; do
  grep -qF "$want" "$T/said" && pass "the check names '$want'" || flunk "the check misses '$want'; it said: $(cat "$T/said")"
done
[ "$(wc -l <"$T/said" | tr -d ' ')" = 3 ] && pass "and names nothing else" || flunk "it said more: $(cat "$T/said")"

# Every skeleton lays out, and lay_skeleton refuses a path that leaves its destination.
laid=0
for d in "$FX"/*/; do
  n=$(basename "$d")
  if lay_skeleton "$d" "$T/laid/$n" 2>"$T/lay.err"; then laid=$((laid + 1)); else flunk "$n: lay_skeleton failed: $(cat "$T/lay.err")"; fi
done
[ "$laid" = "$count" ] && pass "all $laid skeletons lay out" || flunk "$laid of $count skeletons laid out"
[ -f "$T/laid/mulle-lone-target/project.xcodeproj/project.pbxproj" ] && [ -d "$T/laid/mulle-lone-target/src" ] &&
  [ -f "$T/laid/mulle-lone-target/src/util.c" ] && pass "a laid skeleton holds the project, its directories and files" ||
  flunk "mulle-lone-target's skeleton is not where it should be"
mkdir -p "$T/bad"; cp -R "$FX/mulle-lone-target/project.xcodeproj" "$T/bad/"; echo '../escape.c' >"$T/bad/skeleton.txt"
if lay_skeleton "$T/bad" "$T/badout" 2>/dev/null; then flunk "lay_skeleton laid out ../escape.c"; else pass "lay_skeleton refuses a .. path"; fi
[ ! -e "$T/escape.c" ] && pass "and creates nothing outside" || flunk "lay_skeleton wrote $T/escape.c"

[ "$fails" = 0 ] || exit 1
passed=1
echo 'PASS: xcode_goldens_test.sh'
