#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode xcconfig-dump on the committed settings fixtures and on .xcconfig
#   files generated here (symlinks included); with DRYDOCK_XCODE_GMALLOC=1 under macOS guard malloc, SKIP (77) without it
# spec: drydock-xcode xcconfig-dump FILE --root DIR (test-only) prints FILE:LINE<TAB>NAME<TAB>CONDITIONS<TAB>VALUE for
#   each assignment of an .xcconfig file, each include spliced where it stands, FILE relative to DIR. Values are
#   trimmed, a // comment outside double quotes and a trailing ; are dropped, and `#include?` of a missing file is
#   skipped. Refused, exit 1 and nothing printed, stderr naming FILE:LINE: an include whose real path is outside DIR
#   (a symlink out included; a .. that stays inside is read), an include cycle, includes nested deeper than 32, and a
#   line that is not blank, a comment, an include or NAME[cond]* = value. Usage errors exit 2.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
LC_ALL=C; export LC_ALL
HERE=$(cd "$(dirname "$0")" && pwd)
FX=$HERE/fixtures
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-xcconfig.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
. "$HERE/lib/gmalloc.sh"
. "$HERE/lib/chain.sh"
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

# The committed fixtures: the project's file and the target's, one after the other, equal the hand-written dump.
S=$FX/settings-xcconfig
rc=0
"$X" xcconfig-dump "$S/project.xcconfig" --root "$S" >"$T/got" 2>"$T/err" || rc=$?
if [ "$rc" = 0 ]; then
  "$X" xcconfig-dump "$S/config/target.xcconfig" --root "$S" >>"$T/got" 2>>"$T/err" || rc=$?
fi
if [ "$rc" = 0 ] && cmp -s "$T/got" "$S/expected.xcconfig-dump.txt"; then
  pass "the fixture's two files dump as expected.xcconfig-dump.txt"
else
  flunk "the fixture's dump: exit $rc, $(cat "$T/err")"
  diff "$S/expected.xcconfig-dump.txt" "$T/got" | sed -n 1,10p
fi
# A positive control: a dump one byte off is a difference.
sed 's/deeper$/deeped/' "$S/expected.xcconfig-dump.txt" >"$T/off"
if cmp -s "$T/got" "$T/off"; then flunk "a dump with a value changed still matches"; else pass "a dump one value off does not match"; fi

refused() {  # NAME FILE ROOT WANT: exit 1, stdout empty, stderr "drydock-xcode: WANT..."
  rc=0; "$X" xcconfig-dump "$2" --root "$3" >"$T/out" 2>"$T/err" || rc=$?
  case $(cat "$T/err") in
    ("drydock-xcode: $4"*) ok=1 ;;
    (*) ok=0 ;;
  esac
  if [ "$rc" = 1 ] && [ ! -s "$T/out" ] && [ "$ok" = 1 ]; then pass "refuses $1"
  else flunk "$1: exit $rc, stderr '$(cat "$T/err")', not 1 and '$4'"; fi
}
dumps() {  # NAME FILE ROOT WANTFILE
  rc=0; "$X" xcconfig-dump "$2" --root "$3" >"$T/out" 2>"$T/err" || rc=$?
  if [ "$rc" = 0 ] && cmp -s "$T/out" "$4"; then pass "reads $1"
  else flunk "$1: exit $rc, $(cat "$T/err")"; diff "$4" "$T/out" | sed -n 1,8p; fi
}

# The committed refusal fixtures.
refused "an include cycle" "$FX/settings-include-cycle/a.xcconfig" "$FX/settings-include-cycle" "b.xcconfig:1: include cycle"
refused "an include that is not there" "$FX/settings-include-escapes/inside.xcconfig" "$FX/settings-include-escapes" \
  "inside.xcconfig:3: include \"../outside.xcconfig\" leaves the project"

# Includes and the project's edge, generated.
P=$T/proj
mkdir -p "$P/sub" "$T/other"
printf 'IN_ROOT = yes\n' >"$P/root.xcconfig"
printf '#include "../root.xcconfig"\nIN_SUB = yes\n' >"$P/sub/up.xcconfig"
printf 'root.xcconfig:1\tIN_ROOT\t\tyes\nsub/up.xcconfig:2\tIN_SUB\t\tyes\n' >"$T/want.up"
dumps "a .. include that stays inside the project" "$P/sub/up.xcconfig" "$P" "$T/want.up"

printf 'OUTSIDE = yes\n' >"$T/outside.xcconfig"
printf '#include "../outside.xcconfig"\n' >"$P/leaves.xcconfig"
refused "a .. include that leaves the project" "$P/leaves.xcconfig" "$P" "leaves.xcconfig:1: include \"../outside.xcconfig\" leaves the project"
printf '#include? "../outside.xcconfig"\n' >"$P/leaves-opt.xcconfig"
refused "an optional .. include that leaves the project" "$P/leaves-opt.xcconfig" "$P" "leaves-opt.xcconfig:1: include \"../outside.xcconfig\" leaves"
printf '#include "%s/outside.xcconfig"\n' "$T" >"$P/abs.xcconfig"
refused "an absolute include that leaves the project" "$P/abs.xcconfig" "$P" "abs.xcconfig:1: include "

if ln -s "$T/outside.xcconfig" "$P/link.xcconfig"; then
  printf 'A = 1\n#include "link.xcconfig"\n' >"$P/via-link.xcconfig"
  refused "a symlink include pointing outside the project" "$P/via-link.xcconfig" "$P" "via-link.xcconfig:2: include \"link.xcconfig\" leaves the project"
  ln -s "$T/other" "$P/linkdir" || exit 1
  printf 'B = 1\n' >"$T/other/b.xcconfig"
  printf '#include "linkdir/b.xcconfig"\n' >"$P/via-dir.xcconfig"
  refused "an include through a symlinked directory pointing outside" "$P/via-dir.xcconfig" "$P" "via-dir.xcconfig:1: include \"linkdir/b.xcconfig\" leaves"
  ln -s "$P/root.xcconfig" "$P/inlink.xcconfig" || exit 1
  printf '#include "inlink.xcconfig"\n' >"$P/via-inlink.xcconfig"
  printf 'root.xcconfig:1\tIN_ROOT\t\tyes\n' >"$T/want.inlink"
  dumps "a symlink include that stays inside" "$P/via-inlink.xcconfig" "$P" "$T/want.inlink"
else
  flunk "cannot make a symlink here"
fi
refused "a top-level file outside the project" "$T/outside.xcconfig" "$P" "$T/outside.xcconfig: not inside the project"
refused "a missing top-level file" "$P/none.xcconfig" "$P" "$P/none.xcconfig: cannot read: No such file or directory"
printf '#include "nope.xcconfig"\n' >"$P/missing.xcconfig"
refused "a missing include" "$P/missing.xcconfig" "$P" "missing.xcconfig:1: cannot read include \"nope.xcconfig\": No such file or directory"
printf 'A = 1\n#include? "nope.xcconfig"\nB = 2\n' >"$P/optional.xcconfig"
printf 'optional.xcconfig:1\tA\t\t1\noptional.xcconfig:3\tB\t\t2\n' >"$T/want.opt"
dumps "a missing optional include, skipped" "$P/optional.xcconfig" "$P" "$T/want.opt"
mkdir "$P/adir.xcconfig"
printf '#include "adir.xcconfig"\n' >"$P/isdir.xcconfig"
refused "an include of a directory" "$P/isdir.xcconfig" "$P" "adir.xcconfig:1: not a regular file"

# The same file twice, not nested, is not a cycle.
printf '#include "root.xcconfig"\n#include "root.xcconfig"\n' >"$P/twice.xcconfig"
printf 'root.xcconfig:1\tIN_ROOT\t\tyes\nroot.xcconfig:1\tIN_ROOT\t\tyes\n' >"$T/want.twice"
dumps "the same file included twice" "$P/twice.xcconfig" "$P" "$T/want.twice"

# A chain of includes: 32 files deep is read, 33 refused, at the file naming the 33rd.
chain() {  # N: c1 includes c2 ... cN, which sets LAST
  i=1
  while [ "$i" -lt "$1" ]; do printf '#include "c%d.xcconfig"\n' $((i + 1)) >"$P/c$i.xcconfig"; i=$((i + 1)); done
  printf 'LAST = yes\n' >"$P/c$1.xcconfig"
}
chain 32
printf 'c32.xcconfig:1\tLAST\t\tyes\n' >"$T/want.c32"
dumps "includes nested 32 deep" "$P/c1.xcconfig" "$P" "$T/want.c32"
chain 33
refused "includes nested 33 deep" "$P/c1.xcconfig" "$P" "c32.xcconfig:1: includes nest deeper than 32"

# A diamond: each file includes the next twice, so reads double at every level. The totals are capped, so it is
# refused fast rather than read 2^24 times.
D=$T/diamond
mkdir "$D"
i=1
while [ "$i" -lt 24 ]; do printf '#include "d%d.xcconfig"\n#include "d%d.xcconfig"\n' $((i + 1)) $((i + 1)) >"$D/d$i.xcconfig"; i=$((i + 1)); done
{ printf 'BIG = '; yes x | head -c 1000000 | tr -d '\n'; printf '\n'; } >"$D/d24.xcconfig"
rc=0; limit 20 "$X" xcconfig-dump "$D/d1.xcconfig" --root "$D" >"$T/out" 2>"$T/err" || rc=$?
case $(cat "$T/err") in
  ("drydock-xcode: d24.xcconfig:1: more than 64 MiB read in all"|"drydock-xcode: d24.xcconfig:"*": more than 64 MiB of settings kept") ok=1 ;;
  (*) ok=0 ;;
esac
[ "$rc" = 1 ] && [ ! -s "$T/out" ] && [ "$ok" = 1 ] && pass "a diamond of includes is refused for its total size, fast" \
  || flunk "a diamond of includes: exit $rc (142 is the time limit), $(cat "$T/err" | cut -c1-120)"

# Lines: what is accepted, written out by hand.
{
  printf '// a comment\n\n   \t\n'
  printf 'A = 1\n'
  printf '  B  =   two words  \t\n'
  printf 'C=3;\n'
  printf 'D = 4 ; \n'
  printf 'E = 5 // six\n'
  printf 'F = "a b"\n'
  printf 'G = -DX="a;b";\n'
  printf 'H =\n'
  printf 'I[sdk=macosx*][arch=x86_64] = i\n'
  printf 'J[config=Debug] = $(inherited) j\n'
  printf 'K = x\r\n'
  printf 'L = http://example.com\n'
  printf '#include? "none.xcconfig" // trailing\n'
  printf '\tM = m'
} >"$P/lines.xcconfig"
{
  printf 'lines.xcconfig:4\tA\t\t1\n'
  printf 'lines.xcconfig:5\tB\t\ttwo words\n'
  printf 'lines.xcconfig:6\tC\t\t3\n'
  printf 'lines.xcconfig:7\tD\t\t4\n'
  printf 'lines.xcconfig:8\tE\t\t5\n'
  printf 'lines.xcconfig:9\tF\t\t"a b"\n'
  printf 'lines.xcconfig:10\tG\t\t-DX="a;b"\n'
  printf 'lines.xcconfig:11\tH\t\t\n'
  printf 'lines.xcconfig:12\tI\t[sdk=macosx*][arch=x86_64]\ti\n'
  printf 'lines.xcconfig:13\tJ\t[config=Debug]\t$(inherited) j\n'
  printf 'lines.xcconfig:14\tK\t\tx\n'
  printf 'lines.xcconfig:15\tL\t\thttp:\n'
  printf 'lines.xcconfig:17\tM\t\tm\n'
} >"$T/want.lines"
dumps "every line shape" "$P/lines.xcconfig" "$P" "$T/want.lines"

# Lines that are refused: FORMAT is printf'd into a file whose first line is a good one.
bad() {  # NAME FORMAT WANT
  printf "A = 1\n$2" >"$P/bad.xcconfig"
  refused "$1" "$P/bad.xcconfig" "$P" "bad.xcconfig:2: $3"
}
bad "a line that is a word" 'garbage\n' "expected = after the setting's name"
bad "a line with no name" '= 1\n' "not an include, an assignment or a comment"
bad "a block comment" '/* c */\n' "not an include, an assignment or a comment"
bad "a # comment" '# c\n' "not an include, an assignment or a comment"
bad "an #import" '#import "x.xcconfig"\n' "not an include, an assignment or a comment"
bad "#includefoo" '#includefoo "x"\n' "not an include, an assignment or a comment"
bad "an include without quotes" '#include x.xcconfig\n' "an include names its file in double quotes"
bad "an include of an empty name" '#include ""\n' "an include names its file in double quotes"
bad "an unterminated include" '#include "x.xcconfig\n' "an include names its file in double quotes"
bad "text after an include" '#include "root.xcconfig" more\n' "unexpected text after the include"
bad "a space before a condition" 'B [arch=x] = 1\n' "expected = after the setting's name"
bad "an unterminated condition" 'B[arch=x = 1\n' "unterminated condition"
bad "a condition with no =" 'B[arch] = 1\n' "a condition is [key=value]"
bad "an unterminated quote" 'B = "x\n' "unterminated double quote"
bad "a // inside double quotes" 'B = "a // b"\n' "a double quote before a //"
bad "a quoted value before a comment" 'B = "a" // c\n' "a double quote before a //"
bad "a backslash escape in quotes" 'B = "a\\"b"\n' "a backslash escape in double quotes"
bad "a name with a leading digit" '1B = x\n' "a setting's name does not begin with a digit"
bad "a line continuation" 'B = x \\\n' "a value ending in a backslash"
bad "a dollar name" '$(X) = 1\n' "not an include, an assignment or a comment"
printf 'A = 1\nB = \000\n' >"$P/nul.xcconfig"
refused "a NUL byte" "$P/nul.xcconfig" "$P" "nul.xcconfig:1: a NUL byte"
printf 'B = 1\n' >"$P/ok.xcconfig"
printf 'A = 1\n#include "ok.xcconfig"\nB = "\n' >"$P/third.xcconfig"
refused "a bad line after an include is named in its own file" "$P/third.xcconfig" "$P" "third.xcconfig:3: unterminated double quote"
printf 'B = 1\nC\n' >"$P/inner-bad.xcconfig"
printf '#include "inner-bad.xcconfig"\n' >"$P/outer.xcconfig"
refused "a bad line in an included file" "$P/outer.xcconfig" "$P" "inner-bad.xcconfig:2: expected = "

# Usage.
usage() {  # WHAT ARG...
  what=$1; shift
  rc=0; "$X" "$@" >"$T/out" 2>"$T/err" || rc=$?
  case $(sed -n 1p "$T/err") in
    ('usage: drydock-xcode xcconfig-dump FILE --root DIR') ok=1 ;;
    (*) ok=0 ;;
  esac
  [ "$rc" = 2 ] && [ "$ok" = 1 ] && [ ! -s "$T/out" ] && pass "usage: $what exits 2" || flunk "usage: $what: exit $rc, $(cat "$T/err")"
}
usage "no file" xcconfig-dump
usage "no root" xcconfig-dump "$P/root.xcconfig"
usage "a root without a directory" xcconfig-dump "$P/root.xcconfig" --root
usage "the root first" xcconfig-dump --root "$P" "$P/root.xcconfig"
usage "an option for the file" xcconfig-dump --frob --root "$P"
usage "a stray argument" xcconfig-dump "$P/root.xcconfig" --root "$P" extra
rc=0; "$X" xcconfig-dump "$P/root.xcconfig" --root "$P/nodir" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 1 ] && [ "$(cat "$T/err")" = "drydock-xcode: $P/nodir: cannot read: No such file or directory" ] \
  && pass "a missing root exits 1, saying so" || flunk "a missing root: exit $rc, $(cat "$T/err")"
rc=0; "$X" xcconfig-dump "$P/root.xcconfig" --root "$P" >&- 2>"$T/err" || rc=$?
[ "$rc" = 1 ] && [ "$(cat "$T/err")" = "drydock-xcode: cannot write the dump" ] \
  && pass "a closed stdout exits 1, saying so" || flunk "a closed stdout: exit $rc, $(cat "$T/err")"

# The man page's synopsis.
MAN=$(cd "$HERE/../.." && pwd)/man/drydock-xcode.1
sed 's/\\-/-/g' "$MAN" >"$T/man"
for want in 'drydock-xcode xcconfig-dump' 'for testing'; do
  case $(cat "$T/man") in
    (*"$want"*) pass "the man page says $want" ;;
    (*) flunk "the man page does not say $want" ;;
  esac
done

echo "xcconfig_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: xcconfig_test.sh'
