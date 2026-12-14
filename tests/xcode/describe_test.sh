#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode describe, inputs, settings and flags on the committed settings
#   fixtures and the three real projects (laid out as their skeletons), on mulle fixtures, and on projects generated
#   from them here, reading the JSON with lib/json-check.sh (sh and awk); with DRYDOCK_XCODE_GMALLOC=1 under macOS
#   guard malloc, SKIP (77) without it
# spec: drydock-xcode describe [settings options] --target T [--target T...] PROJECT.xcodeproj prints one JSON
#   document: {"schema":1,"xcode","configuration","sdk","arch","targets":[...]}, each target {"name","kind",
#   "directory","settings","unresolved","flags","sources","headers","resources"}, in that order, "kind" the family of
#   its product type by one table, "directory" being PROJECT_DIR, which relative arguments are relative to,
#   "unresolved" the built-ins left out for a missing --build-dir, --sdk-path or --developer-dir, each with its reason
#   naming the option, and no name a refusal names. For every settings fixture and target, run with the
#   same options: its settings are settings' output, each with its origin; its flags are flags' arguments, each with
#   the setting it came from, for exactly the languages its compiled sources use, keyed c, objective-c, c++,
#   objective-c++ in that order; its sources, headers and resources are inputs' entries for the target, in order,
#   a source with its language (from its file type, as each golden's compile shows it; null when not compiled) and
#   its COMPILER_FLAGS split into arguments as flags splits a value (and a '...' word, which settings-per-file's
#   golden pins), a header with its visibility, a resource with its variant. Refused, exit 1, nothing printed, with
#   the reason inputs, settings or flags (for a language a source uses) gives, or naming the source: a file type no
#   language, COMPILER_FLAGS that do not split or are not a string, or refer to a setting. A string not UTF-8 is
#   refused; output past the cap is refused. Usage errors exit 2. With --all-refusals, a target described prints the
#   same, and a refused one lists every refusal, the first the plain run's (but for the other languages it blocks,
#   one line naming each), nothing printed.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
LC_ALL=C; export LC_ALL
HERE=$(cd "$(dirname "$0")" && pwd)
FX=$HERE/fixtures
. "$HERE/lib/skeleton.sh"
. "$HERE/lib/chain.sh"
. "$HERE/lib/pending.sh"
. "$HERE/lib/first-line.sh"
JC=$HERE/lib/json-check.sh
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-describe.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
T=$(cd -P "$T" && pwd) || exit 1
. "$HERE/lib/gmalloc.sh"
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

B=$T/b S=$T/s D=$T/d B0=$T/b

# The JSON reader itself: what it accepts and refuses.
jc_ok() { printf '%s\n' "$1" | sh "$JC" >"$T/jc" 2>&1; }
if jc_ok '{"a":[1,-2.5e3,true,false,null,"x\u00e9\\\"\t"],"b":{},"c":[]}' &&
   [ "$(cat "$T/jc")" = "$(printf 'a/0\t1\na/1\t-2.5e3\na/2\ttrue\na/3\tfalse\na/4\tnull\na/5\t"x\\u00e9\\\\\\"\\t"\nb\t{}\nc\t[]')" ]
then pass "json-check reads a document and prints its leaves"
else flunk "json-check: $(cat "$T/jc")"; fi
jc_bad=0
for doc in '{"a":1,}' '[1,]' '{"a":1,"a":2}' '{"a" 1}' '[01]' '"\x"' '[1] 2' '{' "$(printf '"a\tb"')" '[tru]' '}' ''; do
  jc_ok "$doc" && { flunk "json-check accepts $doc"; jc_bad=1; }
done
[ "$jc_bad" = 0 ] && pass "json-check refuses a trailing comma, a key twice, a missing colon, 01, a bad escape, a raw tab, trailing text"

# A line with the four host paths made tokens again, longest first.
tokens() {  # W
  awk -v w="$1" -v b="$B" -v s="$S" -v d="$D" '
    function rep(str, from, to,   out, i) {
      out = ""
      while ((i = index(str, from)) > 0) { out = out substr(str, 1, i - 1) to; str = substr(str, i + length(from)) }
      return out str
    }
    { print rep(rep(rep(rep($0, w, "@PROJECT@"), b, "@BUILD@"), s, "@SDK@"), d, "@DEVELOPER@") }'
}
# ESC_AWK: esc(s), s as a JSON string as inputs writes one: " and \ escaped, a control character \u00xx.
ESC_AWK='BEGIN { for (c = 1; c <= 31; c++) code[sprintf("%c", c)] = c }
  function esc(s,   o, i, c) {
    o = ""
    for (i = 1; i <= length(s); i++) {
      c = substr(s, i, 1)
      if (c == "\"" || c == "\\") o = o "\\" c
      else if (c in code) o = o sprintf("\\u%04x", code[c])
      else o = o c
    }
    return "\"" o "\""
  }'

# project_set W LINES: the project-level configurations of W's project set LINES (pbxproj text, \n-separated).
project_set() {
  "$X" plist-dump "$1/project.xcodeproj/project.pbxproj" >"$T/dump" || return 1
  awk -F'\t' '
    $1 == "rootObject" { root = $3 }
    { v[$1] = $3 }
    END {
      list = v["objects/" root "/buildConfigurationList"]
      for (i = 0; ("objects/" list "/buildConfigurations/" i) in v; i++) print v["objects/" list "/buildConfigurations/" i]
    }' "$T/dump" >"$T/pcfg" || return 1
  [ -s "$T/pcfg" ] || return 1
  awk -v ids="$(tr '\n' ' ' <"$T/pcfg")" -v lines="$2" '
    BEGIN { n = split(ids, id, " "); for (i = 1; i <= n; i++) want[id[i]] = 1; nl = split(lines, l, "\n") }
    ($1 in want) && /= \{$/ { on = 1 }
    on && /buildSettings = \{/ {
      print
      for (i = 1; i <= nl; i++) print "\t\t\t\t" l[i]
      on = 0; done++; next
    }
    { print }
    END { if (done != n) exit 1 }' "$1/project.xcodeproj/project.pbxproj" >"$T/pbx" || return 1
  cp "$T/pbx" "$1/project.xcodeproj/project.pbxproj"
}
# lay NAME: the fixture copied (or laid out as its skeleton) to $T/w/NAME, W its real path; a copy's project-level
# configurations are given the capture's ARCHS = x86_64 and C and C++ standards, as flags_test.sh lays them, while
# the real projects, which set them, are laid out as they are.
lay_plain() {
  if [ -f "$FX/$1/skeleton.txt" ]; then
    rm -rf "$T/w/$1" && mkdir -p "$T/w" && lay_skeleton "$FX/$1" "$T/w/$1" || return 1
    B=$B0 W=$(cd -P "$T/w/$1" && pwd)
  else lay_copy "$1"; fi
}
lay() {
  lay_plain "$1" || return 1
  [ -f "$FX/$1/skeleton.txt" ] ||
    project_set "$W" 'ARCHS = x86_64;'
}

# run VERB W ARGS...: rc, $T/raw, $T/out (tokens), $T/err.
run() {
  _v=$1 _w=$2; shift 2
  rc=0
  limit 60 "$X" "$_v" "$@" >"$T/raw" 2>"$T/err" || rc=$?
  tokens "$_w" <"$T/raw" >"$T/out"
}
# flat: $T/out read by json-check into $T/flat; 1 if it does not parse.
flat() { sh "$JC" <"$T/out" >"$T/flat" 2>"$T/jcerr"; }
# section PREFIX FIELD < flat: the tokens of PREFIX/N/FIELD, N counting from 0, each line N<TAB>TOKEN.
section() {
  awk -F'\t' -v pre="$1/" -v field="$2" 'index($1, pre) == 1 {
      r = substr($1, length(pre) + 1); n = r; sub(/\/.*/, "", n); f = substr(r, length(n) + 2)
      if (n ~ /^[0-9]+$/ && f == field) print n "\t" substr($0, length($1) + 2)
    }'
}

# The languages Xcode compiled each of the goldens' sources in, by extension: the test's own rule, checked below
# against every golden's -x.
lang_of_ext() {
  case $1 in (*.c) echo '"c"' ;; (*.m) echo '"objective-c"' ;; (*.mm) echo '"objective-c++"' ;; (*.cpp) echo '"c++"' ;;
    (*) echo '"?"' ;; esac
}
# Per-file COMPILER_FLAGS the fixtures hold: FIXTURE SOURCE, then the arguments |-separated; the test checks each
# fixture holding COMPILER_FLAGS is listed.
PER_FILE='settings-per-file main.c -DPER_FILE=1|-DSPACED=a b'

# expect_entries FIXTURE INPUTS_FLAT TARGET: writes $T/want, the describe leaves the target's sources,
# headers and resources should give, from inputs' entries, and $T/langs, the languages its sources use in order.
expect_entries() {
  _fx=$1 _in=$2 _t=$3
  : >"$T/want"
  section "targets/$_t/sources" kind <"$_in" >"$T/k"
  section "targets/$_t/sources" path <"$_in" >"$T/p"
  : >"$T/used"
  while IFS='	' read -r _n kind && IFS='	' read -r _n2 p <&3; do
    echo "targets/0/sources/$_n/path	$p" >>"$T/want"
    if [ "$kind" = '"source"' ]; then
      l=$(lang_of_ext "$(echo "$p" | tr -d '"')")
      echo "$l" >>"$T/used"
    else l=null; fi
    echo "targets/0/sources/$_n/language	$l" >>"$T/want"
    _pf=
    _base=$(echo "$p" | tr -d '"')
    for e in "$PER_FILE"; do
      case $e in ("$_fx $_base "*) _pf=${e#"$_fx $_base "} ;; esac
    done
    if [ -n "$_pf" ]; then
      echo "$_pf" | tr '|' '\n' | awk -v n="$_n" "$ESC_AWK"'{ print "targets/0/sources/" n "/flags/" NR - 1 "\t" esc($0) }' >>"$T/want"
    else echo "targets/0/sources/$_n/flags	[]" >>"$T/want"; fi
  done <"$T/k" 3<"$T/p"
  [ -s "$T/k" ] || echo "targets/0/sources	[]" >>"$T/want"
  section "targets/$_t/headers" path <"$_in" | awk -F'\t' '{ print "targets/0/headers/" $1 "/path\t" $2; print "targets/0/headers/" $1 "/visibility\tVIS" }' >"$T/h"
  [ -s "$T/h" ] && cat "$T/h" >>"$T/want" || echo "targets/0/headers	[]" >>"$T/want"
  section "targets/$_t/resources" kind <"$_in" >"$T/k"
  section "targets/$_t/resources" path <"$_in" >"$T/p"
  while IFS='	' read -r _n kind && IFS='	' read -r _n2 p <&3; do
    echo "targets/0/resources/$_n/path	$p" >>"$T/want"
    if [ "$kind" = '"variant"' ]; then
      v=$(echo "$p" | tr -d '"' | awk -F/ '{ for (i = NF - 1; i >= 1; i--) if ($i ~ /\.lproj$/) { sub(/\.lproj$/, "", $i); print "\"" $i "\""; exit } }')
    else v=null; fi
    echo "targets/0/resources/$_n/variant	$v" >>"$T/want"
  done <"$T/k" 3<"$T/p"
  [ -s "$T/k" ] || echo "targets/0/resources	[]" >>"$T/want"
  : >"$T/langs"
  for l in '"c"' '"objective-c"' '"c++"' '"objective-c++"'; do grep -qxF "$l" "$T/used" && echo "$l" | tr -d '"' >>"$T/langs"; done
  return 0
}

# The kind of each product type: describe's table, written out.
KINDS='com.apple.product-type.application application
com.apple.product-type.framework framework
com.apple.product-type.library.static static-library
com.apple.product-type.library.dynamic dynamic-library
com.apple.product-type.bundle bundle
com.apple.product-type.tool tool
com.apple.product-type.bundle.unit-test unit-test'
kind_of() { echo "$KINDS" | awk -v t="$1" '$1 == t { print $2 }'; }
# ptype W TARGET: the productType of W's native target TARGET.
ptype() {
  "$X" plist-dump "$1/project.xcodeproj/project.pbxproj" | awk -F'\t' -v t="$2" '
    { split($1, k, "/") }
    k[1] == "objects" && k[3] == "isa" && $3 == "PBXNativeTarget" { native[k[2]] = 1 }
    k[1] == "objects" && k[3] == "name" && $3 == t { named[k[2]] = 1 }
    k[1] == "objects" && k[3] == "productType" { type[k[2]] = $3 }
    END { for (id in native) if (id in named) print type[id] }'
}

# check_target FIXTURE TARGET OPTS... (after lay): describe compared with inputs, settings and flags. Sets ok=1 when
# describe printed and agreed, ok=2 when it was refused as it should be, else flunks.
check_target() {
  _fx=$1 _t=$2; shift 2
  ok=0
  rc=0
  limit 60 "$X" inputs --project "$W/project.xcodeproj" --target "$_t" --output "$T/in.json" >/dev/null 2>"$T/ierr" || rc=$?
  irc=$rc
  run settings "$W" "$@" --target "$_t" "$W/project.xcodeproj"; src=$rc
  cp "$T/out" "$T/settings"; cp "$T/err" "$T/serr"
  run describe "$W" "$@" --target "$_t" "$W/project.xcodeproj"; drc=$rc
  cp "$T/out" "$T/dout"; cp "$T/err" "$T/derr"; cp "$T/raw" "$T/draw"
  run describe "$W" --all-refusals "$@" --target "$_t" "$W/project.xcodeproj"; crc=$rc
  cp "$T/err" "$T/cerr"; cp "$T/raw" "$T/craw"
  if [ "$drc" = 0 ]; then
    [ "$crc" = 0 ] && cmp -s "$T/craw" "$T/draw" && cmp -s "$T/cerr" "$T/derr" && ident=$((ident + 1)) ||
      flunk "$_fx $_t: described, but --all-refusals: exit $crc, $(cut -c1-200 "$T/cerr")"
  elif [ "$crc" = 1 ] && [ ! -s "$T/craw" ] && first_line "$(cat "$T/derr")" "$(sed -n 1p "$T/cerr")"; then nfirst=$((nfirst + 1))
  else flunk "$_fx $_t: --all-refusals: exit $crc, $(wc -c <"$T/craw") bytes, line 1 $(sed -n 1p "$T/cerr" | cut -c1-200), not $(cut -c1-200 "$T/derr")"; fi
  refused_as() {  # ERRFILE WHAT
    if [ "$drc" = 1 ] && [ ! -s "$T/draw" ] && cmp -s "$1" "$T/derr"; then ok=2
    else flunk "$_fx $_t: $2 refuses ($(cut -c1-200 "$1")), describe: exit $drc, $(wc -c <"$T/draw") bytes, $(cut -c1-200 "$T/derr")"; fi
  }
  if [ "$irc" != 0 ]; then refused_as "$T/ierr" inputs; return; fi
  if [ "$src" != 0 ]; then refused_as "$T/serr" settings; return; fi
  run settings "$W" --origins "$@" --target "$_t" "$W/project.xcodeproj"
  [ "$rc" = 0 ] || { flunk "$_fx $_t: settings --origins: exit $rc, $(cut -c1-200 "$T/err")"; return; }
  cp "$T/out" "$T/sorig"
  tokens "$W" <"$T/in.json" >"$T/in.tok"
  sh "$JC" <"$T/in.tok" >"$T/inflat" || { flunk "$_fx $_t: inputs' JSON does not parse"; return; }
  expect_entries "$_fx" "$T/inflat" "$_t"
  grep -qxF '"?"' "$T/used" && { flunk "$_fx $_t: a source whose extension the test has no language for"; return; }
  # flags for each language used: the first refusal is describe's.
  : >"$T/fwant"
  while read -r l; do
    run flags "$W" "$@" --target "$_t" --language "$l" "$W/project.xcodeproj"
    if [ "$rc" != 0 ]; then refused_as "$T/err" "flags $l"; return; fi
    cp "$T/out" "$T/fplain"
    run flags "$W" --origins "$@" --target "$_t" --language "$l" "$W/project.xcodeproj"
    [ "$rc" = 0 ] || { flunk "$_fx $_t: flags --origins $l: exit $rc, $(cut -c1-200 "$T/err")"; return; }
    # ARG<TAB>SETTING: the setting is after the last tab, as no setting's name holds one.
    awk '{ sub(/\t[^\t]*$/, ""); print }' "$T/out" | cmp -s - "$T/fplain" ||
      { flunk "$_fx $_t: flags --origins $l gives other arguments than flags"; return; }
    awk -v l="$l" "$ESC_AWK"'{
        i = match($0, /\t[^\t]*$/)
        print "targets/0/flags/" l "/" NR - 1 "/arg\t" esc(substr($0, 1, i - 1))
        print "targets/0/flags/" l "/" NR - 1 "/setting\t" esc(substr($0, i + 1))
      }' "$T/out" >>"$T/fwant"
  done <"$T/langs"
  [ -s "$T/langs" ] || echo "targets/0/flags	{}" >"$T/fwant"
  if [ "$drc" != 0 ]; then flunk "$_fx $_t: describe exit $drc, $(cut -c1-300 "$T/derr")"; return; fi
  cp "$T/dout" "$T/out"
  flat || { flunk "$_fx $_t: describe's JSON does not parse: $(cat "$T/jcerr")"; return; }
  # The document's head and the target's keys, in order.
  _sdk=macosx _cfg=
  while [ $# -gt 0 ]; do case $1 in (--configuration) _cfg=$2; shift ;; (--sdk) _sdk=$2; shift ;; esac; shift; done
  head -7 "$T/flat" >"$T/head"
  _pt=$(ptype "$W" "$_t")
  echo "$_pt" >>"$T/ptypes"
  printf 'schema\t1\nxcode\t"27"\nconfiguration\t"%s"\nsdk\t"%s"\narch\t"x86_64"\ntargets/0/name\t"%s"\ntargets/0/kind\t"%s"\n' \
    "$_cfg" "$_sdk" "$_t" "$(kind_of "$_pt")" >"$T/hwant"
  cmp -s "$T/head" "$T/hwant" || { flunk "$_fx $_t: the head is not $(tr '\n\t' '  ' <"$T/hwant"): $(tr '\n\t' '  ' <"$T/head")"; return; }
  [ "$(awk -F'\t' '{ split($1, p, "/") } p[1] == "targets" { k = p[3]; if (k != last) printf "%s ", k; last = k }' "$T/flat")" = \
    "name kind directory settings unresolved flags sources headers resources " ] || { flunk "$_fx $_t: the target's keys are not in order"; return; }
  # Every option given, nothing is left unresolved: not the names the defaults table refuses for the product type.
  grep -qxF 'targets/0/unresolved	[]' "$T/flat" ||
    { flunk "$_fx $_t: every option given, unresolved is not []: $(grep unresolved "$T/flat" | head -3 | tr '\n\t' '  ')"; return; }
  # The directory relative arguments are relative to: the project's, PROJECT_DIR, where Xcode runs each compile.
  grep -qxF 'targets/0/directory	"@PROJECT@"' "$T/flat" &&
    grep -qxF 'targets/0/settings/PROJECT_DIR/value	"@PROJECT@"' "$T/flat" ||
    { flunk "$_fx $_t: the directory is not PROJECT_DIR, @PROJECT@: $(grep -e '^targets/0/directory' -e '/PROJECT_DIR/value' "$T/flat" | tr '\n\t' '  ')"; return; }
  # settings: settings' lines, each with an origin.
  awk "$ESC_AWK"'{ i = index($0, " = "); print "targets/0/settings/" substr($0, 1, i - 1) "/value\t" esc(substr($0, i + 3)) }' \
    "$T/settings" >"$T/swant"
  grep '^targets/0/settings/[^/]*/value	' "$T/flat" >"$T/sgot"
  cmp -s "$T/swant" "$T/sgot" || { flunk "$_fx $_t: settings differ: $(diff "$T/swant" "$T/sgot" | head -6 | tr '\n' ' ')"; return; }
  # Each origin is the one settings --origins prints for the setting, whose names and values are settings' own.
  awk -F'\t' '{ print $1 " = " substr($0, length($1 $2) + 3) }' "$T/sorig" | cmp -s - "$T/settings" ||
    { flunk "$_fx $_t: settings --origins gives other settings than settings"; return; }
  awk -F'\t' "$ESC_AWK"'{ print "targets/0/settings/" $1 "/origin\t" esc($2) }' "$T/sorig" >"$T/owant"
  grep '^targets/0/settings/[^/]*/origin	' "$T/flat" >"$T/ogot"
  cmp -s "$T/owant" "$T/ogot" || { flunk "$_fx $_t: origins differ: $(diff "$T/owant" "$T/ogot" | head -6 | tr '\n' ' ')"; return; }
  [ "$(grep -c '^targets/0/settings/' "$T/flat")" = $(($(wc -l <"$T/swant") * 2)) ] ||
    { flunk "$_fx $_t: settings hold more than a value and an origin each"; return; }
  # flags: flags' arguments, each with the setting flags --origins pairs it with, builtin or one flags translates.
  # Not every such setting is among the target's settings: one left unset (CLANG_WARN_COMMA) gives its argument
  # (-Wno-comma) with no value to print; the pins below check that a setting with a value is.
  grep -E '^targets/0/flags(/[^/]*/[0-9]+/(arg|setting)	|	\{\}$)' "$T/flat" >"$T/fgot"
  cmp -s "$T/fwant" "$T/fgot" || { flunk "$_fx $_t: flags differ: $(diff "$T/fwant" "$T/fgot" | head -6 | tr '\n' ' ')"; return; }
  sed -n 's/^targets\/0\/flags\/[^/]*\/[0-9]*\/setting	"\(.*\)"$/\1/p' "$T/flat" | sort -u >"$T/fset"
  # shellcheck disable=SC2046
  [ -s "$T/fset" ] && "$X" classify $(grep -v '^builtin$' "$T/fset") | grep -v '	translated$' >"$T/fbad" &&
    { flunk "$_fx $_t: an argument from a setting flags does not translate: $(cat "$T/fbad")"; return; }
  # sources, headers, resources: inputs' entries.
  awk -F'\t' '$1 ~ /^targets\/0\/(sources|headers|resources)/ {
      if ($1 ~ /^targets\/0\/headers\/[0-9]+\/visibility$/ && $2 ~ /^"(public|private|project)"$/) $0 = $1 "\tVIS"
      print
    }' "$T/flat" >"$T/egot"
  cmp -s "$T/want" "$T/egot" || { flunk "$_fx $_t: entries differ from inputs': $(diff "$T/want" "$T/egot" | head -6 | tr '\n' ' ')"; return; }
  ok=1
}

# Every settings fixture's targets, each with the configuration of its settings golden.
n=0 nref=0 ident=0 nfirst=0
: >"$T/described"
: >"$T/ptypes"
: >"$T/targets"
for d in "$FX"/*/; do
  name=$(basename "$d")
  pending "$name" && continue
  [ -f "$d/exit.settings" ] || continue
  lay "$name" || { flunk "$name: could not lay it out"; continue; }
  x=
  [ -f "$d/skeleton.txt" ] && x='--xcode 27'
  for g in "$d"golden.settings.*.txt; do
    [ -f "$g" ] || continue
    tc=${g#"$d"golden.settings.}; tc=${tc%.txt}
    c=${tc##*.} t=${tc%.*}
    # shellcheck disable=SC2086
    check_target "$name" "$t" $x --configuration "$c" --arch x86_64 --build-dir "$B" --sdk-path "$S" --developer-dir "$D"
    echo "$name $t $c $x" >>"$T/targets"
    case $ok in
      (1) n=$((n + 1)); cp "$T/flat" "$T/flat.$name.$t"; echo "$name $t" >>"$T/described" ;;
      (2) nref=$((nref + 1)); echo "refused as its tools refuse: $name $t: $(cut -c1-160 "$T/derr")" ;;
    esac
  done
done
[ "$n" -ge 20 ] && pass "$n settings fixture targets described as inputs, settings and flags give them; $nref refused as they refuse" ||
  flunk "only $n settings fixture targets described (want 20 or more)"
[ "$ident" = "$n" ] && [ "$nfirst" = "$nref" ] && [ "$n" -gt 0 ] && [ "$nref" -gt 0 ] &&
  pass "--all-refusals: the $ident described print the same; of the $nref refused, line 1 is the plain run's refusal" ||
  flunk "--all-refusals: $ident of $n the same, $nfirst of $nref with the plain run's line 1"
# kind: the table's, for each product type the fixtures describe, and every product type they hold is in it.
[ "$(sort -u "$T/ptypes")" = "$(echo "$KINDS" | cut -d' ' -f1 | sort)" ] &&
  pass "the targets described above are of each product type the table holds a kind for" ||
  flunk "the product types described above: $(sort -u "$T/ptypes" | tr '\n' ' ')"
# The table, row by row: mulle-header-visibility's Lib, which compiles nothing, made each product type. Those whose
# defaults drydock checked are described with the row's kind; the others refused, as settings refuses them.
lay mulle-header-visibility
cp "$W/project.xcodeproj/project.pbxproj" "$T/mhv.pbx"
nk=0
while read -r pt k; do
  sed "s/productType = \"*com.apple.product-type.library.static\"*;/productType = \"$pt\";/" "$T/mhv.pbx" >"$W/project.xcodeproj/project.pbxproj"
  [ "$(ptype "$W" Lib)" = "$pt" ] || { flunk "kind $k: could not make Lib a $pt"; continue; }
  run settings "$W" --xcode 27 --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"; src=$rc
  run describe "$W" --xcode 27 --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
  if [ "$src" = 0 ]; then
    flat && grep -qxF "targets/0/kind	\"$k\"" "$T/flat" && nk=$((nk + 1)) && pass "a $pt is $k" ||
      flunk "a $pt: exit $rc, not $k: $(cut -c1-200 "$T/err") $(grep kind "$T/flat")"
  else
    [ "$rc" = 1 ] && grep -qF "is a $pt; drydock checked" "$T/err" && pass "a $pt ($k) is refused as settings refuses it" ||
      flunk "a $pt: settings refuses it, describe: exit $rc, $(cut -c1-200 "$T/err")"
  fi
done <<EOF
$KINDS
EOF
[ "$nk" = 7 ] && pass "7 product types described with their kind" || flunk "$nk product types described with their kind, not 7"
sed -n 's/.*productType = "*\([^";]*\)"*;.*/\1/p' "$FX"/*/project.xcodeproj/project.pbxproj | sort -u >"$T/allpt"
[ "$(wc -l <"$T/allpt" | tr -d ' ')" -ge 5 ] || flunk "only $(wc -l <"$T/allpt") product types read off the fixtures"
while read -r pt; do
  [ -n "$(kind_of "$pt")" ] && pass "product type $pt is $(kind_of "$pt")" || flunk "product type $pt has no kind in the table"
done <"$T/allpt"
grep -qx 'settings-per-file Lib' "$T/described" && grep -qx 'settings-objc Arc' "$T/described" &&
  grep -qx 'settings-empty Lib' "$T/described" && pass "settings-per-file, settings-objc and settings-empty among them" ||
  flunk "settings-per-file, settings-objc or settings-empty not described"
# A spaced or quoted argument is one JSON string, as flags prints it on one line: settings-spaced's, laid out under
# 'with space' as its capture.txt says, and settings-quotes'.
while read -r f t a; do
  [ -f "$T/flat.$f.$t" ] && awk -F'\t' -v a="$a" '$1 ~ /^targets\/0\/flags\/c\/[0-9]+\/arg$/ && $2 == a { found = 1 }
      END { exit !found }' "$T/flat.$f.$t" && pass "$f $t: $a one argument in describe's flags" ||
    flunk "$f $t: $a not one argument in describe's flags"
done <<'EOF'
settings-spaced Lib "-DDIR=@PROJECT@"
settings-spaced Lib "-I@PROJECT@/inc"
settings-spaced Lib "-I@BUILD@/Release/include"
settings-spaced Lib "-F@BUILD@/Release"
settings-quotes Lib "-DA=x y"
settings-quotes Lib "-DS=q r"
EOF
# The fixtures holding COMPILER_FLAGS are those PER_FILE names, or hold them in no Sources phase.
for f in $(grep -l '[^_]COMPILER_FLAGS = ' "$FX"/*/project.xcodeproj/project.pbxproj); do
  f=${f#"$FX/"}; f=${f%%/*}
  case $f in (settings-per-file|mulle-header-visibility) ;; (*) flunk "$f holds COMPILER_FLAGS PER_FILE does not list" ;; esac
done
grep -qF "COMPILER_FLAGS = \"-DPER_FILE=1 '-DSPACED=a b'\";" "$FX/settings-per-file/project.xcodeproj/project.pbxproj" &&
  grep -qxF -e '-DSPACED=a b' "$FX/settings-per-file/golden.flags.Lib.c.txt" &&
  pass "settings-per-file's COMPILER_FLAGS are PER_FILE's, and its golden compile holds '-DSPACED=a b' as one argument" ||
  flunk "settings-per-file's COMPILER_FLAGS or golden are not as PER_FILE says"

# The language rule against the goldens: each golden.flags.T.L.txt compiles one source, -x L; describe gives it L.
ng=0
for g in "$FX"/settings-*/golden.flags.*.txt; do
  f=${g#"$FX/"}; f=${f%%/*}
  pending "$f" && continue
  pending_flags "$f/${g##*/}" && continue
  tl=${g##*/golden.flags.}; tl=${tl%.txt}; t=${tl%%.*} l=${tl#*.}
  src=$(tail -1 "$g"); src=${src#@PROJECT@/}
  [ "$(sed -n 2p "$g")" = -x ] && [ "$(sed -n 3p "$g")" = "$l" ] || { flunk "$g: not a compile with -x $l"; continue; }
  [ -f "$T/flat.$f.$t" ] || { flunk "$f $t: not described, so its golden's language is unchecked"; continue; }
  awk -F'\t' -v s="\"$src\"" -v l="\"$l\"" '
    $1 ~ /^targets\/0\/sources\/[0-9]+\/path$/ && $2 == s { want = $1; sub(/path$/, "language", want) }
    want != "" && $1 == want { if ($2 == l) found = 1; want = "" }
    END { exit !found }' "$T/flat.$f.$t" || { flunk "$f $t: $src is not $l"; continue; }
  ng=$((ng + 1))
done
[ "$ng" -ge 29 ] && pass "each of $ng golden compiles' sources has the golden's language" || flunk "only $ng goldens' languages checked"

# Positive controls for the origins compared above: one of each kind, read off the fixtures' own files.
pin() {  # FIXTURE TARGET LEAF-PATH TOKEN
  grep -qxF "$3	$4" "$T/flat.$1.$2" 2>/dev/null && pass "pinned: $1 $3 is $4" || flunk "$1 $2: $3 is not $4"
}
pin_arg() {  # FIXTURE TARGET LANGUAGE ARG SETTING: some ARG of LANGUAGE pairs with SETTING
  awk -F'\t' -v pre="targets/0/flags/$3/" -v a="\"$4\"" -v st="\"$5\"" '
    index($1, pre) == 1 && $1 ~ /\/arg$/ && $2 == a { want = $1; sub(/arg$/, "setting", want); next }
    want != "" && $1 == want { if ($2 == st) found = 1; want = "" }
    END { exit !found }' "$T/flat.$1.$2" 2>/dev/null && pass "pinned: $1 $3 $4 comes from $5" ||
    flunk "$1 $2: $3 $4 does not come from $5"
}
grep -qx 'XC_TARGET = t' "$FX/settings-xcconfig/config/target.xcconfig" && [ "$(sed -n 2p "$FX/settings-xcconfig/config/target.xcconfig")" = 'XC_TARGET = t' ] ||
  flunk "settings-xcconfig/config/target.xcconfig line 2 is not XC_TARGET = t"
pin settings-xcconfig Lib targets/0/settings/XC_TARGET/origin '"target-xcconfig:config/target.xcconfig:2"'
grep -qx 'LEVEL_PROJECT_XCCONFIG = project-xcconfig' "$FX/settings-levels/project.xcconfig" &&
  [ "$(sed -n 2p "$FX/settings-levels/project.xcconfig")" = 'LEVEL_PROJECT_XCCONFIG = project-xcconfig' ] ||
  flunk "settings-levels/project.xcconfig line 2 is not LEVEL_PROJECT_XCCONFIG = project-xcconfig"
pin settings-levels Lib targets/0/settings/LEVEL_PROJECT_XCCONFIG/origin '"project-xcconfig:project.xcconfig:2"'
pin settings-levels Lib targets/0/settings/LEVEL_PROJECT/origin '"project:Release"'
pin settings-levels Lib targets/0/settings/LEVEL_SHADOWED/origin '"target:Release"'
pin settings-levels Lib targets/0/settings/ACTION/origin '"default:27"'
pin settings-levels Lib targets/0/settings/TARGET_NAME/origin '"builtin"'
pin settings-empty Lib targets/0/flags/c/0/arg '"-x"'
pin settings-empty Lib targets/0/flags/c/0/setting '"builtin"'
pin_arg settings-empty Lib c -Os GCC_OPTIMIZATION_LEVEL
pin_arg settings-empty Lib c -std=gnu17 GCC_C_LANGUAGE_STANDARD
pin_arg settings-defines Lib c -DPLAIN GCC_PREPROCESSOR_DEFINITIONS
# A pinned argument's setting with a value is a key of the same target's settings; -Os's, unset, is not.
grep -q '^targets/0/settings/GCC_PREPROCESSOR_DEFINITIONS/value	".*PLAIN' "$T/flat.settings-defines.Lib" 2>/dev/null &&
  ! grep -q '^targets/0/settings/GCC_OPTIMIZATION_LEVEL/' "$T/flat.settings-empty.Lib" &&
  pass "GCC_PREPROCESSOR_DEFINITIONS, with PLAIN, is among its target's settings; unset GCC_OPTIMIZATION_LEVEL is not" ||
  flunk "a pinned argument's setting is not among its target's settings as it should be"

ALL="--build-dir $B --sdk-path $S --developer-dir $D"
# Positive control: a settings value one letter off is seen.
lay settings-defines
# shellcheck disable=SC2086
run describe "$W" $ALL --target Lib "$W/project.xcodeproj"
flat && sed 's/^\(targets\/0\/settings\/GCC_PREPROCESSOR_DEFINITIONS\/value	".*\)PLAIN/\1PLAINER/' "$T/flat" >"$T/off" &&
  ! cmp -s "$T/flat" "$T/off" && pass "a settings value one letter off is seen" || flunk "the positive control did not change"

# Several targets, in the order given, each as described alone.
lay settings-objc
# shellcheck disable=SC2086
run describe "$W" $ALL --target NoArc --target Arc "$W/project.xcodeproj"
if [ "$rc" = 0 ] && flat; then
  cp "$T/flat" "$T/two"
  # shellcheck disable=SC2086
  run describe "$W" $ALL --target Arc "$W/project.xcodeproj"; flat; cp "$T/flat" "$T/one.Arc"
  # shellcheck disable=SC2086
  run describe "$W" $ALL --target NoArc "$W/project.xcodeproj"; flat; cp "$T/flat" "$T/one.NoArc"
  { cat "$T/one.NoArc"; sed -n 's/^targets\/0\//targets\/1\//p' "$T/one.Arc"; } >"$T/both"
  cmp -s "$T/two" "$T/both" && pass "two targets: each as described alone, in the order given" ||
    flunk "two targets: $(diff "$T/both" "$T/two" | head -4 | tr '\n' ' ')"
else flunk "two targets: exit $rc, $(cat "$T/err")"; fi

# Headers' visibility and resources' variants, on mulle fixtures with no source to compile (so no flags).
lay mulle-header-visibility
# shellcheck disable=SC2086
run describe "$W" --xcode 27 $ALL --target Lib "$W/project.xcodeproj"
flat && [ "$(section targets/0/headers visibility <"$T/flat" | cut -f2 | tr '\n' ' ')" = \
  '"public" "private" "project" "project" "private" "project" "public" "project" "project" ' ] &&
  grep -qxF 'targets/0/flags	{}' "$T/flat" &&
  pass "headers carry their visibility, (Public, Private) private; no source, no flags" ||
  flunk "mulle-header-visibility: exit $rc, $(cat "$T/err") $(grep visibility "$T/flat" | tr '\n' ' ')"
lay mulle-lproj-two-languages
# shellcheck disable=SC2086
run describe "$W" --xcode 27 $ALL --target App "$W/project.xcodeproj"
flat && [ "$(section targets/0/resources variant <"$T/flat" | cut -f2 | tr '\n' ' ')" = '"en" "de" null null "en" ' ] &&
  pass "resources carry their variant, else null" || flunk "mulle-lproj-two-languages: exit $rc, $(cat "$T/err")"
# Paths as inputs writes them, bytes past ASCII as they are.
lay_plain mulle-non-ascii-path
project_set "$W" 'ARCHS = x86_64;\nGCC_C_LANGUAGE_STANDARD = gnu11;\nPRODUCT_NAME = Lib;'
# shellcheck disable=SC2086
run describe "$W" --xcode 27 $ALL --target Lib "$W/project.xcodeproj"
flat && section targets/0/sources path <"$T/flat" | cut -f2 >"$T/p" &&
  [ "$(tr '\n' ' ' <"$T/p")" = '"café.c" "日本語.c" "Ünïcödé.c" "emoji😀.c" ' ] &&
  pass "non-ASCII paths written as inputs writes them" || flunk "mulle-non-ascii-path: exit $rc, $(cut -c1-300 "$T/err") $(cat "$T/p" 2>/dev/null)"

# Projects generated from settings-inherited-bottom, laid out: REF_EXTRA added to its main.c reference after its file type,
# and BF_SETTINGS the settings of its build file (pbxproj text, through awk -v, so backslashes halve).
gen() {  # REF_EXTRA BF_SETTINGS
  lay settings-inherited-bottom
  awk -v ref="$1" -v bf="$2" '
    /\/\* main\.c in Sources \*\/ = \{/ && bf != "" { inbf = 1 }
    inbf && /fileRef = / { print; print "\t\t\tsettings = {" bf "};"; inbf = 0; next }
    /\/\* main\.c \*\/ = \{/ && ref != "" { inref = 1 }
    inref && /lastKnownFileType = / { print; print "\t\t\t" ref; inref = 0; next }
    { print }' "$W/project.xcodeproj/project.pbxproj" >"$T/pbx2" && cp "$T/pbx2" "$W/project.xcodeproj/project.pbxproj"
}
gen '' 'COMPILER_FLAGS = "-DONE \\"-DTWO=a b\\" '"'"'-DTHREE=c d'"'"'";'
# shellcheck disable=SC2086
run describe "$W" $ALL --target Lib "$W/project.xcodeproj"
flat && [ "$(grep '^targets/0/sources/0/flags/' "$T/flat" | cut -f2 | tr '\n' ' ')" = '"-DONE" "-DTWO=a b" "-DTHREE=c d" ' ] &&
  pass "COMPILER_FLAGS split as flags splits a value, and a '...' word as settings-per-file's golden pins" ||
  flunk "COMPILER_FLAGS split: exit $rc, $(cat "$T/err") $(grep sources "$T/flat" | tr '\n' ' ')"
gen 'explicitFileType = sourcecode.c.objc;' ''
# shellcheck disable=SC2086
run describe "$W" $ALL --target Lib "$W/project.xcodeproj"
flat && grep -qxF 'targets/0/sources/0/language	"objective-c"' "$T/flat" && grep -q '^targets/0/flags/objective-c/' "$T/flat" &&
  ! grep -q '^targets/0/flags/c/' "$T/flat" && pass "explicitFileType before lastKnownFileType: main.c as objective-c" ||
  flunk "explicitFileType: exit $rc, $(cat "$T/err")"

# Refusals: exit 1, nothing printed, stderr naming each WORD.
refused() {  # WHAT W WORDS... -- ARGS...
  _what=$1 _w=$2; shift 2
  _words=
  while [ "$1" != -- ]; do _words="$_words
$1"; shift; done
  shift
  run describe "$_w" "$@"
  if [ "$rc" != 1 ] || [ -s "$T/raw" ]; then flunk "$_what: exit $rc, $(wc -c <"$T/raw") bytes printed, $(cut -c1-300 "$T/err")"; return; fi
  _ok=1
  while IFS= read -r _x; do
    [ -n "$_x" ] || continue
    case $(cat "$T/err") in (*"$_x"*) ;; (*) _ok=0 ;; esac
  done <<EOF
$_words
EOF
  [ "$_ok" = 1 ] && pass "refuses $_what: $(cut -c1-240 "$T/err")" || flunk "$_what: stderr does not name all of$_words: $(cat "$T/err")"
  census_first "$_what" "$_w" "$@"
}
# census_first WHAT W ARGS...: after a plain run that refused ($T/err), --all-refusals exits 1, prints nothing, and its
# line 1 is the plain run's refusal, as first_line has it.
census_first() {
  _cw=$1 _cwd=$2; shift 2
  cp "$T/err" "$T/err0" || exit 1
  run describe "$_cwd" --all-refusals "$@"
  if [ "$rc" = 1 ] && [ ! -s "$T/raw" ] && first_line "$(cat "$T/err0")" "$(sed -n 1p "$T/err")"; then
    pass "--all-refusals, $_cw: line 1 is the plain run's refusal"
  else flunk "--all-refusals, $_cw: exit $rc, $(wc -c <"$T/raw") bytes printed, line 1 $(sed -n 1p "$T/err" | cut -c1-200), not $(cut -c1-200 "$T/err0")"; fi
}
# explicitFileType before lastKnownFileType, as inputs reads the phase: one no reader knows is refused there.
gen 'explicitFileType = sourcecode.asm;' ''
# shellcheck disable=SC2086
refused "a source whose explicitFileType is no language, as inputs refuses it" "$W" 5E771F070000000000000001 \
  'sources phase' sourcecode.asm -- $ALL --target Lib "$W/project.xcodeproj"
for cf in "'-DA\\\\\"x'" "\\\\\"-DA'x\\\\\"" "'-DA" '-DA\\\\x' '-DA=\\"x\\"' "-DA='x'" '$(SRCROOT)/x' '-DA\\tB' '\\"\\"'; do
  gen '' "COMPILER_FLAGS = \"$cf\";"
  # shellcheck disable=SC2086
  refused "COMPILER_FLAGS = $cf, which do not split as flags splits" "$W" main.c COMPILER_FLAGS -- $ALL --target Lib \
    "$W/project.xcodeproj"
done
gen 'explicitFileType = (a);' ''
# shellcheck disable=SC2086
refused "an explicitFileType not a string, as inputs refuses it" "$W" 5E771F070000000000000001 explicitFileType \
  'not a string' -- $ALL --target Lib "$W/project.xcodeproj"
gen '' 'COMPILER_FLAGS = (a, b);'
# shellcheck disable=SC2086
refused "COMPILER_FLAGS not a string" "$W" main.c COMPILER_FLAGS 'not a string' -- $ALL --target Lib "$W/project.xcodeproj"
rc=0; limit 60 "$X" inputs --project "$W/project.xcodeproj" --target Lib --output "$T/in.json" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] && pass "inputs reads the project with COMPILER_FLAGS not a string" || flunk "inputs: exit $rc, $(cat "$T/err")"
# Ruling: flags only for the languages sources use. A C-only target is described, while flags refuses c++ for it
# (its OTHER_CFLAGS, which no golden shows in C++).
lay_plain settings-inherited-bottom
project_set "$W" 'ARCHS = x86_64;\nPRODUCT_NAME = Lib;'
# shellcheck disable=SC2086
run flags "$W" $ALL --target Lib --language c++ "$W/project.xcodeproj"; frc=$rc
grep -q 'OTHER_CPLUSPLUSFLAGS' "$T/err" || frc="$rc, not for OTHER_CPLUSPLUSFLAGS"
# shellcheck disable=SC2086
run describe "$W" $ALL --target Lib "$W/project.xcodeproj"
[ "$frc" = 1 ] && [ "$rc" = 0 ] && flat && [ "$(grep '^targets/0/flags/' "$T/flat" | cut -d/ -f4 | sort -u)" = c ] &&
  pass "a C-only target is described with c's flags alone, though flags refuses c++ for it" ||
  flunk "C-only target: flags c++ exit $frc, describe exit $rc, $(cat "$T/err")"
lay_plain settings-inherited-bottom
project_set "$W" 'ARCHS = x86_64;\nGCC_C_LANGUAGE_STANDARD = "compiler-default";'
# shellcheck disable=SC2086
refused "a C standard set to compiler-default, as flags refuses it" "$W" 'target Lib, c:' \
  'GCC_C_LANGUAGE_STANDARD = compiler-default (project:Release)' -- $ALL --target Lib "$W/project.xcodeproj"
lay settings-inherited-bottom
# shellcheck disable=SC2086
refused "an arch no golden compiled, as flags refuses it" "$W" arm64 -- $ALL --arch arm64 --target Lib "$W/project.xcodeproj"
refused "no --build-dir, which the header maps need" "$W" --build-dir -- --sdk-path "$S" --target Lib "$W/project.xcodeproj"
# shellcheck disable=SC2086
refused "a target the project lacks" "$W" Nope -- $ALL --target Nope "$W/project.xcodeproj"

# One refusal met in two languages is one line naming both: settings-per-file's Lib compiles main.c as c and other.m
# as objective-c, and ALWAYS_USE_SEPARATE_HEADERMAPS = YES refuses the header maps of each.
lay settings-per-file
project_set "$W" 'ALWAYS_USE_SEPARATE_HEADERMAPS = YES;' || flunk "settings-per-file: could not set ALWAYS_USE_SEPARATE_HEADERMAPS"
# shellcheck disable=SC2086
run describe "$W" $ALL --target Lib "$W/project.xcodeproj"
cp "$T/err" "$T/gplain"
# shellcheck disable=SC2086
run describe "$W" --all-refusals $ALL --target Lib "$W/project.xcodeproj"
_g='drydock-xcode: target Lib, c, objective-c: flags needs the header maps hmap cannot write: ALWAYS_USE_SEPARATE_HEADERMAPS = YES (project:Release): '
case $(cat "$T/gplain") in
  ("drydock-xcode: target Lib, c: flags needs the header maps hmap cannot write: ALWAYS_USE_SEPARATE_HEADERMAPS = YES (project:Release): "*) ;;
  (*) flunk "grouping: the plain run's refusal is not ALWAYS_USE_SEPARATE_HEADERMAPS's in c: $(cat "$T/gplain")" ;;
esac
case $rc:$(wc -l <"$T/err" | tr -d ' '):$(cat "$T/err") in
  ("1:1:$_g"*) [ ! -s "$T/raw" ] && first_line "$(cat "$T/gplain")" "$(cat "$T/err")" &&
    pass "one refusal of c and objective-c is one line naming both: $(cut -c1-160 "$T/err")" ||
    flunk "grouping: printed, or line 1 is not the plain run's: $(cat "$T/err")" ;;
  (*) flunk "grouping: exit $rc, not one line $_g...: $(cat "$T/err")" ;;
esac
# Every refusal of every target, in order: the settings', each source's, the header maps', the arguments'; past each,
# the next, and the next target.
_bad='GCC_WARN_PEDANTIC = YES;\nALWAYS_USE_SEPARATE_HEADERMAPS = YES;\nBADOP = "$(TARGET_NAME:frob)";\nUSES_BAD = "$(BADOP)";'
lay settings-per-file
project_set "$W" "$_bad" || flunk "settings-per-file: could not set the refused settings"
sed 's/-DPER_FILE=1/-DPER_FILE=$(SRCROOT)/' "$W/project.xcodeproj/project.pbxproj" >"$T/pbx2" &&
  cp "$T/pbx2" "$W/project.xcodeproj/project.pbxproj"
# shellcheck disable=SC2086
run describe "$W" --all-refusals $ALL --target Lib "$W/project.xcodeproj"
cat >"$T/want" <<'EOF'
drydock-xcode: target Lib: BADOP (project:Release): $(TARGET_NAME:frob): drydock does not know the operator frob (also refused through it: USES_BAD)
drydock-xcode: target Lib: source main.c: COMPILER_FLAGS = -DPER_FILE=$(SRCROOT) '-DSPACED=a b': no golden pins how Xcode expands a reference to a setting there
drydock-xcode: target Lib, c, objective-c: flags needs the header maps hmap cannot write: ALWAYS_USE_SEPARATE_HEADERMAPS = YES (project:Release): no golden pins the header maps or search paths then (NO)
drydock-xcode: target Lib, c, objective-c: GCC_WARN_PEDANTIC = YES (project:Release): no golden shows a compile with it set, so flags cannot say what it gives
EOF
[ "$rc" = 1 ] && [ ! -s "$T/raw" ] && cmp -s "$T/want" "$T/err" &&
  pass "a setting, a source, the header maps and an argument refused: four lines, in order, nothing printed" ||
  flunk "four refusals: exit $rc, $(wc -c <"$T/raw") bytes, $(diff "$T/want" "$T/err" | tr '\n' ' ')"
# An unpinned deployment target: the three settings following it, once each; -target, refused through them, adds none.
lay settings-deployment-12
sed 's/MACOSX_DEPLOYMENT_TARGET = 12\.0;/MACOSX_DEPLOYMENT_TARGET = 10.13;/' "$W/project.xcodeproj/project.pbxproj" >"$T/pbx2" &&
  cp "$T/pbx2" "$W/project.xcodeproj/project.pbxproj"
# shellcheck disable=SC2086
run describe "$W" --all-refusals $ALL --target Lib "$W/project.xcodeproj"
_dl="only for 10.7 to 10.12, 11.0, 12.0, 13.0, 14.0, 15.0, 26.0 and 27.2"
cat >"$T/want" <<EOF
drydock-xcode: target Lib: LLVM_TARGET_TRIPLE_OS_VERSION_NO (default:27): MACOSX_DEPLOYMENT_TARGET is 10.13 (target:Release); no golden pins Xcode 27.2's LLVM_TARGET_TRIPLE_OS_VERSION_NO for it, $_dl
drydock-xcode: target Lib: ARCHS_STANDARD (default:27): MACOSX_DEPLOYMENT_TARGET is 10.13 (target:Release); no golden pins Xcode 27.2's ARCHS_STANDARD for it, $_dl
drydock-xcode: target Lib: LLVM_TARGET_TRIPLE_OS_VERSION (default:27): MACOSX_DEPLOYMENT_TARGET is 10.13 (target:Release); no golden pins Xcode 27.2's LLVM_TARGET_TRIPLE_OS_VERSION for it, $_dl
EOF
[ "$rc" = 1 ] && [ ! -s "$T/raw" ] && cmp -s "$T/want" "$T/err" && ! grep -q '(unset)' "$T/err" &&
  pass "deployment target 10.13: three lines, its settings', none unset, nothing printed" ||
  flunk "deployment target 10.13: exit $rc, $(wc -c <"$T/raw") bytes, $(diff "$T/want" "$T/err" | tr '\n' ' ')"
lay settings-objc
project_set "$W" "$_bad" || flunk "settings-objc: could not set the refused settings"
# shellcheck disable=SC2086
run describe "$W" --all-refusals $ALL --target NoArc --target Arc "$W/project.xcodeproj"
cat >"$T/want" <<'EOF'
drydock-xcode: target NoArc: BADOP (project:Release): $(TARGET_NAME:frob): drydock does not know the operator frob (also refused through it: USES_BAD)
drydock-xcode: target NoArc, objective-c: flags needs the header maps hmap cannot write: ALWAYS_USE_SEPARATE_HEADERMAPS = YES (project:Release): no golden pins the header maps or search paths then (NO)
drydock-xcode: target NoArc, objective-c: GCC_WARN_PEDANTIC = YES (project:Release): no golden shows a compile with it set, so flags cannot say what it gives
drydock-xcode: target Arc: BADOP (project:Release): $(TARGET_NAME:frob): drydock does not know the operator frob (also refused through it: USES_BAD)
drydock-xcode: target Arc, c, objective-c, objective-c++: flags needs the header maps hmap cannot write: ALWAYS_USE_SEPARATE_HEADERMAPS = YES (project:Release): no golden pins the header maps or search paths then (NO)
drydock-xcode: target Arc, c, objective-c, objective-c++: GCC_WARN_PEDANTIC = YES (project:Release): no golden shows a compile with it set, so flags cannot say what it gives
EOF
[ "$rc" = 1 ] && [ ! -s "$T/raw" ] && cmp -s "$T/want" "$T/err" &&
  pass "two targets: each one's refusals, in the order given, a refusal of three languages one line" ||
  flunk "two targets' refusals: exit $rc, $(wc -c <"$T/raw") bytes, $(diff "$T/want" "$T/err" | tr '\n' ' ')"

# first_line's own cases: another language after the plain run's, a dependant, and a line that differs.
_p='drydock-xcode: target T, c: WHY'
first_line "$_p" 'drydock-xcode: target T, c, objective-c, objective-c++: WHY' &&
  first_line "$_p" 'drydock-xcode: target T, c: WHY (also refused through it: X)' &&
  ! first_line "$_p" 'drydock-xcode: target T, objective-c: WHY' && ! first_line "$_p" 'drydock-xcode: target T, c, frob: WHY' &&
  ! first_line "$_p" 'drydock-xcode: target T, c: WHY2' && pass "first_line takes other languages and dependants, nothing else" ||
  flunk "first_line's own cases"

# unresolved: the built-ins left out for want of an option, each reason naming it; exit 0, not a refusal. A target
# with no compiled source is described without the options flags needs.
lay mulle-header-visibility
unres() {  # WANT-OPTION WANT-NAMES OPTS...: the unresolved names and their reasons, without WANT-OPTION
  _o=$1 _names=$2; shift 2
  run describe "$W" --xcode 27 "$@" --target Lib "$W/project.xcodeproj"
  if [ "$rc" != 0 ] || ! flat; then flunk "unresolved without $_o: exit $rc, $(cat "$T/err")"; return; fi
  cp "$T/raw" "$T/uraw"
  section targets/0/unresolved name <"$T/flat" | cut -f2 | tr -d '"' | tr '\n' ' ' >"$T/un"
  section targets/0/unresolved reason <"$T/flat" | cut -f2 >"$T/ur"
  _bad=$(grep -vc "needs $_o, which was not given\"\$" "$T/ur")
  _in=0
  for _x in $(cat "$T/un"); do grep -q "^targets/0/settings/$_x/" "$T/flat" && _in=1; done
  [ "$(cat "$T/un")" = "$_names" ] && [ "$_bad" = 0 ] && [ "$_in" = 0 ] &&
    pass "without $_o, unresolved is $_names, each needing $_o, none among the settings" ||
    flunk "without $_o: unresolved $(cat "$T/un"), $_bad reasons not naming it, among the settings: $_in"
  run describe "$W" --all-refusals --xcode 27 "$@" --target Lib "$W/project.xcodeproj"
  [ "$rc" = 0 ] && cmp -s "$T/raw" "$T/uraw" && [ ! -s "$T/err" ] && pass "without $_o, --all-refusals prints the same, exit 0" ||
    flunk "without $_o, --all-refusals: exit $rc, $(cat "$T/err")"
}
unres --build-dir 'BUILT_PRODUCTS_DIR CONFIGURATION_BUILD_DIR DERIVED_FILES_DIR DERIVED_FILE_DIR OBJROOT PROJECT_TEMP_DIR SYMROOT TARGET_BUILD_DIR TARGET_TEMP_DIR ' \
  --sdk-path "$S" --developer-dir "$D"
unres --sdk-path 'SDKROOT SDK_DIR ' --build-dir "$B" --developer-dir "$D"
unres --developer-dir 'DEVELOPER_DIR ' --build-dir "$B" --sdk-path "$S"
# Not the catalog names the target never touches: an application's names the defaults table refuses for it.
lay mulle-lproj-two-languages
# shellcheck disable=SC2086
run describe "$W" --xcode 27 $ALL --target App "$W/project.xcodeproj"
[ "$(ptype "$W" App)" = com.apple.product-type.application ] && flat && grep -qxF 'targets/0/kind	"application"' "$T/flat" &&
  grep -qxF 'targets/0/unresolved	[]' "$T/flat" && pass "an application is application, and leaves nothing unresolved" ||
  flunk "mulle-lproj-two-languages App: exit $rc, $(cat "$T/err"), $(grep -e kind -e unresolved "$T/flat" | tr '\n\t' '  ')"

# No name is both unresolved and a refusal: for every target above, and the two mulle ones, without each option in
# turn, the unresolved names of the runs that describe it and the names the census of the runs that refuse it roots
# its lines at or refuses through them.
census_names() {  # TARGET < census lines: the root each line names first, and its dependants
  awk -v t="$1" '
    index($0, "drydock-xcode: target " t ":") != 1 && index($0, "drydock-xcode: target " t ",") != 1 { next }
    {
      why = substr($0, length("drydock-xcode: target " t) + 1); why = substr(why, index(why, ": ") + 2)
      if (match(why, / \(also refused through it: [^)]*\)$/)) {
        n = split(substr(why, RSTART + 27, RLENGTH - 28), d, ", "); for (i = 1; i <= n; i++) print d[i]
        why = substr(why, 1, RSTART - 1)
      }
      sub(/^flags needs the header maps hmap cannot write: /, "", why)
      if (match(why, /^[A-Z_][A-Z0-9_]*([ ,:=]|$)/)) { r = substr(why, 1, RLENGTH); sub(/[ ,:=]$/, "", r); print r }
    }'
}
cat >"$T/cn" <<'EOF'
drydock-xcode: target A b, c, objective-c: flags needs the header maps hmap cannot write: TARGET_TEMP_DIR, which (x) (also refused through it: X1, Y_2)
drydock-xcode: target A b: source main.c has none
drydock-xcode: target A b: FOO = 1 (project:Release): no
drydock-xcode: target A bc: BAR = 1 (project:Release): no
EOF
_cn=$(census_names 'A b' <"$T/cn" | tr '\n' ' ')
[ "$_cn" = 'X1 Y_2 TARGET_TEMP_DIR FOO ' ] && pass "census_names reads roots and dependants" || flunk "census_names' own cases: $_cn"
{ cat "$T/targets"; echo 'mulle-header-visibility Lib - --xcode 27'; echo 'mulle-lproj-two-languages App - --xcode 27'; } >"$T/xtargets"
nu=0 nc=0 nx=0 last=
while read -r fx t c x; do
  [ "$fx" = "$last" ] || { lay "$fx" || { flunk "$fx: could not lay it out"; continue; }; last=$fx; }
  _cfg=; [ "$c" = - ] || _cfg="--configuration $c"
  : >"$T/U" ; : >"$T/C"
  for v in none --build-dir --sdk-path --developer-dir; do
    set -- --arch x86_64
    [ "$v" = --build-dir ] || set -- "$@" --build-dir "$B"
    [ "$v" = --sdk-path ] || set -- "$@" --sdk-path "$S"
    [ "$v" = --developer-dir ] || set -- "$@" --developer-dir "$D"
    # shellcheck disable=SC2086
    run describe "$W" --all-refusals $x $_cfg "$@" --target "$t" "$W/project.xcodeproj"
    if [ "$rc" = 0 ] && flat; then section targets/0/unresolved name <"$T/flat" | cut -f2 | tr -d '"' >>"$T/U"
    elif [ "$rc" = 1 ]; then census_names "$t" <"$T/err" >>"$T/C"
    else flunk "$fx $t without $v: exit $rc, $(cut -c1-200 "$T/err")"; fi
  done
  sort -u "$T/U" >"$T/U1"; sort -u "$T/C" >"$T/C1"
  nu=$((nu + $(wc -l <"$T/U1"))) nc=$((nc + $(wc -l <"$T/C1")))
  if [ -n "$(comm -12 "$T/U1" "$T/C1")" ]; then flunk "$fx $t: both unresolved and refused: $(comm -12 "$T/U1" "$T/C1" | tr '\n' ' ')"
  else nx=$((nx + 1)); fi
done <"$T/xtargets"
[ "$nx" = "$(wc -l <"$T/xtargets" | tr -d ' ')" ] && [ "$nu" -gt 0 ] && [ "$nc" -gt 0 ] &&
  pass "no name both unresolved and refused, for $nx targets ($nu unresolved names, $nc refused)" ||
  flunk "the cross-check: $nx targets clean, $nu unresolved names, $nc refused"
# Its positive control: a name a target leaves unresolved that another's census refuses is seen.
lay mulle-header-visibility
run describe "$W" --xcode 27 --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
flat; section targets/0/unresolved name <"$T/flat" | cut -f2 | tr -d '"' | sort -u >"$T/U1"
lay settings-per-file
run describe "$W" --all-refusals --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"
census_names Lib <"$T/err" | sort -u >"$T/C1"
[ "$(comm -12 "$T/U1" "$T/C1" | tr '\n' ' ')" = 'DERIVED_FILE_DIR TARGET_TEMP_DIR ' ] &&
  pass "control: mulle-header-visibility's unresolved DERIVED_FILE_DIR and TARGET_TEMP_DIR are settings-per-file's census roots" ||
  flunk "the cross-check's control: $(comm -12 "$T/U1" "$T/C1" | tr '\n' ' ')"

# Strings: a project's own setting with a tab, a quote and a backslash is escaped; a value not UTF-8 is refused.
lay settings-inherited-bottom
project_set "$W" 'MY_OWN_SETTING = "a\\tb\\"c\\\\d é";'
# shellcheck disable=SC2086
run describe "$W" $ALL --target Lib "$W/project.xcodeproj"
flat && grep -qxF 'targets/0/settings/MY_OWN_SETTING/value	"a\u0009b\"c\\d é"' "$T/flat" &&
  pass "a tab, a quote and a backslash escaped, é as it is" || flunk "escaping: exit $rc, $(cat "$T/err") $(grep MY_OWN "$T/flat")"
# settings refuses a value an .xcconfig gives not in UTF-8; one a path gives (--build-dir) describe refuses itself.
lay settings-xcconfig
printf 'MY_OWN_SETTING = a\377b\n' >>"$W/config/target.xcconfig"
# shellcheck disable=SC2086
refused "an .xcconfig not in UTF-8, as settings refuses it" "$W" config/target.xcconfig:4 'not UTF-8' -- $ALL --target Lib \
  "$W/project.xcodeproj"
lay settings-xcconfig
mkdir -p "$B$(printf '\377')" 2>/dev/null || :  # HFS+ may refuse the name; the value alone is refused
refused "a value not UTF-8, from --build-dir" "$W" "setting BUILD_DIR" UTF-8 -- --build-dir "$B$(printf '\377')" \
  --sdk-path "$S" --developer-dir "$D" --target Lib "$W/project.xcodeproj"

# The output cap.
lay settings-inherited-bottom
rc=0
# shellcheck disable=SC2086
limit 60 env DRYDOCK_XCODE_OUTPUT_CAP=20000 "$X" describe $ALL --target Lib "$W/project.xcodeproj" >"$T/raw" 2>"$T/err" || rc=$?
case $rc:$(cat "$T/err") in
  (1:*"more than 20000 bytes"*) [ -s "$T/raw" ] && flunk "the cap: printed" || pass "output past the cap is refused: $(cat "$T/err")" ;;
  (*) flunk "the cap: exit $rc, $(cut -c1-300 "$T/err")" ;;
esac
rc=0
# shellcheck disable=SC2086
limit 60 env DRYDOCK_XCODE_OUTPUT_CAP=200000 "$X" describe $ALL --target Lib "$W/project.xcodeproj" >"$T/raw" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] && [ "$(wc -c <"$T/raw")" -gt 20000 ] && pass "control: under the cap it is printed" ||
  flunk "the cap's control: exit $rc, $(wc -c <"$T/raw") bytes, $(cut -c1-300 "$T/err")"

# Hostile values, generated: each exits 0 or 1 under the time limit, never crashes, and prints at most the cap
# (CAP; empty, the real one), nothing when it refuses. WANT is the exit and stderr, as a case pattern.
hostile() {  # WHAT CAP WANT ARGS...
  _what=$1 _cap=$2 _want=$3; shift 3
  rc=0
  limit 20 env DRYDOCK_XCODE_OUTPUT_CAP=$_cap "$X" describe "$@" >"$T/raw" 2>"$T/err" || rc=$?
  _n=$(wc -c <"$T/raw" | tr -d ' ')
  case $rc in
    (0) [ "$_n" -le "${_cap:-268435456}" ] || { flunk "$_what: $_n bytes printed, past the cap ${_cap:-268435456}"; return; } ;;
    (1) [ "$_n" = 0 ] || { flunk "$_what: refused, but printed $_n bytes"; return; } ;;
    (*) flunk "$_what: exit $rc (142 is the time limit, past 128 a signal), $(cut -c1-200 "$T/err")"; return ;;
  esac
  # shellcheck disable=SC2254
  case $rc:$(cat "$T/err") in
    ($_want) pass "$_what: exit $rc, $_n bytes${_cap:+ (cap $_cap)}$(cut -c1-140 "$T/err" | sed 's/^./, &/')" ;;
    (*) flunk "$_what: exit $rc, not $_want: $(cut -c1-300 "$T/err")" ;;
  esac
}
# xc FILE: settings-xcconfig laid out, its target's .xcconfig setting the arch and the C standard, then FILE's lines.
xc() {
  lay_plain settings-xcconfig
  { cat "$FX/settings-xcconfig/config/target.xcconfig"; printf 'ARCHS = x86_64\nGCC_C_LANGUAGE_STANDARD = gnu11\n'; cat "$1"; } \
    >"$W/config/target.xcconfig"
}
XO="$ALL --target Lib"
awk 'BEGIN { s = "x"; while (length(s) < 1048576) s = s s; printf "OTHER_CFLAGS = -D%s\n", s }' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "a value of a megabyte, in settings and flags" '' '0:' $XO "$W/project.xcodeproj"
[ "$(grep -c 'Dxxxxxxxx' "$T/raw")" -ge 1 ] && pass "it is described" || flunk "a value of a megabyte is not described"
# shellcheck disable=SC2086
hostile "a value of a megabyte, a cap of 1500000 that settings and flags pass" 1500000 '1:*more than 1500000 bytes*' $XO \
  "$W/project.xcodeproj"
# shellcheck disable=SC2086
hostile "a value of a megabyte, a cap of 1000000" 1000000 '1:*OTHER_CFLAGS*more than 1000000 bytes*' $XO "$W/project.xcodeproj"
awk 'BEGIN { printf "GCC_PREPROCESSOR_DEFINITIONS ="; for (i = 0; i < 100000; i++) printf " e%d", i; printf "\n" }' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "a list of 100,000 definitions" '' '0:' $XO "$W/project.xcodeproj"
[ "$(grep -c '"-De[0-9]*"' "$T/raw")" -ge 1 ] && pass "they are described" || flunk "100,000 definitions are not described"
# shellcheck disable=SC2086
hostile "a list of 100,000 definitions, a cap of 5000000 that settings and flags pass" 5000000 \
  '1:*more than 5000000 bytes*' $XO "$W/project.xcodeproj"
printf 'MY_OWN_SETTING = a\377\376b\n' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "a value not UTF-8" '' '1:*config/target.xcconfig:6: not UTF-8*' $XO "$W/project.xcodeproj"

# Usage.
usage() {  # WHAT ARG...
  _what=$1; shift
  rc=0; "$X" describe "$@" >"$T/raw" 2>"$T/err" || rc=$?
  case $(sed -n 1p "$T/err") in ('usage: drydock-xcode describe '*) _ok=1 ;; (*) _ok=0 ;; esac
  [ "$rc" = 2 ] && [ "$_ok" = 1 ] && [ ! -s "$T/raw" ] && pass "usage: $_what exits 2" || flunk "usage: $_what: exit $rc, $(cat "$T/err")"
}
usage "no target" "$W/project.xcodeproj"
usage "no project" --target Lib
usage "two projects" --target Lib "$W/project.xcodeproj" "$W/project.xcodeproj"
usage "--language, which describe does not take" --target Lib --language c "$W/project.xcodeproj"
usage "an unknown option" --frob x --target Lib "$W/project.xcodeproj"
usage "a relative --build-dir" --build-dir rel --target Lib "$W/project.xcodeproj"
usage "an empty --target" --target '' "$W/project.xcodeproj"
usage "--all-refusals twice" --all-refusals --all-refusals --target Lib "$W/project.xcodeproj"
case $("$X" describe 2>&1) in (*"[--all-refusals] --target T"*) pass "describe's usage line offers --all-refusals" ;;
  (*) flunk "describe's usage line lacks --all-refusals" ;; esac
case $("$X" 2>&1) in (*"drydock-xcode describe "*) pass "the usage message names describe" ;; (*) flunk "usage() lacks describe" ;; esac
# shellcheck disable=SC2086
rc=0; "$X" describe $ALL --target Lib "$W/project.xcodeproj" >&- 2>"$T/err" || rc=$?
[ "$rc" = 1 ] && pass "a closed stdout exits 1" || flunk "a closed stdout: exit $rc, $(cat "$T/err")"

# The man page states the rules.
MAN=$(cd "$HERE/../.." && pwd)/man/drydock-xcode.1
sed 's/\\-/-/g; s/\\(dq/"/g; s/\\e/\\/g' "$MAN" | tr '\n' ' ' >"$T/man"
for want in 'drydock-xcode describe' '"language"' 'objective-c++' 'COMPILER_FLAGS' 'absent' 'explicitFileType' 'UTF-8' \
  '"directory"' 'relative to PROJECT_DIR, the directory Xcode compiles in' '"kind"' '"unresolved"' 'static-library' \
  'dynamic-library' 'unit-test' 'com.apple.product-type.application' '.bundle.unit-test' 'schema stays 1' \
  'a refusal several languages meet is one line naming each'; do
  case $(cat "$T/man") in
    (*"$want"*) pass "the man page says $want" ;;
    (*) flunk "the man page does not say $want" ;;
  esac
done

echo "describe_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: describe_test.sh'
