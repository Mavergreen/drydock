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
#   The settings fixtures (every settings-* fixture, which has none of the files above but its project, targets.txt
#   and real sources, and the three real projects in CAPTURED) hold what scripts/xcode-goldens.sh --settings
#   recorded of them with Xcode, on a macOS runner (xcode-settings-goldens.yml): capture.txt (`kind build|show|refuse`,
#   `configurations C...` or a `configuration C` line each, for kind build a `languages T LANG...` line per target);
#   exit.settings (0, or for kind
#   refuse Xcode's -showBuildSettings status); for kinds build and show, golden.settings.T.C.txt for each target and
#   configuration (`NAME = value` lines, sorted bytewise, the runner's paths as @PROJECT@, @BUILD@, @SDK@,
#   @DEVELOPER@ (the Xcode's Contents above it as @DEVELOPER@/..), @USERCACHE@, @USERTEMP@ and @USERHOME@); for kind build, golden.flags.T.LANG.txt for each language capture.txt names, and at least one
#   golden.hmap.T.ROLE.txt (`key<TAB>prefix<TAB>suffix` lines, sorted) unless its settings golden of the first
#   configuration says USE_HEADERMAP = NO; with a `macros NAME...` line, golden.macros.T.LANG.txt for each such
#   language, a line per NAME in order, `#define NAME...` or `#undef NAME`; and no other settings golden. No settings
#   golden holds a host path (HOST_PATH) that its own project.pbxproj or .xcconfig files do not hold verbatim, as
#   iTerm2's /Users/gnachman/iTerm2 is held. CATALOG.txt holds the setting names that Xcode knows, sorted bytewise,
#   once each; TOOLS also names that Xcode, and ` BUILD_ARCHS=x86_64` where its builds needed that. PENDING lists
#   settings fixtures (each once) no comparison test reads yet; only one listed there may be uncaptured: its
#   capture.txt and no exit.settings or golden.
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
CAPTURED='colorpicker-3.2.9 iterm2-3.0.15 iterm2-3.2.9'
LANGS='c objective-c c++ objective-c++'
HOST_PATH='/(Users|private|var/folders|Volumes)/[^/ ]*|/Applications/Xcode[^/ ]*'
NL='
' SP_IFS=$IFS

is_status() {  # FILE: one integer and a newline
  [ -f "$1" ] && [ "$(wc -l <"$1" | tr -d ' ')" = 1 ] && grep -qxE '[0-9]+' "$1"
}
problems() {  # ROOT: what each fixture under ROOT lacks, one line each, naming the fixture and the file
  [ -f "$1/TOOLS" ] || echo "TOOLS: missing"
  if [ -f "$1/TOOLS" ]; then
    [ "$(wc -l <"$1/TOOLS" | tr -d ' ')" = 3 ] &&
      grep -qxE 'mulle-xcode-to-cmake DIGEST=[0-9a-f]{40}' "$1/TOOLS" &&
      grep -qxE 'xcode-project-inputs\.m SHA256=[0-9a-f]{64}' "$1/TOOLS" &&
      grep -qxE 'Xcode VERSION=[0-9][0-9.]* BUILD=[0-9A-Za-z]+( BUILD_ARCHS=x86_64)?' "$1/TOOLS" || echo "TOOLS: not the two tool lines and the Xcode line"
  fi
  for d in "$1"/*/; do
    n=$(basename "$d")
    case $n in settings-*) continue ;; esac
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

settings_problems() {  # ROOT: what each settings fixture under ROOT lacks or holds amiss, and CATALOG.txt's faults
  if [ ! -f "$1/PENDING" ]; then echo "PENDING: missing"
  else
    [ -z "$(sort "$1/PENDING" | uniq -d)" ] || echo "PENDING: a fixture twice"
    while IFS= read -r p; do
      case $p in settings-*) [ -f "$1/$p/capture.txt" ] && continue ;; esac
      echo "PENDING: $p is not a settings fixture holding a capture.txt"
    done <"$1/PENDING"
  fi
  if [ -f "$1/PENDING-FLAGS" ]; then
    [ -z "$(sort "$1/PENDING-FLAGS" | uniq -d)" ] || echo "PENDING-FLAGS: a golden twice"
    while IFS= read -r p; do
      case $p in
        (settings-*/golden.flags.*.txt)
          if grep -qxF -e "${p%%/*}" "$1/PENDING" 2>/dev/null; then echo "PENDING-FLAGS: $p is of a fixture PENDING lists"; continue
          elif [ -f "$1/$p" ]; then continue
          fi ;;
      esac
      echo "PENDING-FLAGS: $p is not a settings fixture's golden.flags file"
    done <"$1/PENDING-FLAGS"
  fi
  if [ ! -f "$1/CATALOG.txt" ]; then echo "CATALOG.txt: missing"
  else
    [ -s "$1/CATALOG.txt" ] || echo "CATALOG.txt: empty"
    LC_ALL=C sort -cu "$1/CATALOG.txt" 2>/dev/null || echo "CATALOG.txt: not sorted bytewise, or a name twice"
    ! grep -qvE '^[A-Za-z_][A-Za-z0-9_]*$' "$1/CATALOG.txt" || echo "CATALOG.txt: a line is not a setting name"
  fi
  for d in "$1"/*/; do
    d=${d%/} n=$(basename "$d")
    case $n in settings-*) ;; *) case " $CAPTURED " in *" $n "*) ;; *) continue ;; esac ;; esac
    c=$d/capture.txt
    [ -f "$d/project.xcodeproj/project.pbxproj" ] || echo "$n: missing project.xcodeproj/project.pbxproj"
    [ -s "$d/targets.txt" ] || { echo "$n: missing targets.txt, or it is empty"; continue; }
    [ -f "$c" ] || { echo "$n: missing capture.txt"; continue; }
    kind=$(sed -n 's/^kind //p' "$c")
    configs=$(sed -n 's/^configurations //p' "$c" | tr ' ' '\n'; sed -n 's/^configuration //p' "$c")
    case $kind in build | show | refuse) ;; *) echo "$n: capture.txt's kind is not build, show or refuse"; continue ;; esac
    [ -n "$configs" ] || { echo "$n: capture.txt names no configurations"; continue; }
    if [ ! -e "$d/exit.settings" ] && grep -qxF -e "$n" "$1/PENDING" 2>/dev/null; then
      ! ls "$d" | grep -q '^golden\.' || echo "$n: uncaptured, yet it holds goldens"
      continue
    fi
    macros=$(sed -n 's/^macros //p' "$c")
    if ! is_status "$d/exit.settings"; then echo "$n: missing exit.settings, or it is not one exit status"
    elif [ "$kind" != refuse ] && [ "$(cat "$d/exit.settings")" != 0 ]; then echo "$n: exit.settings is not 0 for kind $kind"
    fi
    : >"$T/want"
    if [ "$kind" = refuse ]; then
      [ "$(wc -l <"$d/targets.txt" | tr -d ' ')" = 1 ] && [ "$configs" = "${configs%%"$NL"*}" ] ||
        echo "$n: a refusal fixture has more than one target or configuration"
    else
      while IFS= read -r t || [ -n "$t" ]; do
        set -f; IFS=$NL
        for cf in $configs; do
          IFS=$SP_IFS; set +f
          g=golden.settings.$t.$cf.txt
          echo "$g" >>"$T/want"
          if [ ! -s "$d/$g" ]; then echo "$n: missing $g"; continue; fi
          LC_ALL=C sort -c "$d/$g" 2>/dev/null || echo "$n: $g is not sorted bytewise"
          ! grep -qvE '^[A-Za-z_][A-Za-z0-9_]* = ' "$d/$g" || echo "$n: $g has a line that is not NAME = value"
          [ -z "$(sed 's/ = .*//' "$d/$g" | uniq -d)" ] || echo "$n: $g names a setting twice"
          for want in 'PROJECT_DIR = @PROJECT@' 'SYMROOT = @BUILD@' 'SDKROOT = @SDK@'; do
            grep -qxF "$want" "$d/$g" || echo "$n: $g lacks '$want'"
          done
        done
        IFS=$SP_IFS; set +f
        [ "$kind" = build ] || continue
        langs=$(sed -n "s/^languages $t //p" "$c")
        [ -n "$langs" ] || echo "$n: capture.txt names no languages for $t"
        for l in $langs; do
          case " $LANGS " in *" $l "*) ;; *) echo "$n: capture.txt names language '$l' for $t"; continue ;; esac
          echo "golden.flags.$t.$l.txt" >>"$T/want"
          [ -s "$d/golden.flags.$t.$l.txt" ] || echo "$n: missing golden.flags.$t.$l.txt"
          [ -n "$macros" ] || continue
          m=golden.macros.$t.$l.txt
          echo "$m" >>"$T/want"
          if [ ! -f "$d/$m" ]; then echo "$n: missing $m"; continue; fi
          awk -v names="$macros" 'BEGIN { k = split(names, nm, " ") }
            { i++; if (!(i <= k && ($0 == "#undef " nm[i] || index($0, "#define " nm[i] " ") == 1))) bad = 1 }
            END { exit bad || i != k }' "$d/$m" || echo "$n: $m is not a #define or #undef line per name of capture.txt's"
        done
        nh=0
        for h in "$d"/golden.hmap."$t".*.txt; do
          [ -f "$h" ] || continue
          nh=$((nh + 1))
          basename "$h" >>"$T/want"
          LC_ALL=C sort -c "$h" 2>/dev/null || echo "$n: $(basename "$h") is not sorted bytewise"
          awk -F '\t' 'NF != 3 { bad = 1 } END { exit bad }' "$h" || echo "$n: $(basename "$h") has a line that is not key, prefix, suffix"
        done
        [ "$nh" -gt 0 ] || grep -qx 'USE_HEADERMAP = NO' "$d/golden.settings.$t.${configs%%"$NL"*}.txt" 2>/dev/null ||
          echo "$n: missing golden.hmap.$t.*.txt"
      done <"$d/targets.txt"
    fi
    for g in "$d"/golden.settings.* "$d"/golden.flags.* "$d"/golden.hmap.* "$d"/golden.macros.*; do
      [ -e "$g" ] || continue
      grep -qxF "$(basename "$g")" "$T/want" || echo "$n: holds $(basename "$g"), which its kind $kind, targets and capture.txt do not imply"
      grep -ohE "$HOST_PATH" "$g" | sort -u >"$T/hosts"
      while IFS= read -r h; do
        grep -qF -- "$h" "$d/project.xcodeproj/project.pbxproj" && continue
        find "$d" -name '*.xcconfig' -type f -exec grep -qF -- "$h" {} \; -print | grep -q . && continue
        echo "$n: $(basename "$g") holds the host path $h"
      done <"$T/hosts"
    done
  done
}

{ problems "$FX"; settings_problems "$FX"; } >"$T/said"
count=$(ls -d "$FX"/*/ 2>/dev/null | wc -l | tr -d ' ')
[ "$count" -gt 0 ] && pass "there are $count fixtures" || flunk "no fixtures under $FX"
[ ! -s "$T/said" ] && pass "every fixture holds its files and goldens, and CATALOG.txt its names" || flunk "fixtures lack: $(cat "$T/said")"

# Positive controls: the check names what a scratch copy lacks.
cp -R "$FX" "$T/copy"
rm "$T/copy/mulle-lone-target/golden.export.txt"
printf '1\n2\n' >"$T/copy/mulle-two-targets/exit.inputs"
echo /abs/path >>"$T/copy/mulle-nested-groups/skeleton.txt"
rm -f "$T/copy/settings-levels/golden.settings.Lib.Release.txt" "$T/copy/settings-headermap/capture.txt"
echo 'AAA = out of order' >>"$T/copy/settings-empty/golden.settings.Lib.Release.txt"
: >"$T/copy/settings-reference-cycle/golden.settings.Lib.Release.txt"
rm -f "$T/copy/settings-objc/golden.flags.NoArc.objective-c.txt"
printf 'zzzz\tfields\n' >>"$T/copy/settings-objc/golden.hmap.Arc.own-target-headers.txt"
echo 1 >"$T/copy/settings-defines/exit.settings"
echo 'zzzz_host = /Users/runner/work' >>"$T/copy/settings-per-file/golden.settings.Lib.Release.txt"
printf 'ZZZ\nAAA\n' >>"$T/copy/CATALOG.txt"
printf 'nowhere\nsettings-debug\n' >>"$T/copy/PENDING"
printf 'settings-objc/golden.flags.Nowhere.c.txt\nsettings-debug/golden.flags.Lib.c.txt\n' >>"$T/copy/PENDING-FLAGS"
rm "$T/copy/settings-debug/exit.settings"
echo 'macros __STDC_VERSION__' >>"$T/copy/settings-defines/capture.txt"
echo 'macros __STDC_VERSION__ __cplusplus' >>"$T/copy/settings-conditions/capture.txt"
printf '#define __STDC_VERSION__ 201710L\n' >"$T/copy/settings-conditions/golden.macros.Lib.c.txt"
printf '#define __STDC_VERSION__ 201710L\n' >"$T/copy/settings-objc/golden.macros.Arc.c.txt"
# A configuration named with a space, by a `configuration` line: its golden is read whole, so nothing is said of it.
sed 's/^configurations Release$/configuration R S/' "$FX/settings-inherited-chain/capture.txt" >"$T/copy/settings-inherited-chain/capture.txt"
mv "$T/copy/settings-inherited-chain/golden.settings.Lib.Release.txt" "$T/copy/settings-inherited-chain/golden.settings.Lib.R S.txt"
sed 's/^USE_HEADERMAP = YES$/USE_HEADERMAP = NO/' "$FX/settings-references/golden.settings.Lib.Release.txt" \
  >"$T/copy/settings-references/golden.settings.Lib.Release.txt" && rm "$T/copy/settings-references"/golden.hmap.*
{ problems "$T/copy"; settings_problems "$T/copy"; } >"$T/said"
for want in 'mulle-lone-target: missing golden.export.txt' 'mulle-two-targets: exit.inputs is not one exit status' \
  'mulle-nested-groups: skeleton.txt line' 'settings-levels: missing golden.settings.Lib.Release.txt' \
  'settings-headermap: missing capture.txt' 'settings-empty: golden.settings.Lib.Release.txt is not sorted' \
  'settings-reference-cycle: holds golden.settings.Lib.Release.txt, which its kind refuse' 'CATALOG.txt: not sorted' \
  'settings-objc: missing golden.flags.NoArc.objective-c.txt' \
  'settings-objc: golden.hmap.Arc.own-target-headers.txt has a line that is not key, prefix, suffix' \
  'settings-defines: exit.settings is not 0 for kind build' \
  'settings-per-file: golden.settings.Lib.Release.txt holds the host path /Users/runner' \
  'PENDING: nowhere is not a settings fixture' 'settings-debug: uncaptured, yet it holds goldens' \
  'PENDING-FLAGS: settings-objc/golden.flags.Nowhere.c.txt is not a settings fixture' \
  'PENDING-FLAGS: settings-debug/golden.flags.Lib.c.txt is of a fixture PENDING lists' \
  'settings-defines: missing golden.macros.Lib.c.txt' \
  'settings-conditions: golden.macros.Lib.c.txt is not a #define or #undef line per name' \
  'settings-objc: holds golden.macros.Arc.c.txt, which its kind build'; do
  grep -qF "$want" "$T/said" && pass "the check names '$want'" || flunk "the check misses '$want'; it said: $(cat "$T/said")"
done
[ "$(wc -l <"$T/said" | tr -d ' ')" = 19 ] && pass "and names nothing else, settings-references' missing maps under USE_HEADERMAP = NO" || flunk "it said more: $(cat "$T/said")"

# Every skeleton lays out, and lay_skeleton refuses a path that leaves its destination.
laid=0 skeletons=0
for d in "$FX"/*/; do
  n=$(basename "$d")
  case $n in settings-*) continue ;; esac
  skeletons=$((skeletons + 1))
  if lay_skeleton "$d" "$T/laid/$n" 2>"$T/lay.err"; then laid=$((laid + 1)); else flunk "$n: lay_skeleton failed: $(cat "$T/lay.err")"; fi
done
[ "$laid" = "$skeletons" ] && [ "$laid" -gt 0 ] && pass "all $laid skeletons lay out" || flunk "$laid of $skeletons skeletons laid out"
[ -f "$T/laid/mulle-lone-target/project.xcodeproj/project.pbxproj" ] && [ -d "$T/laid/mulle-lone-target/src" ] &&
  [ -f "$T/laid/mulle-lone-target/src/util.c" ] && pass "a laid skeleton holds the project, its directories and files" ||
  flunk "mulle-lone-target's skeleton is not where it should be"
mkdir -p "$T/bad"; cp -R "$FX/mulle-lone-target/project.xcodeproj" "$T/bad/"; echo '../escape.c' >"$T/bad/skeleton.txt"
if lay_skeleton "$T/bad" "$T/badout" 2>/dev/null; then flunk "lay_skeleton laid out ../escape.c"; else pass "lay_skeleton refuses a .. path"; fi
[ ! -e "$T/escape.c" ] && pass "and creates nothing outside" || flunk "lay_skeleton wrote $T/escape.c"

[ "$fails" = 0 ] || exit 1
passed=1
echo 'PASS: xcode_goldens_test.sh'
