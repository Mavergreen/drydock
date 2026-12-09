#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode plist-dump on the committed Xcode fixtures and on hand-written plists;
#   with DRYDOCK_XCODE_GMALLOC=1 each run is under macOS guard malloc, and the test SKIPs (77) without it
# spec: drydock-xcode plist-dump FILE prints an OpenStep ASCII plist as scripts/plist-canon.py prints Foundation's
#   reading of it, so for every fixture it equals golden.plist.txt byte for byte. A fixture plutil refused
#   (exit.plist) is refused, exit 1; mulle-xml-plist-project, which Foundation reads, is refused as XML, because
#   drydock reads ASCII plists only. Malformed input exits 1 naming its line and column; usage errors exit 2.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
GMALLOC=/usr/lib/libgmalloc.dylib
if [ "${DRYDOCK_XCODE_GMALLOC:-}" = 1 ]; then
  [ -f "$GMALLOC" ] || { echo "SKIP: no $GMALLOC"; exit 77; }
  run() {  # guard malloc's banner on stderr is dropped, so stderr is the tool's own
    grc=0; DYLD_INSERT_LIBRARIES=$GMALLOC MALLOC_STRICT_SIZE=1 "$X" "$@" 2>"$T/gmalloc.err" || grc=$?
    sed '/^GuardMalloc\[/d' "$T/gmalloc.err" >&2
    return $grc
  }
else
  run() { "$X" "$@"; }
fi
LC_ALL=C; export LC_ALL
FX=$(cd "$(dirname "$0")" && pwd)/fixtures
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-plist.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

# Goldens: every fixture, each in exactly one of three ways.
n=0 golden=0 refused=0
for d in "$FX"/*/; do
  name=$(basename "$d")
  case $name in settings-*) continue ;; esac
  p=$d/project.xcodeproj/project.pbxproj
  n=$((n + 1))
  rc=0; run plist-dump "$p" >"$T/out" 2>"$T/err" || rc=$?
  case $name in
    (mulle-xml-plist-project)
      if [ "$rc" = 1 ] && [ ! -s "$T/out" ] && [ "$(cat "$T/err")" = "drydock-xcode: $p: not an ASCII plist: XML" ]; then
        refused=$((refused + 1))
      else
        flunk "$name: exit $rc, not 1 refusing it as XML: $(cat "$T/err")"
      fi
      continue ;;
  esac
  if [ -f "$d/exit.plist" ]; then
    case $(cat "$T/err") in
      ("drydock-xcode: $p: malformed-ascii-plist: "*" at line "*" column "*) ok=1 ;;
      (*) ok=0 ;;
    esac
    if [ "$rc" = 1 ] && [ ! -s "$T/out" ] && [ "$ok" = 1 ]; then refused=$((refused + 1))
    else flunk "$name: plutil refused it, but drydock-xcode exited $rc: $(cat "$T/err")"; fi
  elif [ "$rc" = 0 ] && cmp -s "$T/out" "$d/golden.plist.txt"; then
    golden=$((golden + 1))
  else
    flunk "$name: exit $rc, and the dump differs from golden.plist.txt: $(cat "$T/err")"
    diff "$d/golden.plist.txt" "$T/out" | sed -n 1,6p
  fi
done
[ "$n" -ge 85 ] && [ $((golden + refused)) = "$n" ] && [ "$refused" = 2 ] \
  && pass "$golden fixtures dump as golden.plist.txt, and $refused are refused, of $n" \
  || flunk "of $n fixtures, $golden dump as their golden and $refused are refused (want 85 or more, 2 refused)"

# A positive control: a dump one byte off its golden is a difference.
d=$FX/mulle-lone-target
sed '/^objectVersion/s/46$/47/' "$d/golden.plist.txt" >"$T/off"
run plist-dump "$d/project.xcodeproj/project.pbxproj" >"$T/out" 2>/dev/null
if cmp -s "$T/off" "$d/golden.plist.txt"; then flunk "the control did not change the golden"
elif cmp -s "$T/out" "$T/off"; then flunk "a golden with one value changed still matches"
else pass "a golden one value off does not match"; fi

# Refusals: FILE's bytes come from printf FORMAT; drydock-xcode exits 1, stdout empty, stderr exactly WHY.
refuses() {  # NAME WHY FORMAT
  printf "$3" >"$T/$1.plist"
  rc=0; run plist-dump "$T/$1.plist" >"$T/out" 2>"$T/err" || rc=$?
  if [ "$rc" = 1 ] && [ ! -s "$T/out" ] && [ "$(cat "$T/err")" = "drydock-xcode: $T/$1.plist: $2" ]; then pass "refuses $1: $2"
  else flunk "$1: exit $rc, stderr '$(cat "$T/err")', not 1 and '$2'"; fi
}
M=malformed-ascii-plist
refuses truncated "$M: unexpected end of input at line 1 column 10" '{ a = b; '
refuses bad-escape "$M: bad escape '\\q' at line 1 column 8" '{ a = "\\q"; }'
refuses unbalanced "$M: unexpected end of input at line 1 column 7" '( a, b'
refuses duplicate-key "$M: duplicate key \"a\" at line 1 column 10" '{ a = b; a = c; }'
many=$(i=0; while [ $i -lt 40 ]; do printf 'k%d = v; ' $i; i=$((i + 1)); done)
refuses duplicate-of-forty "$M: duplicate key \"k17\" at line 1 column 354" "{ $many k17 = w; }"
refuses non-utf8 "$M: invalid UTF-8 at line 1 column 4" '{ "\377" = b; }'
refuses non-utf8-comment "$M: invalid UTF-8 at line 2 column 4" '{\n/* \300\200 */ a = b; }'
deep=$(i=0; while [ $i -lt 600 ]; do printf '('; i=$((i + 1)); done)
refuses deep "$M: nesting deeper than 512 at line 1 column 513" "$deep"
refuses xml 'not an ASCII plist: XML' '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict/></plist>\n'
refuses doctype 'not an ASCII plist: XML' '  <!DOCTYPE plist>\n'
refuses binary 'not an ASCII plist: binary' 'bplist00\320\001\002'
refuses third-line "$M: unexpected ';' at line 3 column 7" '{\n  a = b;\n  c = ;\n}\n'
refuses empty "$M: unexpected end of input at line 1 column 1" ''
refuses comment-only "$M: unexpected end of input at line 1 column 14" '// !$*UTF8*$!'
refuses unterminated-comment "$M: unterminated comment at line 1 column 3" '{ /* a = b; }'
refuses unterminated-string "$M: unterminated string at line 1 column 7" '{ a = "b; }'
refuses short-u "$M: \\U needs four hex digits at line 1 column 8" '{ a = "\\U00e"; }'
refuses lone-surrogate "$M: unpaired surrogate \\Ud800 at line 1 column 8" '{ a = "\\Ud800x"; }'
refuses high-octal "$M: octal escape above \\177 at line 1 column 8" '{ a = "\\377"; }'
refuses nul-key "$M: a key holds a NUL at line 1 column 3" '{ "\\0" = b; }'
refuses odd-data "$M: odd number of hex digits in data at line 1 column 10" '{ a = <0af>; }'
refuses bad-data "$M: unexpected 'g' in data at line 1 column 8" '{ a = <g>; }'
refuses unterminated-data "$M: unterminated data at line 1 column 7" '{ a = <0a'
refuses no-equals "$M: expected '=' at line 1 column 5" '{ a b; }'
refuses no-semicolon "$M: expected ';' at line 1 column 9" '{ a = b }'
refuses no-comma "$M: expected ',' or ')' at line 1 column 5" '( a b )'
refuses leading-comma "$M: unexpected ',' at line 1 column 3" '( , a )'
refuses key-not-string "$M: expected a key, not '(' at line 1 column 3" '{ ( ) = a; }'
refuses single-quote "$M: unexpected \"'\" at line 1 column 7" "{ a = 'b'; }"
refuses control-byte "$M: unexpected byte 0x01 at line 1 column 7" '{ a = \001; }'
refuses trailing "$M: unexpected 'x' after the top-level value at line 1 column 4" '{} x'
refuses unclosed-dict "$M: unexpected end of input at line 1 column 3" '{ '
rm -f "$T/missing.plist"
rc=0; run plist-dump "$T/missing.plist" >"$T/out" 2>"$T/err" || rc=$?
[ "$rc" = 1 ] && [ "$(cat "$T/err")" = "drydock-xcode: $T/missing.plist: cannot read: No such file or directory" ] \
  && pass "a missing file exits 1, saying so" || flunk "a missing file: exit $rc, $(cat "$T/err")"

# Accepted: every construct, compared with the dump written out by hand.
printf '%s\n' '// !$*UTF8*$!' '/* a block' '   comment */' '{' \
  '  // a line comment' \
  '  arr = ( a, "b c", ); /* trailing comma */' \
  '  data = <0aff>;' \
  '  spaced = < 0a ff 10 >;' \
  '  esc = "\\ \" \n \t \r \a \b \f \v \U00e9 \101 \Ud83d\Ude00 \12";' \
  '  emptyd = {};' \
  '  emptya = ();' \
  '  "k/%" = x;' \
  '  u = A-Z_$+/:.0;' \
  '  nested = { b = ( { c = d; } ); "a\tb" = "x/y"; };' \
  '  "é" = "\U00e9";' \
  '}' >"$T/all.plist"
{
  printf 'arr/0\tstring\ta\n'
  printf 'arr/1\tstring\tb c\n'
  printf 'data\tdata\t0aff\n'
  printf 'emptya\tempty-array\t\n'
  printf 'emptyd\tempty-dict\t\n'
  printf 'esc\tstring\t\\ " %%0A %%09 \r \a \b \f \v \303\251 A \360\237\230\200 %%0A\n'
  printf 'k%%2F%%25\tstring\tx\n'
  printf 'nested/a%%09b\tstring\tx%%2Fy\n'
  printf 'nested/b/0/c\tstring\td\n'
  printf 'spaced\tdata\t0aff10\n'
  printf 'u\tstring\tA-Z_$+%%2F:.0\n'
  printf '\303\251\tstring\t\303\251\n'
} >"$T/all.want"
rc=0; run plist-dump "$T/all.plist" >"$T/all.out" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] && cmp -s "$T/all.out" "$T/all.want" && pass "accepts every construct, dumped as plist-canon.py would" \
  || { flunk "every construct: exit $rc, $(cat "$T/err")"; diff "$T/all.want" "$T/all.out"; }
printf '( a, { } )' >"$T/top.plist"
rc=0; run plist-dump "$T/top.plist" >"$T/top.out" 2>"$T/err" || rc=$?
printf '0\tstring\ta\n1\tempty-dict\t\n' >"$T/top.want"
[ "$rc" = 0 ] && cmp -s "$T/top.out" "$T/top.want" && pass "an array at the top" || flunk "an array at the top: exit $rc, $(cat "$T/err")"
printf '{}' >"$T/emptytop.plist"
rc=0; run plist-dump "$T/emptytop.plist" >"$T/emptytop.out" 2>"$T/err" || rc=$?
printf '\tempty-dict\t\n' >"$T/emptytop.want"
[ "$rc" = 0 ] && cmp -s "$T/emptytop.out" "$T/emptytop.want" && pass "an empty dictionary at the top" || flunk "an empty dictionary at the top: exit $rc, $(cat "$T/err")"
deep=$(i=0; while [ $i -lt 512 ]; do printf '('; i=$((i + 1)); done; i=0; while [ $i -lt 512 ]; do printf ')'; i=$((i + 1)); done)
printf '%s' "$deep" >"$T/deep512.plist"
rc=0; run plist-dump "$T/deep512.plist" >"$T/deep512.out" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] && [ "$(wc -l <"$T/deep512.out" | tr -d ' ')" = 1 ] && pass "nesting 512 deep is read" || flunk "nesting 512 deep: exit $rc, $(cat "$T/err")"

# A write error is an error.
rc=0; run plist-dump "$T/all.plist" >&- 2>"$T/err" || rc=$?
[ "$rc" = 1 ] && [ "$(cat "$T/err")" = "drydock-xcode: cannot write the dump" ] && pass "a closed stdout exits 1, saying so" \
  || flunk "a closed stdout: exit $rc, $(cat "$T/err")"

# Usage.
usage() {  # WHAT ARG...
  what=$1; shift
  rc=0; run "$@" >"$T/out" 2>"$T/err" || rc=$?
  case $(sed -n 1p "$T/err") in
    ('usage: drydock-xcode plist-dump FILE') ok=1 ;;
    (*) ok=0 ;;
  esac
  [ "$rc" = 2 ] && [ "$ok" = 1 ] && [ ! -s "$T/out" ] && pass "usage: $what exits 2" || flunk "usage: $what: exit $rc, $(cat "$T/err")"
}
usage "no arguments"
usage "an unknown verb" frobnicate "$T/all.plist"
usage "no file" plist-dump
usage "two files" plist-dump "$T/all.plist" "$T/all.plist"
usage "an option" plist-dump --frob "$T/all.plist"

# The man page's synopsis and exit statuses.
MAN=$(cd "$(dirname "$0")/../.." && pwd)/man/drydock-xcode.1
sed 's/\\-/-/g' "$MAN" >"$T/man"
for want in 'drydock-xcode plist-dump' '.SH EXIT STATUS' 'line L column C' 'not an ASCII plist: XML'; do
  case $(cat "$T/man") in
    (*"$want"*) pass "the man page says $want" ;;
    (*) flunk "the man page does not say $want" ;;
  esac
done

echo "plist_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: plist_test.sh'
