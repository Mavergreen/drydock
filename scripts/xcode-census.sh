#!/bin/sh
# platform: host-agnostic -- POSIX sh and awk; runs the built drydock-xcode on committed skeletons, runs no Xcode
# usage: scripts/xcode-census.sh DRYDOCK_XCODE FIXTURES_DIR > tests/xcode/census.txt
#        Prints the refusal census of the 10 targets of iTerm2 3.0.15, iTerm2 3.2.9 (configuration Deployment) and
#        ColorPicker 3.2.9 (Release): each project laid out as its skeleton, as tests/xcode/iterm2_tables_test.sh
#        lays it, and `describe --all-refusals --xcode 27` run on each target its iterm2-table.tsv names, with a
#        build, SDK and developer directory that need not exist. A line per refusal, `FIXTURE<TAB>TARGET<TAB>LINE`,
#        LINE as describe wrote it to stderr, in its order; `FIXTURE<TAB>TARGET<TAB>(described)` for a target
#        describe gives (exit 0, nothing on stderr). Fixtures and targets in bytewise order. The directories become
#        @PROJECT@, @BUILD@, @SDK@ and @DEVELOPER@. Run when a lift changes what describe refuses, and the output
#        committed; iterm2_tables_test.sh fails if the committed file is not what it prints.
#        Exit 1 on any other outcome (an exit but 0 or 1, output with a refusal, a refusal with none on stderr),
#        naming it, a describe running past 60 seconds (times DRYDOCK_XCODE_LIMIT_SCALE) among them; 2 on a usage
#        error.
set -eu
[ $# -eq 2 ] || { echo "usage: xcode-census.sh DRYDOCK_XCODE FIXTURES_DIR" >&2; exit 2; }
X=$1 FX=$2
LC_ALL=C; export LC_ALL
. "$(dirname "$0")/../tests/xcode/lib/skeleton.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-census.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT
T=$(cd -P "$T" && pwd)
B=$T/b S=$T/s D=$T/d
die() { echo "xcode-census: $*" >&2; exit 1; }
for fc in colorpicker-3.2.9:Release iterm2-3.0.15:Deployment iterm2-3.2.9:Deployment; do
  f=${fc%%:*} c=${fc#*:}
  [ -f "$FX/$f/iterm2-table.tsv" ] || die "$FX/$f has no iterm2-table.tsv"
  lay_skeleton "$FX/$f" "$T/w/$f" || die "$f: could not lay it out"
  W=$(cd -P "$T/w/$f" && pwd)
  grep -v '^#' "$FX/$f/iterm2-table.tsv" | cut -f1 | sort -u >"$T/targets"
  [ -s "$T/targets" ] || die "$f: its table names no target"
  while IFS= read -r tg; do
    rc=0
    perl -e 'alarm shift; exec @ARGV or exit 127' $((60 * ${DRYDOCK_XCODE_LIMIT_SCALE:-1})) \
      "$X" describe --all-refusals --configuration "$c" --xcode 27 --build-dir "$B" --sdk-path "$S" --developer-dir "$D" \
      --target "$tg" "$W/project.xcodeproj" >"$T/out" 2>"$T/err" </dev/null || rc=$?
    case $rc in
      (0) [ ! -s "$T/err" ] || die "$f $tg: exit 0, yet stderr: $(head -1 "$T/err")"
          printf '%s\t%s\t(described)\n' "$f" "$tg" ;;
      (1) [ -s "$T/err" ] || die "$f $tg: exit 1 with nothing on stderr"
          [ ! -s "$T/out" ] || die "$f $tg: exit 1, yet $(wc -c <"$T/out" | tr -d ' ') bytes on stdout"
          awk -v p="$f	$tg	" -v w="$W" -v b="$B" -v s="$S" -v d="$D" '
            function swap(x, from, to,   i, r) {
              r = ""
              while ((i = index(x, from)) > 0) { r = r substr(x, 1, i - 1) to; x = substr(x, i + length(from)) }
              return r x
            }
            { l = swap($0, w, "@PROJECT@"); l = swap(l, b, "@BUILD@"); l = swap(l, s, "@SDK@"); print p swap(l, d, "@DEVELOPER@") }
          ' "$T/err" ;;
      (*) die "$f $tg: describe exit $rc: $(head -1 "$T/err")" ;;
    esac
  done <"$T/targets"
done
