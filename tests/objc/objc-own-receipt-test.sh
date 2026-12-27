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
NEXT=countByEnumeratingWithState:objects:count: LOOSE='a loop without braces can go on from here'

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
# spec: an object typed C<P> * has P's methods beside its class's own, and C can lack them; one that C or an ancestor declares, or
#       a protocol that one of them adopts, is C's
OF='-|blocked|a method of its protocols'
rows rows_qualified_class qualified <<R
2:5|message|?|applyStyle|$OF
2:21|message|?|based|$OF
2:32|message|?|applyStyle|$OF
2:48|message|?|applyStyle|$OF
2:80|message|-|hush|Argued|typed|Argued<Styled> *
2:64|message|?|applyStyle|$OF
3:7|property-get|?|list|$OF
3:13|subscript-get|?|objectForKeyedSubscript:|$OF
4:5|message|-|own|V|typed|V<Styled> *
4:14|message|-|taken|V|typed|V<Styled> *
4:25|message|-|deep|V|typed|V<Styled> *
4:35|message|-|shout|V|typed|V<Styled> *
4:46|message|-|own|V|typed|__kindof V<Styled> *
4:55|message|-|own|V|typed|SV *
5:5|message|-|fromCategory|V|typed|V<Styled> *
5:23|message|-|fromExtension|V|typed|V<Styled> *
5:42|message|-|description|V|typed|V<Styled> *
6:5|message|?|applyStyle|-|blocked|SV
6:22|message|+|applyStyle|V|typed|V
7:5|for-in|-|countByEnumeratingWithState:objects:count:|NSArray|typed|NSArray<Styled> *
7:23|for-in|-|countByEnumeratingWithState:objects:count:|NSArray|typed|NSArray<Styled> *
R
NOT='-|blocked|a direct method, called and not sent'
rows rows_direct_methods direct <<R
2:5|message|?|?|$NOT
3:5|message|?|?|$NOT
4:5|message|?|?|$NOT
5:7|property-set|?|?|$NOT
5:13|property-get|?|?|$NOT
6:7|property-get|?|?|$NOT
7:7|property-get|?|?|$NOT
8:7|property-get|?|?|$NOT
9:5|subscript-get|?|?|$NOT
10:5|message|?|?|$NOT
11:7|property-get|?|?|$NOT
12:5|message|?|?|$NOT
12:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
13:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
13:6|message|?|?|$NOT
20:28|message|?|?|$NOT
23:5|message|-|old|D|typed|D *
24:5|message|+|one|D|typed|D
25:7|property-get|-|sent|D|typed|D *
26:7|property-get|+|direct|D|typed|D
27:5|message|-|me|D|typed|D *
28:5|message|?|?|$NOT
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
rows rows_duplicates_kept unmodelled <<R
2:5|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
2:5|subscript-get|?|objectForKeyedSubscript:|-|blocked|id
3:5|for-in|-|$NEXT|NSArray|typed|NSArray *
3:21|message|?|description|-|blocked|id
3:21|for-in|?|$NEXT|-|blocked|$LOOSE
3:35|for-in|?|$NEXT|-|blocked|$LOOSE
R
rows rows_subscript_get_set_nested subscript <<R
2:5|subscript-get|-|objectForKeyedSubscript:|NSMutableDictionary|typed|NSMutableDictionary *
3:5|subscript-set|-|setObject:forKeyedSubscript:|NSMutableDictionary|typed|NSMutableDictionary *
4:5|subscript-get|-|objectForKeyedSubscript:|NSMutableDictionary|typed|NSMutableDictionary *
5:6|subscript-set|-|setObject:forKeyedSubscript:|NSMutableDictionary|typed|NSMutableDictionary *
6:5|subscript-get|-|objectForKeyedSubscript:|NSMutableDictionary|typed|NSMutableDictionary *
6:5|subscript-get|?|objectForKeyedSubscript:|-|blocked|id
7:5|subscript-set|-|setObject:atIndexedSubscript:|NSMutableArray|typed|NSMutableArray *
7:12|subscript-get|-|objectAtIndexedSubscript:|NSMutableArray|typed|NSMutableArray *
8:5|subscript-get|-|objectAtIndexedSubscript:|Grid|typed|Grid *
8:5|subscript-get|-|objectAtIndexedSubscript:|Grid|typed|Grid *
9:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|id
10:5|message|-|me|Grid|typed|Grid *
10:12|property-get|-|any|A|typed|A *
10:5|subscript-get|?|objectForKeyedSubscript:|-|blocked|id
11:5|subscript-get|-|objectForKeyedSubscript:|NSMutableDictionary|typed|NSMutableDictionary *
12:5|unmodelled|?|?|-|blocked|an unread expression
12:30|subscript-get|?|objectForKeyedSubscript:|-|blocked|read or written
12:30|subscript-set|?|setObject:forKeyedSubscript:|-|blocked|read or written
R
rows rows_subscript_index_types subscript-index <<R
2:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
3:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
4:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
5:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
6:5|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
7:5|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
8:5|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
9:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
9:9|property-get|-|k|Counted|typed|Counted *
10:5|subscript-get|?|?|-|blocked|no readable selector
10:9|property-get|-|k|Recounted|typed|Recounted *
11:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
11:9|property-get|-|level|Counted|typed|Counted *
12:5|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
12:9|property-get|-|key|Counted|typed|Counted *
13:5|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
13:7|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
14:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
14:7|message|-|count|NSArray|typed|NSArray *
R
UNCERTAIN='a property or subscript of no certain type'
rows rows_subscript_of_property subscript-property <<R
2:5|subscript-get|-|objectAtIndexedSubscript:|NSMutableArray|typed|NSMutableArray *
2:7|property-get|-|items|H|typed|H *
3:5|subscript-set|-|setObject:atIndexedSubscript:|NSMutableArray|typed|NSMutableArray *
3:7|property-get|-|items|H|typed|H *
4:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|$UNCERTAIN
4:7|property-get|-|items|H2|typed|H2 *
5:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|$UNCERTAIN
5:7|property-get|-|parts|H|typed|H *
6:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
6:7|property-get|-|list|H|typed|H *
7:5|subscript-get|-|objectAtIndexedSubscript:|NSMutableArray|typed|NSMutableArray *
7:7|property-get|-|list|H2|typed|H2 *
8:5|subscript-get|-|objectAtIndexedSubscript:|NSMutableArray|typed|NSMutableArray *
8:7|property-get|+|first|H|typed|H
8:13|property-get|-|items|H|typed|H *
9:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
9:7|property-get|-|listed|Listed|protocol|id<Listed>
10:5|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
10:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|id
10:7|property-get|-|map|H|typed|H *
11:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|id
11:7|property-get|-|thing|H|typed|H *
12:5|subscript-get|-|objectAtIndexedSubscript:|NSMutableArray|typed|NSMutableArray *
12:7|property-get|-|same|H|typed|H *
12:12|property-get|-|items|H|typed|H *
13:5|subscript-get|-|objectAtIndexedSubscript:|NSArray|typed|NSArray *
13:19|property-get|-|thing|H|typed|H *
14:5|subscript-get|-|objectAtIndexedSubscript:|NSMutableArray|typed|NSMutableArray *
14:8|property-get|-|items|H|typed|H *
18:29|subscript-get|?|objectAtIndexedSubscript:|-|blocked|$UNCERTAIN
15:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|$UNCERTAIN
15:7|property-get|-|tags|H2|typed|H2 *
18:35|property-get|?|items|-|blocked|super
19:35|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
19:40|property-get|-|map|H2|typed|H2 *
R
# The compiler looks for an id's method everywhere, so no protocol's answer is certain.
rows rows_subscript_of_id_has_no_type subscript-id <<R
2:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|id
2:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|$UNCERTAIN
3:5|subscript-get|?|objectForKeyedSubscript:|-|blocked|id
3:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|$UNCERTAIN
4:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|id
4:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|$UNCERTAIN
5:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|id
5:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|$UNCERTAIN
5:7|property-get|-|any|A|typed|A *
6:5|for-in|?|$NEXT|-|blocked|$UNCERTAIN
6:18|subscript-get|?|objectAtIndexedSubscript:|-|blocked|id
6:34|for-in|?|$NEXT|-|blocked|$UNCERTAIN
7:5|subscript-get|-|objectAtIndexedSubscript:|SubSections|protocol|id<SubSections>
7:5|subscript-get|-|objectAtIndexedSubscript:|NSMutableArray|typed|NSMutableArray *
8:5|for-in|-|$NEXT|NSMutableArray|typed|NSMutableArray *
8:18|subscript-get|-|objectAtIndexedSubscript:|SubSections|protocol|id<SubSections>
8:34|for-in|-|$NEXT|NSMutableArray|typed|NSMutableArray *
9:5|for-in|?|$NEXT|-|blocked|$UNCERTAIN
9:20|property-get|-|self|Kin2|typed|Kin2 *
9:36|for-in|?|$NEXT|-|blocked|$UNCERTAIN
10:5|for-in|-|$NEXT|Kin|typed|Kin *
10:20|property-get|-|selfish|Kin2|typed|Kin2 *
10:39|for-in|-|$NEXT|Kin|typed|Kin *
11:5|for-in|?|$NEXT|-|blocked|$UNCERTAIN
11:20|property-get|-|item|Box|typed|Box<Kin2 *> *
11:36|for-in|?|$NEXT|-|blocked|$UNCERTAIN
12:5|subscript-get|-|objectAtIndexedSubscript:|Box|typed|Box<Kin2 *> *
12:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|$UNCERTAIN
12:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|$UNCERTAIN
R
rows rows_subscript_of_call_is_blocked subscript-call <<R
-5:9|message|?|objectForKeyedSubscript:|-|blocked|id
2:5|subscript-get|?|objectForKeyedSubscript:|-|blocked|a call starts here too
2:5|unmodelled|?|?|-|blocked|a call of this expression's value
3:5|subscript-get|?|objectForKeyedSubscript:|-|blocked|a call starts here too
3:5|unmodelled|?|?|-|blocked|a call of this expression's value
3:15|property-get|-|map|M|typed|M *
4:5|subscript-get|?|objectForKeyedSubscript:|-|blocked|a call starts here too
4:5|unmodelled|?|?|-|blocked|a call of this expression's value
5:5|subscript-get|?|objectForKeyedSubscript:|-|blocked|a call starts here too
5:5|unmodelled|?|?|-|blocked|a call of this expression's value
5:50|property-get|-|map|M|typed|M *
6:5|subscript-get|?|objectAtIndexedSubscript:|-|blocked|a call starts here too
6:5|subscript-get|?|objectForKeyedSubscript:|-|blocked|a call starts here too
6:5|unmodelled|?|?|-|blocked|a call of this expression's value
7:5|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
7:7|property-get|-|map|M|typed|M *
R
rows rows_forin_brace forin-brace <<R
2:5|for-in|-|$NEXT|NSArray|typed|NSArray *
2:31|for-in|-|$NEXT|NSArray|typed|NSArray *
3:5|for-in|-|$NEXT|NSArray|typed|NSArray *
4:9|message|?|description|-|blocked|id
5:5|for-in|-|$NEXT|NSArray|typed|NSArray *
6:5|for-in|?|$NEXT|-|blocked|id
6:31|for-in|?|$NEXT|-|blocked|id
7:5|for-in|-|$NEXT|Quiet|protocol|id<Quiet>
7:31|for-in|-|$NEXT|Quiet|protocol|id<Quiet>
8:5|for-in|-|$NEXT|NSArray|typed|NSArray *
8:23|for-in|?|$NEXT|-|blocked|id
8:49|for-in|?|$NEXT|-|blocked|id
8:51|for-in|-|$NEXT|NSArray|typed|NSArray *
9:5|for-in|-|$NEXT|NSArray|typed|NSArray *
9:32|for-in|-|$NEXT|NSArray|typed|NSArray *
R
INSIDE='in a loop without braces'
rows rows_forin_shared_brace_is_blocked forin-shared <<R
2:5|for-in|-|$NEXT|NSArray|typed|NSArray *
2:21|for-in|?|$NEXT|-|blocked|$INSIDE
2:21|for-in|?|$NEXT|-|blocked|$LOOSE
2:47|for-in|?|$NEXT|-|blocked|$INSIDE
2:47|for-in|?|$NEXT|-|blocked|$LOOSE
R
rows rows_forin_do_while_body_is_blocked forin-do-while <<R
2:5|for-in|-|$NEXT|NSArray|typed|NSArray *
2:21|for-in|?|$NEXT|-|blocked|$LOOSE
2:26|for-in|?|$NEXT|-|blocked|$INSIDE
2:26|for-in|?|$NEXT|-|blocked|$LOOSE
2:52|for-in|?|$NEXT|-|blocked|$INSIDE
2:52|for-in|?|$NEXT|-|blocked|$LOOSE
2:65|property-get|-|isOn|A|typed|A *
2:65|for-in|?|$NEXT|-|blocked|$LOOSE
2:67|for-in|?|$NEXT|-|blocked|$LOOSE
R
{ for line in 3:isOn:40 4:isOn:40 5:n:39 6:isOn:40 7:level:43; do
    l=${line%%:*} last=${line##*:} getter=${line#*:}; getter=${getter%:*}
    echo "$l:9|for-in|-|$NEXT|NSArray|typed|NSArray *"
    echo "$l:31|property-get|-|$getter|A|typed|A *"
    for col in 25 31 "$last"; do echo "$l:$col|for-in|?|$NEXT|-|blocked|$LOOSE"; done
  done
  echo '7:38|message|-|me|A|typed|A *'
  echo "7:38|for-in|?|$NEXT|-|blocked|$LOOSE"
} >"$T/condition"
rows rows_forin_condition_property_is_blocked forin-condition <"$T/condition"
rows rows_forin_over_property forin-property <<R
2:5|for-in|-|$NEXT|NSArray|typed|NSArray *
2:20|property-get|-|items|F|typed|F *
2:37|for-in|-|$NEXT|NSArray|typed|NSArray *
3:5|for-in|?|$NEXT|-|blocked|$UNCERTAIN
3:20|property-get|-|items|F2|typed|F2 *
3:37|for-in|?|$NEXT|-|blocked|$UNCERTAIN
4:5|for-in|-|$NEXT|NSDictionary|typed|NSDictionary *
4:20|property-get|-|list|F2|typed|F2 *
4:36|for-in|-|$NEXT|NSDictionary|typed|NSDictionary *
5:5|for-in|?|$NEXT|-|blocked|id
5:18|subscript-get|-|objectForKeyedSubscript:|NSDictionary|typed|NSDictionary *
5:34|for-in|?|$NEXT|-|blocked|id
6:5|for-in|-|$NEXT|NSArray|typed|NSArray *
6:21|property-get|-|items|F|typed|F *
6:39|for-in|-|$NEXT|NSArray|typed|NSArray *
R
rows rows_forin_no_brace_is_blocked forin-loose <<R
2:5|for-in|-|$NEXT|NSArray|typed|NSArray *
2:21|unmodelled|?|?|-|blocked|a call of this expression's value
2:21|for-in|?|$NEXT|-|blocked|$LOOSE
2:26|for-in|?|$NEXT|-|blocked|$LOOSE
3:5|for-in|-|$NEXT|NSArray|typed|NSArray *
3:21|message|?|description|-|blocked|id
3:21|for-in|?|$NEXT|-|blocked|$LOOSE
3:35|for-in|?|$NEXT|-|blocked|$LOOSE
4:5|for-in|-|$NEXT|NSArray|typed|NSArray *
4:21|for-in|?|$NEXT|-|blocked|$LOOSE
4:27|property-get|-|isOn|A|typed|A *
4:27|for-in|?|$NEXT|-|blocked|$LOOSE
4:33|message|?|description|-|blocked|id
4:33|for-in|?|$NEXT|-|blocked|$LOOSE
4:59|property-set|-|setN:|A|typed|A *
4:59|for-in|?|$NEXT|-|blocked|$LOOSE
4:63|for-in|?|$NEXT|-|blocked|$LOOSE
5:5|for-in|-|$NEXT|NSArray|typed|NSArray *
5:21|for-in|?|$NEXT|-|blocked|$LOOSE
5:40|message|-|me|A|typed|A *
5:40|for-in|?|$NEXT|-|blocked|$LOOSE
5:48|for-in|?|$NEXT|-|blocked|$LOOSE
6:5|for-in|-|$NEXT|NSArray|typed|NSArray *
6:21|for-in|?|$NEXT|-|blocked|$LOOSE
6:30|property-get|-|isOn|A|typed|A *
6:30|for-in|?|$NEXT|-|blocked|$LOOSE
6:34|for-in|?|$NEXT|-|blocked|$INSIDE
6:34|for-in|?|$NEXT|-|blocked|$LOOSE
6:50|unmodelled|?|?|-|blocked|a call of this expression's value
6:50|for-in|?|$NEXT|-|blocked|$LOOSE
6:50|for-in|?|$NEXT|-|blocked|$LOOSE
6:55|for-in|?|$NEXT|-|blocked|$LOOSE
6:55|for-in|?|$NEXT|-|blocked|$LOOSE
7:5|for-in|-|$NEXT|NSArray|typed|NSArray *
7:21|unmodelled|?|?|-|blocked|a call of this expression's value
7:21|for-in|?|$NEXT|-|blocked|$LOOSE
7:24|for-in|?|$NEXT|-|blocked|$INSIDE
7:24|for-in|?|$NEXT|-|blocked|$LOOSE
7:42|message|-|me|A|typed|A *
7:42|for-in|?|$NEXT|-|blocked|$LOOSE
7:50|for-in|?|$NEXT|-|blocked|$INSIDE
7:50|for-in|?|$NEXT|-|blocked|$LOOSE
7:54|for-in|?|$NEXT|-|blocked|$LOOSE
R
rows rows_forin_empty_body forin-empty <<R
2:5|for-in|-|$NEXT|NSArray|typed|NSArray *
3:5|for-in|-|$NEXT|NSArray|typed|NSArray *
3:23|for-in|-|$NEXT|NSArray|typed|NSArray *
4:5|for-in|-|$NEXT|NSArray|typed|NSArray *
4:21|for-in|?|$NEXT|-|blocked|$INSIDE
4:21|for-in|?|$NEXT|-|blocked|$LOOSE
4:37|for-in|?|$NEXT|-|blocked|$LOOSE
R
rows rows_forin_continue forin-continue <<R
2:5|for-in|-|$NEXT|NSArray|typed|NSArray *
3:15|property-get|-|isOn|A|typed|A *
4:15|property-get|-|n|A|typed|A *
5:9|message|?|description|-|blocked|id
6:5|for-in|-|$NEXT|NSArray|typed|NSArray *
7:5|message|-|me|A|typed|A *
R
CLEANED="for-in|?|?|-|blocked|a cleanup function's call can be here"
rows rows_forin_cleanup forin-cleanup <<R
2:5|for-in|-|$NEXT|NSArray|typed|NSArray *
2:65|$CLEANED
3:5|for-in|-|$NEXT|NSArray|typed|NSArray *
3:59|message|-|count|NSArray|typed|NSArray *
3:70|$CLEANED
4:5|for-in|-|$NEXT|NSArray|typed|NSArray *
4:5|$CLEANED
5:5|for-in|-|$NEXT|NSArray|typed|NSArray *
5:53|message|-|count|NSArray|typed|NSArray *
5:53|$CLEANED
5:61|$CLEANED
6:5|for-in|-|$NEXT|NSArray|typed|NSArray *
6:23|for-in|-|$NEXT|NSArray|typed|NSArray *
6:83|$CLEANED
6:85|$CLEANED
7:5|for-in|-|$NEXT|NSArray|typed|NSArray *
7:23|for-in|-|$NEXT|NSArray|typed|NSArray *
7:41|for-in|-|$NEXT|NSArray|typed|NSArray *
7:85|$CLEANED
8:5|for-in|-|$NEXT|NSArray|typed|NSArray *
8:21|$CLEANED
8:77|for-in|?|$NEXT|-|blocked|$LOOSE
8:77|message|-|count|NSArray|typed|NSArray *
8:88|$CLEANED
9:49|for-in|-|$NEXT|NSArray|typed|NSArray *
9:67|for-in|-|$NEXT|NSArray|typed|NSArray *
10:5|for-in|-|$NEXT|NSArray|typed|NSArray *
10:23|message|-|cleanup|NSArray|typed|NSArray *
10:36|for-in|-|$NEXT|NSArray|typed|NSArray *
11:5|for-in|-|$NEXT|NSArray|typed|NSArray *
11:35|for-in|-|$NEXT|NSArray|typed|NSArray *
12:5|for-in|-|$NEXT|NSArray|typed|NSArray *
12:67|for-in|-|$NEXT|NSArray|typed|NSArray *
13:5|for-in|-|$NEXT|NSArray|typed|NSArray *
13:63|$CLEANED
14:5|for-in|-|$NEXT|NSArray|typed|NSArray *
14:78|$CLEANED
15:5|for-in|-|$NEXT|NSArray|typed|NSArray *
15:57|$CLEANED
16:5|for-in|-|$NEXT|NSArray|typed|NSArray *
16:65|$CLEANED
17:5|for-in|-|$NEXT|NSArray|typed|NSArray *
17:61|$CLEANED
18:5|for-in|-|$NEXT|NSArray|typed|NSArray *
18:21|$CLEANED
18:83|$CLEANED
19:5|for-in|-|$NEXT|NSArray|typed|NSArray *
19:21|$CLEANED
19:91|for-in|?|$NEXT|-|blocked|$LOOSE
19:91|message|-|count|NSArray|typed|NSArray *
19:104|$CLEANED
20:5|for-in|-|$NEXT|NSArray|typed|NSArray *
20:21|$CLEANED
20:128|$CLEANED
21:5|for-in|-|$NEXT|NSArray|typed|NSArray *
21:21|$CLEANED
21:83|$CLEANED
22:5|for-in|-|$NEXT|NSArray|typed|NSArray *
22:21|$CLEANED
22:90|for-in|?|$NEXT|-|blocked|$LOOSE
22:90|message|-|count|NSArray|typed|NSArray *
22:98|$CLEANED
23:5|for-in|-|$NEXT|NSArray|typed|NSArray *
23:21|$CLEANED
23:80|$CLEANED
24:5|for-in|-|$NEXT|NSArray|typed|NSArray *
24:21|$CLEANED
24:101|$CLEANED
25:5|for-in|-|$NEXT|NSArray|typed|NSArray *
25:21|$CLEANED
25:21|for-in|?|$NEXT|-|blocked|in a loop without braces
25:81|$CLEANED
25:81|$CLEANED
R
# spec: a pragma puts the attribute where no loop holds it, so a unit with one blocks all its loops
rows rows_forin_cleanup_by_pragma forin-cleanup-pragma <<R
2:5|for-in|-|$NEXT|NSArray|typed|NSArray *
2:41|$CLEANED
3:5|for-in|-|$NEXT|NSArray|typed|NSArray *
3:5|$CLEANED
4:5|for-in|-|$NEXT|NSArray|typed|NSArray *
4:21|$CLEANED
4:29|$CLEANED
4:21|message|-|count|NSArray|typed|NSArray *
7:26|for-in|-|$NEXT|NSArray|typed|NSArray *
7:44|$CLEANED
R
rows rows_protocol_methods protocol-methods <<'R'
2:5|message|-|maybe|Own|protocol|id<Own>
3:5|message|-|shout|Cast,Loud|protocol|id<Cast,Loud>
R
LC_ALL=C sort >"$T/want" <<'R'
protocol|protocol-methods.m|Cast|+|total|required
protocol|protocol-methods.m|Loud|-|cry|required
protocol|protocol-methods.m|Loud|-|shout|required
protocol|protocol-methods.m|Own|+|make|required
protocol|protocol-methods.m|Own|-|Far|inherits
protocol|protocol-methods.m|Own|-|Root|inherits
protocol|protocol-methods.m|Own|-|again|required
protocol|protocol-methods.m|Own|-|count|optional
protocol|protocol-methods.m|Own|-|isLit|required
protocol|protocol-methods.m|Own|-|light:|required
protocol|protocol-methods.m|Own|-|maybe|optional
protocol|protocol-methods.m|Own|-|take:and:|required
protocol|protocol-methods.m|Root|-|root|required
R
awk '/^protocol/ { gsub("\t", "|"); print } /^send/ { exit }' "$T/receipt" >"$T/got"
if cmp -s "$T/want" "$T/got"; then pass 'rows_protocol_methods: each named or inherited protocol, before the sends'
else fail 'rows_protocol_methods: the protocol rows'; diff "$T/want" "$T/got" || :; fi
rows rows_arc message --arc "$T/message.m" <<'R'
2:5|message|-|description|A|typed|A *
3:5|message|-|description|A|typed|A *
3:6|message|-|me|A|typed|A *
4:5|message|-|description|NSObject|typed|NSObject<Loud> *
5:5|message|-|me|A|typed|APointer
6:5|message|-|init|A|typed|A *
6:6|message|+|alloc|A|typed|A
R

# every_compiled_send_has_a_row: each fixture compiled and linked, every send that analyze finds in it looked up in the
# .dSYM's line table, and that position in the receipt; so too each call as the compiler emits it, before optimizing.
AG=$T/agree
mkdir -p "$AG/unit" "$AG/ir"
set --
for f in "$FX"/*.m; do
  preprocess "$f" "$AG/unit/${f##*/}" || fail "every_compiled_send_has_a_row: ${f##*/} does not preprocess"
  set -- "$@" --unit "$AG/unit/${f##*/}"
done
own "$AG/noarc" "$@"
for f in "$AG/unit"/*.m; do set -- "$@" --arc "$f"; done
own "$AG/arc" "$@"
# IR on stdin -> `UNIT LINE COLUMN SELECTOR front` for each send, ? for a selector that is not a literal
cat >"$T/ir.awk" <<'A'
/^@OBJC_METH_VAR_NAME_/ { s = $0; sub(/^[^"]*"/, "", s); sub(/\\00".*/, "", s); name[$1] = s }
/^@OBJC_SELECTOR_REFERENCES_/ { for (i = 2; i <= NF; i++) if ($i ~ /^@OBJC_METH_VAR_NAME_/) { v = $i; sub(/,$/, "", v); ref[$1] = v } }
/^define/ { split("", loaded) }
/ = load ptr, ptr @OBJC_SELECTOR_REFERENCES_/ { v = $6; sub(/,$/, "", v); loaded[$1] = v }
/call .*@objc_msgSend[A-Za-z0-9_]*\(/ && match($0, /!dbg ![0-9]+/) {
  at[++n] = substr($0, RSTART + 5, RLENGTH - 5)
  sub(/.*@objc_msgSend[A-Za-z0-9_]*\(/, ""); split($0, arg, ", ")
  sub(/\).*/, "", arg[2]); sub(/.* /, "", arg[2])
  if (arg[2] in loaded) sent[n] = loaded[arg[2]]
}
/^![0-9]+ = !DILocation/ {
  l = $0; sub(/.*line: /, "", l); line[$1] = l + 0
  c = 0; if (/column: /) { c = $0; sub(/.*column: /, "", c) } col[$1] = c + 0
}
END { for (i = 1; i <= n; i++) print unit, line[at[i]], col[at[i]], ((i in sent) ? name[ref[sent[i]]] : "?"), "front" }
A
# IR on stdin -> `UNIT LINE:COLUMN` for each call that isn't the runtime's or an intrinsic; an invoke's place is on its next line
cat >"$T/calls.awk" <<'A'
/^ .*(call|invoke) / { sub(/ \[ "clang\.arc.*\) \]/, ""); called = $0 !~ /@(objc_|llvm\.|_Block_|__objc_)/ }
/!dbg ![0-9]+/ && called && !/^define/ && match($0, /!dbg ![0-9]+/) { at[++n] = substr($0, RSTART + 5, RLENGTH - 5) }
!/(call|invoke) / || /!dbg/ { called = 0 }
/^![0-9]+ = !DILocation/ {
  l = $0; sub(/.*line: /, "", l); c = 0; if (/column: /) { c = $0; sub(/.*column: /, "", c) } place[$1] = l + 0 ":" c + 0
}
END { for (i = 1; i <= n; i++) print unit, place[at[i]] }
A
# The receipt, then those places -> each one where a send could close or take a selector, and `calls N`
cat >"$T/shared.awk" <<'A'
FNR == NR {
  if (split($0, f, "\t") < 9 || f[1] != "send") next
  p = f[2] SUBSEP f[3]; if (f[6] == "?") any[p] = 1
  n[p, f[6]]++; rows[p]++; only[p] = f[6]; if (f[8] != "blocked") closing[p] = closing[p] " " f[6]
  next
}
{ p = $1 SUBSEP $2; calls++; k = split(closing[p], s, " "); for (i = 1; i <= k; i++) if (!any[p] && n[p, s[i]] == 1) print $0, "is the place of", s[i] }
rows[p] == 1 && only[p] != "?" { print $0, "gives a lost selector", only[p] }
END { print "calls", calls + 0 }
A
# The .dSYM's line rows and the report's sends, as `ADDRESS SEQUENCE ...`, a send after the rows of its own address.
cat >"$T/lines.awk" <<'A'
/^ *name: "/ { unit = $0; sub(/^ *name: "/, "", unit); sub(/"$/, "", unit); sub(/.*\//, "", unit) }
/^0x[0-9a-f]+ / { printf "%s %08d R %s %s %s %s\n", substr($1, 3), ++n, unit, $2, $3, /end_sequence/ ? "end" : "-" }
A
cat >"$T/sites.awk" <<'A'
/"site": "0x/ {
  a = $0; sub(/.*"site": "0x/, "", a); sub(/".*/, "", a); while (length(a) < 16) a = "0" a
  s = "?"; if ($0 !~ /"selector": null/) { s = $0; sub(/.*"selector": "/, "", s); sub(/".*/, "", s) }
  print a, "99999999", "S", s
}
A
cat >"$T/place.awk" <<'A'
$3 == "R" { unit = $7 == "end" ? "" : $4; line = $5; col = $6 }
$3 == "S" { print (unit == "" ? "none" : unit), line + 0, col + 0, $4, "built" }
A
# The receipt, the compiler's own calls, then the built ones -> what disagrees, and `built B emitted E lost L loops P deallocs D`
cat >"$T/agree.awk" <<'A'
FNR == NR {
  if (split($0, f, "\t") < 9 || f[1] != "send") next
  p = f[2] SUBSEP f[3]; rows[p]++; row[p, f[6]] = 1; only[p] = f[6]
  if (f[6] == "?") any[p] = 1
  if (f[9] ~ /^a loop without braces/) loose[f[2]] = 1
  next
}
$2 == 0 || $3 == 0 { next }
{ p = $1 SUBSEP $2 ":" $3 }
$5 == "front" && $4 != "?" { real[p, $4] = 1; if (!((p, $4) in seen)) { seen[p, $4] = 1; kinds[p]++ } }
$4 == "?" {   # with one named row there, that row has to be the only selector the compiler sends from there
  if ($5 == "built") { lost++; if (rows[p] == 1 && only[p] != "?" && !(kinds[p] == 1 && ((p, only[p]) in real))) print $0, "a row names", only[p] }
  next
}
(p, $4) in row || p in any { compared[$5]++; next }
# A loop's later call may land where no send is: that credits nothing.
$4 == "countByEnumeratingWithState:objects:count:" && loose[$1] && !(p in rows) { loops++; next }
# ARC's own [super dealloc], at the method's }.
$4 == "dealloc" && arc && !(p in rows) { deallocs++; next }
{ print $0, "no row" }
END { print "built", compared["built"] + 0, "emitted", compared["front"] + 0, "lost", lost + 0, "loops", loops + 0, "deallocs", deallocs + 0 }
A
for flags in '-Os' '-O2' '-Os -fobjc-arc' '-O2 -fobjc-arc'; do
  agree_case="every_compiled_send_has_a_row: $flags" mode=noarc arc=0
  case $flags in *arc) mode=arc arc=1 ;; esac
  d=$AG/$(echo "$flags" | tr -d ' ')
  mkdir -p "$d/root" "$d/obj"
  for f in "$AG/unit"/*.m; do
    b=${f##*/}
    env -i PATH=/usr/bin:/bin "$CC" -w -fcommon $flags -gdwarf-5 -c "$f" -o "$d/obj/$b.o" || fail "$agree_case: $b does not compile"
    case $flags in -Os*)
      env -i PATH=/usr/bin:/bin "$CC" -w $flags -gdwarf-5 -Xclang -disable-llvm-passes -S -emit-llvm "$f" -o "$d/ir" &&
        awk -v unit="$b" -f "$T/ir.awk" "$d/ir" >>"$AG/ir/$mode" && awk -v unit="$b" -f "$T/calls.awk" "$d/ir" >>"$AG/ir/$mode.calls" ;;
    esac
  done
  if env -i PATH=/usr/bin:/bin "$CC" -dynamiclib -undefined dynamic_lookup "$d/obj"/*.o -framework Foundation -lobjc -o "$d/root/lib" &&
     "$DSYMUTIL" "$d/root/lib" -o "$d/lib.dSYM" 2>"$T/err" && "$DWARFDUMP" --debug-line "$d/lib.dSYM" >"$d/lines" &&
     "$DRYDOCK_OBJC" analyze --artifact "$d/root/lib" --root "$d/root" --references "$ROOT/reference/objc" --mode inventory \
       --report "$d/report" 2>"$T/err"; then :
  else fail "$agree_case: not built or not analyzed"; continue; fi
  { awk -f "$T/lines.awk" "$d/lines"; awk -f "$T/sites.awk" "$d/report"; } | LC_ALL=C sort | awk -f "$T/place.awk" >"$d/built"
  cat "$AG/ir/$mode" "$d/built" | awk -v arc="$arc" -f "$T/agree.awk" "$AG/$mode" - >"$d/result"
  # Floors, so that nothing looked up can't pass; ARC is where the analyzer loses selectors.
  sed '$d' "$d/result" >"$d/wrong"
  tail -1 "$d/result" | awk -v arc="$arc" '!($2 >= 240 && $4 >= 240 && (!arc || ($6 >= 5 && $10 >= 1))) { print "too few:", $0 }' >>"$d/wrong"
  echo "$agree_case: $(tail -1 "$d/result")"
  [ ! -s "$d/wrong" ] && pass "$agree_case" || { fail "$agree_case"; cat "$d/wrong"; }
done

# spec: a function inlined without debug information gives its own sends the place of its call, so where the compiler puts
#       a call, the receipt closes no send and gives none a selector
for mode in noarc arc; do
  awk -f "$T/shared.awk" "$AG/$mode" "$AG/ir/$mode.calls" >"$T/shared"
  if [ "$(sed '$d' "$T/shared" | wc -l | tr -d ' ')" = 0 ] && tail -1 "$T/shared" | awk '{ exit $2 < 180 }'
  then pass "no_call_shares_a_closing_place: $mode"; else fail "no_call_shares_a_closing_place: $mode"; sort -u "$T/shared"; fi
done

# typed_receivers_match_the_compilers: the receiver class that clang's own AST gives each subscript and loop. A type is
# `'WRITTEN'` or `'WRITTEN':'CANONICAL'`; a location without a line is on the last line printed.
cat >"$T/ast.awk" <<'A'
function where(s,  part, i, n) {   # sets FROM and TO, the ends of the range S
  from = ""; n = split(s, part, /[<>, ]+/)
  for (i = 1; i <= n; i++) if (part[i] ~ /:[0-9]+$/) {
    c = part[i]; sub(/.*:/, "", c)
    if (part[i] ~ /:[0-9]+:[0-9]+$/) { line = part[i]; sub(/:[0-9]+$/, "", line); sub(/.*:/, "", line) }
    to = line ":" c; if (from == "") from = to
  }
}
function class(s) {
  if (!match(s, /'[^']*'(:'[^']*')?/)) return "?"
  s = substr(s, RSTART + 1, RLENGTH - 2); sub(/.*':'/, "", s)
  gsub(/__kindof |const |__strong|__unsafe_unretained/, "", s); sub(/[ <*].*/, "", s)
  return s
}
{
  if (!match($0, /[A-Za-z]/)) next
  depth = RSTART; text = $0
  if (match($0, /<[^<>]*>( [^ '<>]+:[0-9]+)?/)) {
    range = substr($0, RSTART, RLENGTH); text = substr($0, RSTART + RLENGTH)
    name = range; sub(/.*>/, "", name); sub(/>.*/, "", range)
    where(range); start = from; end = to
    where(name); from = start; to = end   # a declaration's name can be on a later line than its range
  }
  # The receiver is a message's first child, and a loop's second.
  while (top && deep[top] >= depth) top--
  if (top && deep[top] == depth - 2 && ++child[top] == wanted[top]) {
    print unit, first[top], sel[top], class(text)
    if (wanted[top] == 2) print unit, last[top], sel[top], class(text)
  }
  loop = /ObjCForCollectionStmt/
  if (loop || (/ObjCMessageExpr/ && match($0, /selector=(objectAtIndexed|objectForKeyed|setObject:atIndexed|setObject:forKeyed)Subscript:/))) {
    sel[++top] = loop ? "countByEnumeratingWithState:objects:count:" : substr($0, RSTART + 9, RLENGTH - 9)
    deep[top] = depth; child[top] = 0; wanted[top] = 1 + loop; first[top] = from; last[top] = to
  }
}
A
cat >"$T/classes.awk" <<'A'
FNR == NR { real[$1, $2, $3] = real[$1, $2, $3] " " $4 " "; next }
$1 == "send" && $4 ~ /^(subscript|for-in)/ && $8 == "typed" {
  n++; if (!index(real[$2, $3, $6], " " $7 " ")) print $2, $3, $6, "is typed", $7, "but the compiler has", real[$2, $3, $6]
}
END { if (n < 60) print "too few:", n + 0 }
A
for mode in noarc arc; do
  arc_flag=-fobjc-arc; [ "$mode" = arc ] || arc_flag=-fno-objc-arc
  for f in "$AG/unit"/*.m; do
    env -i PATH=/usr/bin:/bin "$CC" -w -fblocks "$arc_flag" -Xclang -ast-dump -fsyntax-only "$f" |
      awk -v unit="${f##*/}" -f "$T/ast.awk"
  done >"$AG/real"
  awk -f "$T/classes.awk" "$AG/real" "$AG/$mode" >"$AG/classes"
  [ ! -s "$AG/classes" ] && pass "typed_receivers_match_the_compilers: $mode" || { fail "typed_receivers_match_the_compilers: $mode"; cat "$AG/classes"; }
done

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
  printf 'send\tu.m\t2:16\tmessage\t+\tr\tR\ttyped\tR\nsend\tu.m#2\t2:17\tmessage\t+\tr\tR\ttyped\tR\nend\t8\n'
} >"$T/want"
[ "$rc" = 0 ] && cmp -s "$T/want" "$T/two.receipt" && sed -n 2p "$T/two.receipt" | grep '^libclang	clang version 22\.' >/dev/null &&
  pass 'receipt_is_exact: the header, two units of one name, their rows, and how many lines that is' || { fail "receipt_is_exact: exit $rc"; diff "$T/want" "$T/two.receipt" || :; }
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
# With no method of its own these don't compile, so the compiler never looks elsewhere as it does for an id.
for a in 'id<P>' 'Class<P>' 'F *' '__kindof R *'; do
  unit lookup.m "$ROOTCLASS"'@class F; @protocol P @end\n@protocol Q - (R *)objectAtIndexedSubscript:(unsigned long)i; @end\n'"void f($a x) { x[0]; }\n"
  refuses "refuses_subscript_without_a_method: $a" "$T/in/lookup.m" 'lookup\.m:4:.*expected method to read array element not found'
done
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
