#!/bin/sh
# platform: host-agnostic -- drydock-objc loads the pinned clang22's libclang, on a Mac and on Linux
# spec: cli/drydock-objc.c header (own-receipt) -- a row for each send of a preprocessed unit, at the position the
#       compiler gives its call, typed only where the source names the receiver's class.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
FX="$HERE/fixtures/own-source"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-own-receipt-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; [ ! -s "$T/err" ] || tail -5 "$T/err"; fails=$((fails + 1)); }
sha() { if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -c1-64; }
md5of() { if command -v md5sum >/dev/null 2>&1; then md5sum "$1" | cut -c1-32; else md5 -q "$1"; fi; }

# platform: as in objc-source-inventory-host-test.sh -- the libclang fetched is of drydock-objc's architecture.
if [ "$(uname -s)" = Darwin ]; then gate_test "${DRYDOCK_OBJC_ARCH:-$(uname -m)}"; fi
CLANG=$(sh "$SHIPYARD_SCRIPTS/fetch_clang22.sh" "$ROOT/components/objc-receipt-clang") ||
  { echo 'FAIL: cannot fetch the pinned receipt clang'; exit 1; }
SDK=$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch x86_64) || { echo 'FAIL: cannot fetch the pinned floor SDK'; exit 1; }

# own OUTPUT ARG...: the receipt, its exit in $rc
own() {
  own_out=$1; shift
  rc=0; "$DRYDOCK_OBJC" own-receipt --clang-prefix "$CLANG" --sdk "$SDK" "$@" --output "$own_out" 2>"$T/err" || rc=$?
}
preprocess() { env -i PATH=/usr/bin:/bin "$CC" -E -P "$1" -o "$2"; }
# rows CASE FIXTURE [ARG...]: the fixture's rows are standard input's, as LINE:COL|FORM|KIND|SELECTOR|CLASS|STATE|TYPE,
# in any order, LINE counted from the fixture's `int here;`
rows() {
  rows_case=$1 rows_unit=$T/$2.m rows_fx=$2
  shift 2
  LC_ALL=C sort >"$T/want"
  preprocess "$FX/$rows_fx.m" "$rows_unit" || { fail "$rows_case: $rows_fx.m does not preprocess"; return; }
  here=$(awk '$0 == "int here;" { print NR }' "$rows_unit")
  rm -f "$T/receipt"
  own "$T/receipt" --unit "$rows_unit" ${1+"$@"}
  [ "$rc" = 0 ] || { fail "$rows_case: exit $rc"; return; }
  awk -F'\t' -v h="$here" '$1 == "send" { split($3, p, ":"); printf "%d:%d|%s|%s|%s|%s|%s|%s\n", p[1] - h, p[2], $4, $5, $6, $7, $8, $9 }' \
    "$T/receipt" | LC_ALL=C sort >"$T/got"
  if [ -s "$T/want" ] && cmp -s "$T/want" "$T/got"; then pass "$rows_case"
  else fail "$rows_case:"; diff "$T/want" "$T/got" || :; fi
}
# refuses CASE UNIT PATTERN: exit 4, a message matching PATTERN, and no receipt
refuses() {
  rm -f "$T/refused"
  own "$T/refused" --unit "$2"
  if [ "$rc" = 4 ] && grep -E -- "$3" "$T/err" >/dev/null && [ ! -e "$T/refused" ]; then pass "$1"
  else fail "$1: exit $rc, want 4 and '$3'"; fi
}
unit() { mkdir -p "$T/in"; printf "$2" >"$T/in/$1"; }

rows rows_message message <<'R'
2:5|message|-|description|A|typed|A *
3:5|message|-|description|A|typed|A *
3:6|message|-|me|A|typed|A *
4:5|message|-|description|NSObject|typed|NSObject<Loud> *
5:5|message|-|me|A|typed|APointer
6:5|message|-|init|A|typed|A *
6:6|message|+|alloc|A|typed|A
R
rows rows_property_read_write_compound_increment property-write <<'R'
2:7|property-get|-|n|A|typed|A *
3:7|property-set|-|setN:|A|typed|A *
4:7|property-get|-|n|A|typed|A *
4:7|property-set|-|setN:|A|typed|A *
5:7|property-get|-|n|A|typed|A *
5:7|property-set|-|setN:|A|typed|A *
6:8|property-set|-|setN:|A|typed|A *
7:7|property-set|-|putOn:|A|typed|A *
7:14|property-get|-|isOn|A|typed|A *
8:7|property-get|-|next|A|typed|A *
8:12|property-set|-|setN:|A|typed|A *
R
rows rows_implicit_property_setter property-implicit <<'R'
2:7|property-get|-|level|A|typed|A *
3:7|property-set|-|setLevel:|A|typed|A *
4:7|property-get|-|level|A|typed|A *
4:7|property-set|-|setLevel:|A|typed|A *
5:9|property-get|-|level|A|typed|A *
5:9|property-set|-|setLevel:|A|typed|A *
R
rows rows_property_neither_read_nor_written_is_blocked property-unclear <<'R'
2:5|unmodelled|?|?|-|blocked|an unread expression
2:32|property-get|?|n|-|blocked|read or written
2:32|property-set|?|setN:|-|blocked|read or written
3:5|unmodelled|?|?|-|blocked|an unread expression
3:32|property-get|?|?|-|blocked|read or written
R
rows rows_property_chain property-chain <<'R'
2:7|property-get|-|next|A|typed|A *
2:12|property-get|-|next|A|typed|A *
2:17|property-get|-|me|A|typed|A *
2:20|property-get|-|n|A|typed|A *
3:7|property-get|+|shared|A|typed|A
3:14|property-get|-|next|A|typed|A *
4:7|property-get|-|next|B|typed|B *
4:12|property-get|-|length|NSString|typed|NSString *
5:5|message|-|description|A|typed|A *
5:8|property-get|-|next|A|typed|A *
R
rows rows_class_receiver_of_root_instance_method class-receiver <<'R'
2:5|message|+|respondsToSelector:|NSString|typed|NSString
3:5|message|-|respondsToSelector:|A|typed|A *
R
rows rows_literals literals <<'R'
2:11|literal|+|arrayWithObjects:count:|NSArray|typed|NSArray *
3:11|literal|+|dictionaryWithObjects:forKeys:count:|NSDictionary|typed|NSDictionary *
3:13|literal|+|numberWithInt:|NSNumber|typed|NSNumber *
4:11|literal|+|numberWithBool:|NSNumber|typed|NSNumber *
5:11|literal|+|numberWithChar:|NSNumber|typed|NSNumber *
6:11|literal|+|numberWithInt:|NSNumber|typed|NSNumber *
7:11|literal|+|numberWithDouble:|NSNumber|typed|NSNumber *
8:11|literal|?|?|-|blocked|no readable selector
8:15|property-get|-|n|A|typed|A *
9:11|literal|+|numberWithInteger:|NSNumber|typed|NSNumber *
9:15|property-get|-|level|A|typed|A *
10:11|literal|+|numberWithInteger:|NSNumber|typed|NSNumber *
11:11|literal|+|stringWithUTF8String:|NSString|typed|NSString *
12:11|literal|+|valueWithBytes:objCType:|NSValue|typed|NSValue *
13:11|literal|+|numberWithUnsignedInt:|NSNumber|typed|NSNumber *
17:30|literal|?|?|-|blocked|no readable selector
18:39|literal|?|?|-|blocked|no readable selector
19:35|literal|?|?|-|blocked|no readable selector
19:18|property-get|-|isOn|A|typed|A *
20:11|literal|?|?|-|blocked|no readable selector
21:11|literal|?|?|-|blocked|no readable selector
21:15|property-get|-|tn|Typed|typed|Typed *
22:11|literal|?|?|-|blocked|no readable selector
22:15|property-get|-|k|Typed|typed|Typed *
23:11|literal|?|?|-|blocked|no readable selector
23:15|property-get|-|k|Retyped|typed|Retyped *
24:11|literal|+|numberWithInt:|NSNumber|typed|NSNumber *
24:15|property-get|-|m|Typed|typed|Typed *
25:11|literal|+|numberWithInteger:|NSNumber|typed|NSNumber *
25:15|property-get|-|m|Retyped|typed|Retyped *
R
rows rows_elvis elvis <<'R'
2:5|message|-|me|A|typed|A *
3:7|property-get|-|next|A|typed|A *
R
rows rows_id_is_blocked id <<'R'
2:5|message|?|description|-|blocked|id
3:5|message|?|description|-|blocked|Class
4:5|message|?|shout|-|blocked|Class<Loud>
5:5|message|?|description|-|blocked|void (^)(void)
R
rows rows_protocol protocol <<'R'
2:5|message|-|shout|Loud|protocol|id<Loud>
3:5|message|-|hush|Loud,Quiet|protocol|id<Quiet,Loud>
4:7|property-get|-|cry|Loud|protocol|id<Loud>
R
rows rows_super_is_blocked super <<'R'
3:11|property-set|?|setN:|-|blocked|super
3:21|property-get|?|n|-|blocked|super
4:5|super|?|me|-|blocked|super
5:12|super|?|description|-|blocked|super
8:11|property-get|?|shared|-|blocked|super
9:12|super|?|class|-|blocked|super
R
rows rows_runtime_call runtime <<'R'
2:5|runtime|-|me|A|typed|A *
3:5|runtime|?|setLevel:|-|blocked|id
4:5|runtime|-|count|NSArray|typed|NSArray *
4:18|literal|+|arrayWithObjects:count:|NSArray|typed|NSArray *
5:5|runtime|?|me|-|blocked|a property
5:20|property-get|-|next|A|typed|A *
6:5|runtime|?|me|-|blocked|super
7:5|runtime|?|?|-|blocked|no readable selector
R
rows rows_runtime_call_variable_selector runtime-variable <<'R'
2:5|runtime|?|?|-|blocked|no readable selector
R
rows rows_call_of_a_sends_result_blocks_that_send call-of-value <<'R'
2:5|message|+|sender|A|typed|A
2:5|unmodelled|?|?|-|blocked|a call of this expression's value
R
rows rows_duplicates_kept unmodelled <<'R'
2:5|unmodelled|?|?|-|blocked|subscript
2:5|unmodelled|?|?|-|blocked|subscript
3:5|unmodelled|?|?|-|blocked|for-in
3:21|message|?|description|-|blocked|id
R
rows rows_arc message --arc "$T/message.m" <<'R'
2:5|message|-|description|A|typed|A *
3:5|message|-|description|A|typed|A *
3:6|message|-|me|A|typed|A *
4:5|message|-|description|NSObject|typed|NSObject<Loud> *
5:5|message|-|me|A|typed|APointer
6:5|message|-|init|A|typed|A *
6:6|message|+|alloc|A|typed|A
R

# rows_arc, the flag: only without ARC does this parse.
ROOTCLASS='__attribute__((objc_root_class)) @interface R - (id)retain; + (R *)r; @end\n'
unit mrc.m "${ROOTCLASS}void f(R *r) { [r retain]; }\n"
own "$T/arc0" --unit "$T/in/mrc.m"; mrc=$rc
own "$T/arc1" --unit "$T/in/mrc.m" --arc "$T/in/mrc.m"
[ "$mrc" = 0 ] && [ "$rc" = 4 ] && grep 'mrc.m:2:.*ARC' "$T/err" >/dev/null && awk -F'\t' '$1 == "unit" { print $5 }' "$T/arc0" | grep -x noarc >/dev/null &&
  pass 'rows_arc: --arc parses its unit with ARC, and no other' || fail "rows_arc: exits $mrc and $rc"

{ printf "$ROOTCLASS"; awk 'BEGIN { printf "void f(void) {"; for (i = 0; i < 99985; i++) printf " "; print "[R r]; [R r]; }" }'; } >"$T/in/wide.m"
own "$T/wide" --unit "$T/in/wide.m"
printf 'send\twide.m\t2:100000\tmessage\t+\tr\tR\ttyped\tR\nsend\twide.m\t2:100000\tmessage\t?\tr\t-\tblocked\ta column over 100000\n' >"$T/want"
[ "$rc" = 0 ] && grep '^send' "$T/wide" | cmp -s - "$T/want" && pass rows_column_limit || { fail "rows_column_limit: exit $rc"; grep '^send' "$T/wide" || :; }

# The header, the unit rows, and the order.
mkdir -p "$T/one" "$T/two"
printf "${ROOTCLASS}void f(void) { [R r]; }\n" >"$T/one/u.m"; printf "${ROOTCLASS}void g(void) {  [R r]; }\n" >"$T/two/u.m"
( umask 022; own "$T/two.receipt" --unit "$T/one/u.m" --unit "$T/two/u.m" --arc "$T/one/u.m"; exit "$rc" ) && rc=0 || rc=$?
cat "$ROOT/tools/objc-own-source-inventory.c" "$ROOT/tools/objc-source-inventory.c" >"$T/tool"
{ printf '# objc-own-source-receipt 1\n'
  sed -n 2p "$T/two.receipt" 2>/dev/null || :
  printf 'sdk\t%s\ntool\t%s\n' "$(sha "$SDK/SDKSettings.plist")" "$(sha "$T/tool")"
  printf 'unit\tu.m\t%s\t%s\tarc\n' "$(sha "$T/one/u.m")" "$(md5of "$T/one/u.m")"
  printf 'unit\tu.m#2\t%s\t%s\tnoarc\n' "$(sha "$T/two/u.m")" "$(md5of "$T/two/u.m")"
  printf 'send\tu.m\t2:16\tmessage\t+\tr\tR\ttyped\tR\nsend\tu.m#2\t2:17\tmessage\t+\tr\tR\ttyped\tR\n'
} >"$T/want"
[ "$rc" = 0 ] && cmp -s "$T/want" "$T/two.receipt" && sed -n 2p "$T/two.receipt" | grep '^libclang	clang version 22\.' >/dev/null &&
  pass 'receipt_is_exact: the header, two units of one name, and their rows' || { fail "receipt_is_exact: exit $rc"; diff "$T/want" "$T/two.receipt" || :; }
case $(ls -ln "$T/two.receipt") in -rw-r--r--*) pass receipt_mode ;; *) fail "receipt_mode: $(ls -ln "$T/two.receipt")" ;; esac

# Lengths on both sides of where MD5's padding takes one more block.
bad=
for n in 1 55 56 63 64 65 119 120 4096; do
  awk -v n="$n" 'BEGIN { for (i = 0; i < n; i++) printf "\n" }' >"$T/in/len.m"
  rm -f "$T/len"; own "$T/len" --unit "$T/in/len.m"
  [ "$rc" = 0 ] && [ "$(awk -F'\t' '$1 == "unit" { print $4 }' "$T/len")" = "$(md5of "$T/in/len.m")" ] || bad="$bad $n"
done
[ -z "$bad" ] && pass md5_matches_md5_tool || fail "md5_matches_md5_tool: at lengths$bad"

unit marker.m '# 1 "x.m"\nint x;\n';           refuses refuses_line_marker "$T/in/marker.m" 'marker\.m:1: .*directive'
unit line.m 'int x;\n#line 5\nint y;\n';       refuses 'refuses_line_marker: #line' "$T/in/line.m" 'line\.m:2: .*directive'
unit digraph.m 'int x;\n\n  %%:line 5\n';      refuses 'refuses_line_marker: %:line' "$T/in/digraph.m" 'digraph\.m:3: .*directive'
unit last.m 'int x;\n#';                       refuses 'refuses_line_marker: # alone, last' "$T/in/last.m" 'last\.m:2: .*directive'
unit after.m '/**/#line 77 "z.m"\nint x;\n';   refuses refuses_line_after_comment "$T/in/after.m" 'after\.m:1: .*directive'
unit lines.m '/*\n*/ #line 7\nint x;\n';       refuses 'refuses_line_after_comment: of two lines' "$T/in/lines.m" 'lines\.m:2: .*directive'
unit pragma.m '#pragma mark /* x\n#line 7\nint x; /* */\n'
refuses refuses_comment_opened_in_a_pragma "$T/in/pragma.m" 'pragma\.m:1: .*#pragma'
unit raw.m '#pragma mark R"(\n#line 77\n__attribute__((objc_root_class)) @interface R + (R *)r; @end\nvoid f(void) { [R r]; }\n/* )" */\n'
refuses refuses_raw_string_opened_in_a_pragma "$T/in/raw.m" 'raw\.m:1: .*#pragma'
# Bytes that a unit can't hold anywhere, literals included: `clang -E -P` leaves them only in a raw string, or `??/` in a
# string.
unit nul.m 'int x;\n/* \000 */\n';               refuses refuses_nul "$T/in/nul.m" 'nul\.m:2: a NUL byte; .*leave this unit out'
unit cr.m 'int x;\nint y;\r\n';                  refuses refuses_cr "$T/in/cr.m" 'cr\.m:2: a carriage return; .*leave this unit out'
unit splice.m 'int x;\nint \\\ny;\n';            refuses refuses_continued_line "$T/in/splice.m" 'splice\.m:2: a backslash continues this line; .*leave this unit out'
unit blank.m 'int x;\nint \\ \t\v\f\ny;\n';      refuses 'refuses_continued_line: whitespace after the backslash' "$T/in/blank.m" 'blank\.m:2: a backslash'
unit rawline.m 'char *r = R"(ab\\\ncd)";\n';     refuses 'refuses_continued_line: in a raw string' "$T/in/rawline.m" 'rawline\.m:1: a backslash'
unit trigraph.m 'char *t = "what??/";\n';        refuses refuses_trigraph "$T/in/trigraph.m" 'trigraph\.m:1: the trigraph \?\?/.*leave this unit out'
# hidden CASE OPENING CLOSING PATTERN: a #line and a send between them, which the tokens alone would not show
hidden() {
  unit hidden.m "$2#line 77\n__attribute__((objc_root_class)) @interface R + (R *)r; @end\nvoid f(void) { [R r]; }\n$3\n"
  refuses "refuses_hidden_line: $1" "$T/in/hidden.m" "hidden\\.m:$4"
}
hidden 'a NUL in a raw string' '#pragma mark R"(\000\n' '/* )" */' '1: a NUL'
hidden 'a NUL in a comment' '#pragma mark /* \000\n' '/* z */' '1: a NUL'
hidden 'a splice before #' '\\\n' '' '1: a backslash'
hidden 'a splice before #pragma' '\\\n#pragma mark R"(\n' '/* )" */' '1: a backslash'
hidden 'a raw string on a continued line' '#pragma mark x \\\n R"(\n' '/* )" */' '1: a backslash'
hidden 'a comment on a continued line' '#pragma mark x \\\n /* y\n' '/* z */' '1: a backslash'
hidden 'a continued #pragma' '#pragma \\\nmark R"(\n' '/* )" */' '1: a backslash'
hidden 'a space after the backslash' '#pragma mark x \\ \n R"(\n' '/* )" */' '1: a backslash'
hidden 'CRLF after the backslash' '#pragma mark x \\\t\r\n R"(\n' '/* )" */' '1: a carriage return'
hidden 'lines ending in CR' '#pragma mark R"(\r' '/* )" */' '1: a carriage return'
# The compiler reads a Unicode space as whitespace, so a # after it starts a directive.
hidden 'a Unicode space before #' '\302\240' '' '1: .*directive'
hidden 'a Unicode space before #pragma' '\302\240#pragma mark R"(\n' '/* )" */' '1: a token opened in a #pragma'
unit percent.m '%%\\\n:line 77\nint x;\n'; refuses 'refuses_hidden_line: a splice inside %:' "$T/in/percent.m" 'percent\.m:1: a backslash'
unit backslash.m '#pragma mark a \\ b #1 # 2\nint x;\n'
own "$T/backslash" --unit "$T/in/backslash.m"
[ "$rc" = 0 ] && pass 'a backslash or # inside a #pragma line is taken' || fail "a backslash or # inside a #pragma line: exit $rc"
: >"$T/in/empty.h"
unit include.m 'int x;\n#include "empty.h"\n'; refuses refuses_include "$T/in/include.m" 'include\.m:2: .*directive'
unit import.m 'int x;\n@import Foundation;\n'; refuses refuses_import_module "$T/in/import.m" 'import\.m:2: .*module'
unit module.m '#pragma clang module import Foundation\n'; refuses 'refuses_import_module: #pragma clang module' "$T/in/module.m" 'module\.m:1: .*module'
unit operator.m '\n_Pragma("clang module import Foundation")\n'; refuses 'refuses_import_module: _Pragma' "$T/in/operator.m" 'operator\.m:2: .*_Pragma'
unit error.m 'int x;\nint f(void) { return y; }\n'; refuses refuses_error_diagnostic "$T/in/error.m" 'error\.m:2:.*error: '
for a in objc_runtime_name __objc_runtime_name__; do
  unit renamed.m "\n__attribute__(($a(\"Z\"))) __attribute__((objc_root_class)) @interface R @end\n"
  refuses "refuses_runtime_name: $a" "$T/in/renamed.m" "renamed\\.m:2: .*$a"
done
unit 'a#2.m' 'int x;\n'; refuses refuses_bad_base_name "$T/in/a#2.m" 'a#2\.m'
unit 'a b.m' 'int x;\n'; refuses 'refuses_bad_base_name: a space' "$T/in/a b.m" 'a b\.m'
refuses refuses_missing_unit "$T/in/absent.m" 'absent\.m'
awk 'BEGIN { for (i = 0; i < 262144; i++) printf "%63s\n", "" }' >"$T/in/big.m"
own "$T/big" --unit "$T/in/big.m"; exact=$rc
echo >>"$T/in/big.m"
refuses refuses_over_16_mib "$T/in/big.m" 'big\.m.*16 MiB'
[ "$exact" = 0 ] && pass 'refuses_over_16_mib: 16 MiB is taken' || fail "refuses_over_16_mib: exit $exact at 16 MiB"
rm -f "$T/in/big.m"

unit string.m '/*\n#line 5\n@import X; objc_runtime_name _Pragma */\n#pragma pack(push, 4)\nchar *s = R"(\n#line 7\n)";\nchar *t = "objc_runtime_name";\n'
own "$T/string" --unit "$T/in/string.m"
[ "$rc" = 0 ] && pass directive_in_string_is_not_one || fail "directive_in_string_is_not_one: exit $rc"

# usage_*: exit 2, and nothing written
usage() {
  usage_case=$1; shift
  rc=0; "$DRYDOCK_OBJC" own-receipt "$@" 2>"$T/err" || rc=$?
  [ "$rc" = 2 ] && grep 'own-receipt' "$T/err" >/dev/null && [ ! -e "$T/none" ] && pass "usage_$usage_case" || fail "usage_$usage_case: exit $rc"
}
U=$T/one/u.m
usage no_prefix --sdk "$SDK" --unit "$U" --output "$T/none"
usage no_sdk --clang-prefix "$CLANG" --unit "$U" --output "$T/none"
usage no_unit --clang-prefix "$CLANG" --sdk "$SDK" --output "$T/none"
usage no_output --clang-prefix "$CLANG" --sdk "$SDK" --unit "$U"
usage unknown_option --clang-prefix "$CLANG" --sdk "$SDK" --unit "$U" --output "$T/none" --root "$T"
usage no_value --clang-prefix "$CLANG" --sdk "$SDK" --output "$T/none" --unit
usage two_outputs --clang-prefix "$CLANG" --sdk "$SDK" --unit "$U" --output "$T/none" --output "$T/none2"
usage arc_of_no_unit --clang-prefix "$CLANG" --sdk "$SDK" --unit "$U" --arc "$T/two/u.m" --output "$T/none"
echo kept >"$T/exists"
own "$T/exists" --unit "$U"
[ "$rc" = 2 ] && [ "$(cat "$T/exists")" = kept ] && pass usage_output_exists || fail "usage_output_exists: exit $rc"

[ "$fails" = 0 ] || { echo "objc-own-receipt-test: $fails failed"; exit 1; }
passed=1
echo 'PASS: objc-own-receipt-test.sh'
