#!/bin/sh
# platform: host-agnostic -- runs drydock-xcode flags and classify on the committed settings fixtures Xcode built,
#   and on projects generated from them here; with DRYDOCK_XCODE_GMALLOC=1 under macOS guard malloc, SKIP (77)
#   without it
# spec: drydock-xcode flags [settings options] --target T --language L PROJECT.xcodeproj prints the clang arguments
#   target T's settings give a compile in language L, one per line, in the order of the compile line Xcode 27.2 ran:
#   for every built fixture, target and language with a golden.flags.T.L.txt, the output equals the golden less the
#   lines the lists below take out, each with its reason (one PENDING-FLAGS lists, its compile waiting on a later lift,
#   refused past its header maps instead), the host paths given for @PROJECT@, @BUILD@, @SDK@ and
#   @DEVELOPER@. --arch is x86_64 by default, as the goldens' compiles; another is refused. A target that leaves its
#   C or C++ standard to the compiler (compiler-default) is refused naming the setting, as no golden pins the
#   standard Apple clang 27.2 then uses; its golden is compared with the standard set at the project level, the
#   -std= argument where settings-standards' goldens put it. Every name in CATALOG.txt classifies (classify, for
#   testing) as translated or as having no compile effect. Refused, exit 1 and nothing printed, naming the setting,
#   its value and where it is set: a value no golden pins the arguments of (GCC_OPTIMIZATION_LEVEL = 7), a setting
#   the resolver refuses for the target's product type, a word split no golden pins. With --all-refusals, a target
#   with no refusal prints the same, exit 0; one with refusals prints nothing on stdout and lists them, the plain
#   run's first, exit 1: the header maps' (worded as flags words them) and then the arguments', a refusal the
#   settings' list holds already (a setting refused, or refused through another) not again. Usage errors exit 2.
set -u
: "${DRYDOCK_XCODE:?names the built drydock-xcode (CTest sets it)}"
X=$DRYDOCK_XCODE
LC_ALL=C; export LC_ALL
HERE=$(cd "$(dirname "$0")" && pwd)
FX=$HERE/fixtures
. "$HERE/lib/chain.sh"
. "$HERE/lib/pending.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/xcode-flags.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
T=$(cd -P "$T" && pwd) || exit 1
. "$HERE/lib/gmalloc.sh"
fails=0
pass() { echo "PASS $1"; }
flunk() { echo "FAIL $1"; fails=$((fails + 1)); }

B=$T/b S=$T/s D=$T/d

# What the test takes out of a golden before comparing it. A golden is the whole compile line Xcode ran; flags gives
# the arguments a target's settings make, so these go, each for the reason given:
#   - line 1, argv[0]: the compiler Xcode ran, not an argument (flags names no compiler);
#   - -c and the source after it: flags is per target and language, not per source;
#   - the cache arguments below, ;-separated, VALUE meaning the argument after goes too and * any rest: Xcode's caches, not the
#     target's; none is in the committed goldens (the capture's drop list took them), and the list stays so that a
#     capture keeping them compares alike;
#   - per-file COMPILER_FLAGS, below: those of the one source compiled, which describe gives per source (Task 7);
#     each entry (;-separated) is FIXTURE TARGET LANGUAGE, then the arguments |-separated, and the test checks the fixture's project holds
#     the COMPILER_FLAGS they came from;
#   - a precompiled prefix header, @BUILD@/SharedPrecompiledHeaders/SharedPrecompiledHeaders/HASH/NAME, is the
#     prefix header it was made from, @PROJECT@/NAME: drydock does not precompile, so flags includes the header
#     itself; HASH is Xcode's of the build. The test checks each target it rewrites for sets
#     GCC_PRECOMPILE_PREFIX_HEADER = YES and GCC_PREFIX_HEADER = NAME in its settings golden. No golden holds a VFS
#     overlay, so no VFS path is rewritten.
CACHE_DROP='-ivfsstatcache VALUE;-fmodules-cache-path=*;-fbuild-session-file=*'
PER_FILE='settings-per-file Lib c -DPER_FILE=1|-DSPACED=a b'
PER_FILE_SOURCE='settings-per-file COMPILER_FLAGS = "-DPER_FILE=1 '"'"'-DSPACED=a b'"'"'";'

# expect GOLDEN FIXTURE TARGET LANGUAGE > out: the golden less the lines above; counts in $T/fired.
expect() {
  awk -v cache="$CACHE_DROP" -v perfile="$PER_FILE" -v fx="$2" -v tg="$3" -v lang="$4" \
      -v fired="$T/fired" '
    { line[NR] = $0 }
    END {
      nc = split(cache, c, ";")
      np = split(perfile, pe, ";")
      for (k = 1; k <= np; k++) {
        n = split(pe[k], w, " ")
        if (w[1] == fx && w[2] == tg && w[3] == lang) {
          rest = substr(pe[k], length(w[1] w[2] w[3]) + 4)
          m = split(rest, drop, "|")
          for (j = 1; j <= m; j++) pf[drop[j]] = 1
        }
      }
      for (i = 2; i <= NR; i++) {
        l = line[i]
        if (l == "-c") { i++; f["c"]++; continue }
        hit = 0
        for (k = 1; k <= nc; k++) {
          split(c[k], cw, " ")
          if (cw[1] ~ /\*$/ && index(l, substr(cw[1], 1, length(cw[1]) - 1)) == 1) hit = 1
          else if (l == cw[1]) { hit = 1; if (cw[2] == "VALUE") i++ }
        }
        if (hit) { f["cache"]++; continue }
        if (l in pf) { f["perfile"]++; continue }
        if (l ~ /^@BUILD@\/SharedPrecompiledHeaders\/SharedPrecompiledHeaders\/[0-9]+\/[^\/]+$/) {
          sub(/^@BUILD@\/SharedPrecompiledHeaders\/SharedPrecompiledHeaders\/[0-9]+\//, "@PROJECT@/", l)
          f["pch"]++
          print "pch " fx " " tg " " substr(l, 11) >> fired
        }
        print l
      }
      for (k in f) print "n " k " " f[k] >> fired
    }' "$1"
}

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

# The goldens' compiles are x86_64 ones only because the capture built with ARCHS=x86_64 among the build's overrides
# (TOOLS says BUILD_ARCHS=x86_64), Xcode 27.2's ARCHS being arm64 for them; flags refuses an arch ARCHS lacks, so lay
# sets ARCHS = x86_64 in the copy's project-level configurations, as that override does, and lay_plain does not.
grep -qx 'Xcode .* BUILD_ARCHS=x86_64' "$FX/TOOLS" || { echo "flags_test: TOOLS does not say BUILD_ARCHS=x86_64" >&2; exit 1; }
lay_plain() {  # NAME: the fixture copied to $T/w/NAME; W its real path
  rm -rf "$T/w/$1"
  mkdir -p "$T/w" || return 1
  cp -R "$FX/$1" "$T/w/$1" || return 1
  W=$(cd -P "$T/w/$1" && pwd)
}
lay() {  # NAME: lay_plain, with ARCHS = x86_64
  lay_plain "$1" && project_set "$W" 'ARCHS = x86_64;'
}
run() {  # W ARGS...: rc, $T/out (tokens), $T/err
  _w=$1; shift
  rc=0
  limit 20 "$X" flags "$@" >"$T/raw" 2>"$T/err" || rc=$?
  tokens "$_w" <"$T/raw" >"$T/out"
}
# census_first WHAT W ARGS...: after a plain run that refused ($T/err), --all-refusals exits 1, prints nothing on stdout,
# and its first line is the plain run's refusal, then the settings refused through it, if any; $T/cerr its lines.
census_first() {
  _cw=$1 _cwd=$2; shift 2
  cp "$T/err" "$T/err0" || exit 1
  run "$_cwd" --all-refusals "$@"
  cp "$T/err" "$T/cerr" || exit 1
  _first=$(sed -n 1p "$T/cerr")
  case $_first in
    ("$(cat "$T/err0")"' (also refused through it: '*')') _first=$(cat "$T/err0") ;;
  esac
  if [ "$rc" = 1 ] && [ ! -s "$T/raw" ] && [ "$_first" = "$(cat "$T/err0")" ]; then
    pass "--all-refusals, $_cw: line 1 is the plain run's refusal"
  else flunk "--all-refusals, $_cw: exit $rc, $(wc -c <"$T/raw") bytes printed, line 1 $(sed -n 1p "$T/cerr" | cut -c1-200), not $(cut -c1-200 "$T/err0")"; fi
}
# census_same W ARGS...: after a plain run that printed, --all-refusals prints the same, stdout and stderr, exit 0;
# counted in ident.
census_same() {
  _cwd=$1; shift
  cp "$T/raw" "$T/raw0" && cp "$T/err" "$T/err0" && cp "$T/out" "$T/out0" || exit 1
  run "$_cwd" --all-refusals "$@"
  if [ "$rc" = 0 ] && cmp -s "$T/raw" "$T/raw0" && cmp -s "$T/err" "$T/err0"; then ident=$((ident + 1))
  else flunk "--all-refusals $*: exit $rc or printed otherwise, $(cut -c1-300 "$T/err")"; fi
  cp "$T/out0" "$T/out" || exit 1
}

# project_set W LINES: the project-level configurations of W's project set LINES (pbxproj text, \n-separated, which
# awk -v makes newlines).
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
# std_project W: the project-level configurations of W's project set the C standard gnu11 and the C++ c++14.
std_project() {
  project_set "$1" 'GCC_C_LANGUAGE_STANDARD = gnu11;\nCLANG_CXX_LANGUAGE_STANDARD = "c++14";'
}
# with_std LANG < golden-less-lists: the -std= line inserted where settings-standards' goldens put it, after
# -Wno-semicolon-before-method-body, in C and in C++.
with_std() {
  case $1 in (c|objective-c) _std=-std=gnu11 ;; (*) _std=-std=c++14 ;; esac
  awk -v std="$_std" '{ print } $0 == "-Wno-semicolon-before-method-body" { print std }'
}
std_setting() {
  case $1 in (c|objective-c) echo GCC_C_LANGUAGE_STANDARD ;; (*) echo CLANG_CXX_LANGUAGE_STANDARD ;; esac
}

# The goldens: every built fixture's targets and languages.
: >"$T/fired"
n=0 nstd=0 lines=0 ident=0 nfirst=0 npend=0
for d in "$FX"/*/; do
  name=$(basename "$d")
  pending "$name" && continue
  [ -f "$d/capture.txt" ] || continue
  [ "$(sed -n 's/^kind //p' "$d/capture.txt")" = build ] || continue
  c=$(sed -n 's/^configurations \([^ ]*\).*/\1/p' "$d/capture.txt")
  sed -n 's/^languages //p' "$d/capture.txt" >"$T/langs"
  while read -r t langs; do
    for l in $langs; do
      g=$d/golden.flags.$t.$l.txt
      [ -f "$g" ] || { flunk "$name: no golden for $t $l"; continue; }
      if pending_flags "$name/golden.flags.$t.$l.txt"; then
        lay "$name" || { flunk "$name: could not copy it"; continue; }
        run "$W" --configuration "$c" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" --language "$l" \
          "$W/project.xcodeproj"
        case $rc:$(cat "$T/err") in
          (1:*'flags needs the header maps'*) flunk "$name $t $l: pending, refused for its header maps: $(cut -c1-300 "$T/err")" ;;
          (1:?*) [ -s "$T/raw" ] && flunk "$name $t $l: pending, refused, but printed" || npend=$((npend + 1)) ;;
          (*) flunk "$name $t $l: PENDING-FLAGS lists it, yet flags exit $rc: take it off once its golden compares" ;;
        esac
        continue
      fi
      n=$((n + 1))
      expect "$g" "$name" "$t" "$l" >"$T/want" || { flunk "$name $t $l: could not read the golden"; continue; }
      lay "$name" || { flunk "$name: could not copy it"; continue; }
      run "$W" --configuration "$c" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" --language "$l" \
        "$W/project.xcodeproj"
      if ! grep -q '^-std=' "$T/want"; then
        # The golden's target leaves the standard to the compiler: refused, then compared with it set.
        s=$(std_setting "$l")
        case $rc:$(cat "$T/err") in
          (1:*"$s"*compiler-default*) [ -s "$T/raw" ] && flunk "$name $t $l: refused, but printed" ;;
          (*) flunk "$name $t $l: leaves $s to the compiler, but exit $rc, $(cut -c1-300 "$T/err")"; continue ;;
        esac
        census_first "$name $t $l" "$W" --configuration "$c" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" \
          --target "$t" --language "$l" "$W/project.xcodeproj" >"$T/cf"
        grep -q '^FAIL' "$T/cf" && cat "$T/cf" || nfirst=$((nfirst + 1))
        std_project "$W" || { flunk "$name: could not set its standards"; continue; }
        with_std "$l" <"$T/want" >"$T/want2" && mv "$T/want2" "$T/want"
        run "$W" --configuration "$c" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" \
          --language "$l" "$W/project.xcodeproj"
        nstd=$((nstd + 1))
      fi
      if [ "$rc" != 0 ]; then flunk "$name $t $l: exit $rc, $(cut -c1-400 "$T/err")"; continue; fi
      census_same "$W" --configuration "$c" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" \
        --language "$l" "$W/project.xcodeproj"
      if cmp -s "$T/out" "$T/want"; then lines=$((lines + $(wc -l <"$T/want")))
      else flunk "$name $t $l: not the golden's arguments: $(diff "$T/want" "$T/out" | head -20 | tr '\n' ' ')"; fi
    done
  done <"$T/langs"
done
[ "$n" -ge 29 ] && pass "$n targets and languages ($nstd with their standard set): $lines arguments equal the goldens'" \
  || flunk "only $n goldens compared (want 29 or more)"
[ "$npend" = "$(grep -c . "$FX/PENDING-FLAGS" 2>/dev/null)" ] &&
  pass "$npend goldens PENDING-FLAGS lists: flags refuses each, past its header maps" ||
  flunk "$npend of PENDING-FLAGS' goldens refused past their header maps"
[ "$ident" = "$n" ] && pass "$ident targets and languages: --all-refusals prints the same, exit 0" ||
  flunk "--all-refusals matched the plain run for $ident of $n"
[ "$nfirst" = "$nstd" ] && [ "$nstd" -ge 1 ] && pass "$nfirst refused for their standard: --all-refusals' line 1 is the plain run's" ||
  flunk "--all-refusals' line 1 was the plain run's for $nfirst of $nstd standards refused"
# Each list took out what it says, somewhere: none of them is dead but the cache list.
for k in c perfile pch; do
  grep -q "^n $k [1-9]" "$T/fired" && pass "the list '$k' took out or rewrote lines" || flunk "the list '$k' fired nowhere"
done
grep -q '^n cache ' "$T/fired" && flunk "a golden holds a cache argument: the capture's drop list missed it"
# Each rewritten precompiled header is the target's own GCC_PREFIX_HEADER, precompiled.
grep '^pch ' "$T/fired" | sort -u | while read -r _ f t h; do
  sg=$FX/$f/golden.settings.$t.Release.txt
  grep -qxF "GCC_PRECOMPILE_PREFIX_HEADER = YES" "$sg" && grep -qxF "GCC_PREFIX_HEADER = $h" "$sg" ||
    echo "$f $t $h" >>"$T/pchbad"
done
[ -s "$T/pchbad" ] && flunk "a precompiled header rewritten for a target not precompiling it: $(cat "$T/pchbad")" ||
  pass "each precompiled header rewritten is its target's GCC_PREFIX_HEADER"
grep -qF "$(echo "$PER_FILE_SOURCE" | cut -d' ' -f2-)" "$FX/settings-per-file/project.xcodeproj/project.pbxproj" &&
  pass "the per-file arguments taken out are settings-per-file's COMPILER_FLAGS" ||
  flunk "settings-per-file holds no COMPILER_FLAGS the per-file entry names"

# USE_HEADERMAP = NO: settings-no-headermap's App compile is settings-product-types' App's but for the header maps'
# arguments, none; its own waits on PENDING-FLAGS, so settings-headermap's Lib with USE_HEADERMAP = NO compiles as its
# golden less those arguments.
awk 'NR == FNR { a[FNR] = $0; na = FNR; next } { b[FNR] = $0; nb = FNR }
  END {
    for (i = 1; i <= na; i++) if (a[i] ~ /\.hmap$/ && a[i - 1] == "-iquote") skip[i - 1] = 1
    for (i = 1; i <= na; i++) if (!(i in skip) && a[i] !~ /\.hmap$/) out[++no] = a[i]
    if (no != nb) exit 1
    for (i = 1; i <= nb; i++) if (out[i] != b[i]) exit 1
  }' "$FX/settings-product-types/golden.flags.App.objective-c.txt" "$FX/settings-no-headermap/golden.flags.App.objective-c.txt" &&
  [ "$(grep -c '\.hmap$' "$FX/settings-product-types/golden.flags.App.objective-c.txt")" = 4 ] &&
  ! grep -q '\.hmap$' "$FX/settings-no-headermap/golden.flags.App.objective-c.txt" &&
  pass "settings-no-headermap's App compiles as settings-product-types' App less its four header maps" ||
  flunk "settings-no-headermap's App compile is not settings-product-types' App's less its header maps"
lay settings-headermap
std_project "$W" && project_set "$W" 'USE_HEADERMAP = NO;' || exit 1
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
expect "$FX/settings-headermap/golden.flags.Lib.c.txt" settings-headermap Lib c | with_std c |
  awk '{ l[NR] = $0 } END { for (i = 1; i <= NR; i++) if (l[i] ~ /\.hmap$/ && l[i - 1] == "-iquote") s[i - 1] = 1
    for (i = 1; i <= NR; i++) if (!(i in s) && l[i] !~ /\.hmap$/) print l[i] }' >"$T/want"
if [ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" && [ "$(grep -c '\.hmap$' "$FX/settings-headermap/golden.flags.Lib.c.txt")" = 4 ]; then
  pass "settings-headermap's Lib with USE_HEADERMAP = NO: its golden's arguments less the four header maps"
else flunk "settings-headermap's Lib with USE_HEADERMAP = NO: exit $rc, $(cut -c1-300 "$T/err") $(diff "$T/want" "$T/out" | head -10 | tr '\n' ' ')"; fi
project_set "$W" 'USE_HEADER_SYMLINKS = YES;' || exit 1
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
case $rc:$(cat "$T/err") in
  (1:*USE_HEADER_SYMLINKS*) pass "USE_HEADERMAP = NO with USE_HEADER_SYMLINKS = YES is still refused" ;;
  (*) flunk "USE_HEADERMAP = NO with USE_HEADER_SYMLINKS = YES: exit $rc, $(cat "$T/err")" ;;
esac

# Positive control: a golden one argument off fails the comparison.
lay settings-defines
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
rc0=$rc
expect "$FX/settings-defines/golden.flags.Lib.c.txt" settings-defines Lib c | sed 's/^-DPLAIN$/-DPLAINER/' >"$T/off"
[ "$rc0" = 1 ] && pass "settings-defines leaves its C standard to the compiler, refused" ||
  flunk "settings-defines: exit $rc0, $(cat "$T/err")"
std_project "$W" && with_std c <"$T/off" >"$T/off2"
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
[ "$rc" = 0 ] && ! cmp -s "$T/out" "$T/off2" && pass "a golden one argument off is seen" ||
  flunk "a golden one argument off still matches (exit $rc)"

has() {  # WHAT LINE...: each LINE is in $T/out
  _what=$1; shift
  for _l in "$@"; do
    grep -qxF -e "$_l" "$T/out" || { flunk "$_what: no line '$_l' (exit $rc, $(cat "$T/err"))"; return; }
  done
  pass "$_what"
}
lay settings-space-in-path
std_project "$W"
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
has "a quoted search path with a space is one -I argument, an unquoted one two" '-I@PROJECT@/My Dir' \
  '-I@PROJECT@/Split' '-IDir' '-Iother'
lay settings-defines
std_project "$W"
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
has "a definition's backslash-escaped quote is kept, and its space splits it" '-DQUOTED="a' '-Db"' '-DEMPTY='

# Refusals: exit 1, nothing printed, stderr naming each WORD.
refused() {  # WHAT W WORDS... -- ARGS...
  _what=$1 _w=$2; shift 2
  _words=
  while [ "$1" != -- ]; do _words="$_words
$1"; shift; done
  shift
  run "$_w" "$@"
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

# Projects generated from settings-inherited-bottom: its target's OTHER_CFLAGS line replaced by LINES, the standards
# set beside them, so that only LINES can be refused.
gen() {  # LINES (pbxproj text, \n-separated): $T/w/settings-inherited-bottom, W
  lay settings-inherited-bottom
  awk -v lines="$1" '/OTHER_CFLAGS = "\$\(inherited\) -DX";/ {
      n = split(lines "\\nGCC_C_LANGUAGE_STANDARD = gnu11;\\nCLANG_CXX_LANGUAGE_STANDARD = \"c++14\";\\nARCHS = x86_64;", l, "\\\\n")
      for (i = 1; i <= n; i++) print "\t\t\t\t" l[i]
      next
    } { print }' \
    "$FX/settings-inherited-bottom/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
}
ALL="--build-dir $B --sdk-path $S --developer-dir $D --target Lib"
gen 'OTHER_CFLAGS = "$(inherited) -DX";'
# shellcheck disable=SC2086
run "$W" $ALL --language c "$W/project.xcodeproj"
has "control: a generated project with its standard set gives its arguments" '-DX' '-std=gnu11'
gen 'GCC_OPTIMIZATION_LEVEL = 7;'
# shellcheck disable=SC2086
refused "a value no golden pins, GCC_OPTIMIZATION_LEVEL = 7" "$W" GCC_OPTIMIZATION_LEVEL 7 target:Release -- $ALL \
  --language c "$W/project.xcodeproj"
lay settings-inherited-bottom
# shellcheck disable=SC2086
refused "a C standard left to the compiler" "$W" GCC_C_LANGUAGE_STANDARD compiler-default -- $ALL --language c \
  "$W/project.xcodeproj"
awk '/OTHER_CFLAGS = / { print "\t\t\t\tGCC_C_LANGUAGE_STANDARD = \"compiler-default\";" } { print }' \
  "$FX/settings-inherited-bottom/project.xcodeproj/project.pbxproj" >"$W/project.xcodeproj/project.pbxproj"
project_set "$W" 'ARCHS = x86_64;'
# shellcheck disable=SC2086
refused "a C standard set to compiler-default" "$W" GCC_C_LANGUAGE_STANDARD compiler-default target:Release -- $ALL \
  --language c "$W/project.xcodeproj"
# shellcheck disable=SC2086
refused "a C++ standard left to the compiler" "$W" CLANG_CXX_LANGUAGE_STANDARD compiler-default -- $ALL \
  --language c++ "$W/project.xcodeproj"
gen 'CLANG_ENABLE_MODULES = YES;'
# shellcheck disable=SC2086
refused "a compile setting no golden shows set, CLANG_ENABLE_MODULES" "$W" CLANG_ENABLE_MODULES YES target:Release -- \
  $ALL --language c "$W/project.xcodeproj"
gen 'WARNING_CFLAGS = "-Wall";'
# shellcheck disable=SC2086
refused "WARNING_CFLAGS, whose place no golden shows" "$W" WARNING_CFLAGS -Wall target:Release -- $ALL --language c \
  "$W/project.xcodeproj"
gen 'SYSTEM_HEADER_SEARCH_PATHS = inc;'
# shellcheck disable=SC2086
refused "SYSTEM_HEADER_SEARCH_PATHS, which CATALOG.txt lacks" "$W" SYSTEM_HEADER_SEARCH_PATHS target:Release -- $ALL \
  --language c "$W/project.xcodeproj"
gen "OTHER_CFLAGS = \"'-DA B'\";"
# shellcheck disable=SC2086
refused "a single quote in a value split into words" "$W" OTHER_CFLAGS target:Release "'" -- $ALL --language c \
  "$W/project.xcodeproj"
gen 'OTHER_CFLAGS = "-DA\\\\x";'
# shellcheck disable=SC2086
refused "a backslash before other than a double quote" "$W" OTHER_CFLAGS target:Release -- $ALL --language c \
  "$W/project.xcodeproj"
gen 'OTHER_CFLAGS = "\\"-DA b";'
# shellcheck disable=SC2086
refused "an unterminated double quote" "$W" OTHER_CFLAGS target:Release unterminated -- $ALL --language c \
  "$W/project.xcodeproj"
gen 'HEADER_SEARCH_PATHS = "inc/**";'
# shellcheck disable=SC2086
refused "a recursive search path" "$W" HEADER_SEARCH_PATHS 'inc/**' target:Release -- $ALL --language c \
  "$W/project.xcodeproj"
gen 'OTHER_CFLAGS = "-DX";'
# shellcheck disable=SC2086
refused "OTHER_CFLAGS in C++, OTHER_CPLUSPLUSFLAGS no golden shows" "$W" OTHER_CPLUSPLUSFLAGS -- $ALL --language c++ \
  "$W/project.xcodeproj"
gen 'GCC_PREFIX_HEADER = "a\\"b.h";'
# shellcheck disable=SC2086
refused "a prefix header with a quote" "$W" GCC_PREFIX_HEADER target:Release -- $ALL --language c "$W/project.xcodeproj"
# Spaces a reference brings into a value split into words: no golden pins splitting after expanding, so refused,
# while spaces written in the value split as settings-space-in-path pins.
gen 'HEADER_SEARCH_PATHS = "$(SRCROOT)/include";'
rm -rf "$T/my proj" && mkdir "$T/my proj" && cp -R "$W" "$T/my proj/p" && W2=$(cd -P "$T/my proj/p" && pwd)
# shellcheck disable=SC2086
refused "a project path's space spliced into a search path" "$W2" HEADER_SEARCH_PATHS SRCROOT "$W2" -- $ALL \
  --language c "$W2/project.xcodeproj"
mkdir -p "$T/b x"
gen 'OTHER_CFLAGS = "";'
refused "a --build-dir with a space, spliced into Xcode's default search paths" "$W" HEADER_SEARCH_PATHS \
  BUILT_PRODUCTS_DIR "$T/b x" -- --build-dir "$T/b x" --sdk-path "$S" --target Lib --language c "$W/project.xcodeproj"
# A double quote opens a word and closes it; within one, as in NAME="Foo", no golden pins it.
gen 'GCC_PREPROCESSOR_DEFINITIONS = "NAME=\\"Foo\\"";'
# shellcheck disable=SC2086
refused "a double quote opening within a word, NAME=\"Foo\"" "$W" GCC_PREPROCESSOR_DEFINITIONS 'NAME="Foo"' \
  'within a word' -- $ALL --language c "$W/project.xcodeproj"
gen 'GCC_PREPROCESSOR_DEFINITIONS = "A=\\"x y\\"";'
# shellcheck disable=SC2086
refused "a double quote opening within a word, A=\"x y\"" "$W" GCC_PREPROCESSOR_DEFINITIONS 'A="x y"' \
  'within a word' -- $ALL --language c "$W/project.xcodeproj"
gen 'GCC_PREPROCESSOR_DEFINITIONS = "\\"A\\"B";'
# shellcheck disable=SC2086
refused "a double quote closing within a word" "$W" GCC_PREPROCESSOR_DEFINITIONS 'closing within a word' -- $ALL \
  --language c "$W/project.xcodeproj"
gen 'GCC_PREFIX_HEADER = "a\\nb.h";'
# shellcheck disable=SC2086
refused "an argument with a line break" "$W" GCC_PREFIX_HEADER 'line break' -- $ALL --language c "$W/project.xcodeproj"
# A name a level sets that flags does not know is refused when its name says it bears on a compile, else ignored.
gen 'PER_ARCH_CFLAGS_x86_64 = "-DX";'
# shellcheck disable=SC2086
refused "an unknown compile setting, PER_ARCH_CFLAGS_x86_64" "$W" PER_ARCH_CFLAGS_x86_64 target:Release -- $ALL \
  --language c "$W/project.xcodeproj"
gen 'GCC_ENABLE_OBJC_GC = supported;'
# shellcheck disable=SC2086
refused "an unknown compile setting, GCC_ENABLE_OBJC_GC" "$W" GCC_ENABLE_OBJC_GC supported target:Release -- $ALL \
  --language c "$W/project.xcodeproj"
gen 'MY_OWN_SETTING = 1;'
# shellcheck disable=SC2086
run "$W" $ALL --language c "$W/project.xcodeproj"
[ "$rc" = 0 ] && pass "a project's own setting, named as no compile setting is, is ignored" ||
  flunk "a project's own setting: exit $rc, $(cat "$T/err")"
# The arch must be one ARCHS names: without the capture's override, Xcode 27.2's arm64.
lay_plain settings-inherited-bottom
std_project "$W"
# shellcheck disable=SC2086
refused "an arch ARCHS lacks" "$W" CURRENT_ARCH x86_64 ARCHS arm64 -- $ALL --language c "$W/project.xcodeproj"
gen 'OTHER_CFLAGS = "";'
sed 's/com.apple.product-type.library.static/com.apple.product-type.application/' "$W/project.xcodeproj/project.pbxproj" >"$T/pbx" &&
  cp "$T/pbx" "$W/project.xcodeproj/project.pbxproj"
# shellcheck disable=SC2086
refused "a setting refused for the target's product type" "$W" com.apple.product-type.application 'does not model' -- \
  $ALL --language c "$W/project.xcodeproj"
gen 'OTHER_CFLAGS = "";'
# shellcheck disable=SC2086
refused "an arch no golden compiled" "$W" arm64 x86_64 -- $ALL --arch arm64 --language c "$W/project.xcodeproj"
refused "no --build-dir, which the header maps' directory needs" "$W" TARGET_TEMP_DIR --build-dir -- --sdk-path "$S" --target Lib --language c \
  "$W/project.xcodeproj"
refused "no --sdk-path" "$W" SDKROOT --sdk-path -- --build-dir "$B" --target Lib --language c "$W/project.xcodeproj"

# The census: past a header map hmap refuses, flags goes on to the arguments; a refusal the settings' list holds is
# not listed again, at its root or through it.
census() {  # WHAT LINES LANG: --all-refusals on $W's Lib in LANG gives LINES lines, the first the plain run's; $T/cerr
  # shellcheck disable=SC2086
  run "$W" $ALL --language "$3" "$W/project.xcodeproj"
  # shellcheck disable=SC2086
  census_first "$1" "$W" $ALL --language "$3" "$W/project.xcodeproj"
  [ "$(wc -l <"$T/cerr" | tr -d ' ')" = "$2" ] || flunk "$1: $(wc -l <"$T/cerr" | tr -d ' ') lines, not $2: $(cat "$T/cerr")"
}
cline() {  # WHAT N TEXT: line N of $T/cerr holds TEXT
  case $(sed -n "$2p" "$T/cerr") in (*"$3"*) pass "$1" ;; (*) flunk "$1: line $2 is $(sed -n "$2p" "$T/cerr")" ;; esac
}
gen 'ALWAYS_USE_SEPARATE_HEADERMAPS = YES;\nWARNING_CFLAGS = "-Wall";'
census "a header-map setting and an argument no golden places" 2 c
cline "the header maps' first, worded as without the option" 1 \
  'drydock-xcode: target Lib, c: flags needs the header maps hmap cannot write: ALWAYS_USE_SEPARATE_HEADERMAPS = YES (target:Release)'
cline "then the arguments'" 2 'drydock-xcode: target Lib, c: WARNING_CFLAGS = -Wall (target:Release)'
gen 'ALWAYS_USE_SEPARATE_HEADERMAPS = YES;\nUSE_HEADER_SYMLINKS = YES;\nGCC_OPTIMIZATION_LEVEL = 7;\nWARNING_CFLAGS = "-Wall";'
census "two header-map settings, and two arguments" 4 objective-c
cline "each header-map setting" 2 'objective-c: flags needs the header maps hmap cannot write: USE_HEADER_SYMLINKS = YES'
cline "each argument, in the compile line's order" 3 'objective-c: GCC_OPTIMIZATION_LEVEL = 7 (target:Release)'
# Past a name flags does not know, and past a setting no golden shows set: each listed, in order.
gen 'GCC_ENABLE_OBJC_GC = supported;\nPER_ARCH_CFLAGS_x86_64 = "-DX";\nCLANG_ENABLE_MODULES = YES;\nCLANG_DEBUG_MODULES = YES;'
census "two names flags does not know, and two settings no golden shows set" 4 c
cline "the first unknown name" 1 'target Lib, c: GCC_ENABLE_OBJC_GC = supported (target:Release): Xcode 27.2 does not know it'
cline "the second, past the first" 2 'target Lib, c: PER_ARCH_CFLAGS_x86_64 = -DX (target:Release): Xcode 27.2 does not know it'
cline "the first setting no golden shows set, past them" 3 'target Lib, c: CLANG_DEBUG_MODULES = YES (target:Release): no golden shows'
cline "the second, past the first" 4 'target Lib, c: CLANG_ENABLE_MODULES = YES (target:Release): no golden shows'
gen 'GCC_OPTIMIZATION_LEVEL = "$(TARGET_NAME:frob)";\nWARNING_CFLAGS = "-Wall";'
census "a setting the settings refuse, which flags translates" 2 c
cline "it is the settings' line, naming no language" 1 'drydock-xcode: target Lib: GCC_OPTIMIZATION_LEVEL (target:Release)'
grep -q 'which flags translates' "$T/cerr" && flunk "the refused setting is listed again by flags: $(cat "$T/cerr")" ||
  pass "flags does not list it again"
gen 'BADOP = "$(TARGET_NAME:frob)";\nGCC_OPTIMIZATION_LEVEL = "$(BADOP)";'
census "a setting flags translates, refused through another" 1 c
case $(cat "$T/cerr") in
  (*'drydock does not know the operator frob (also refused through it: GCC_OPTIMIZATION_LEVEL)') pass "it is named on its root's line only" ;;
  (*) flunk "a dependant: $(cat "$T/cerr")" ;;
esac

# Hostile values, generated: each exits 0 or 1 under the time limit, never crashes, and prints at most the cap
# (CAP; empty, the real one), nothing when it refuses. WANT is the exit and stderr, as a case pattern.
hostile() {  # WHAT CAP WANT ARGS...
  _what=$1 _cap=$2 _want=$3; shift 3
  rc=0
  limit 20 env DRYDOCK_XCODE_OUTPUT_CAP=$_cap "$X" flags "$@" >"$T/raw" 2>"$T/err" || rc=$?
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
# xc FILE...: settings-xcconfig laid out, its target's .xcconfig setting the arch and the C standard, then the lines
# of each FILE (not in a pipeline, whose subshell would lose W).
xc() {
  lay_plain settings-xcconfig
  { cat "$FX/settings-xcconfig/config/target.xcconfig"; printf 'ARCHS = x86_64\nGCC_C_LANGUAGE_STANDARD = gnu11\n'; cat "$@"; } \
    >"$W/config/target.xcconfig"
}
XO="$ALL --language c"
xc /dev/null
# shellcheck disable=SC2086
hostile "control: settings-xcconfig with its standard set" '' '0:' $XO "$W/project.xcodeproj"
n0=$(wc -l <"$T/raw" | tr -d ' ')
awk 'BEGIN { for (i = 1; i <= 10000; i++) printf "K%d = v%d\n", i, i }' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "an .xcconfig of 10,000 more keys, none a compile setting's name" '' '0:' $XO "$W/project.xcodeproj"
[ "$(wc -l <"$T/raw" | tr -d ' ')" = "$n0" ] && pass "they give no argument" || flunk "10,000 keys gave $(wc -l <"$T/raw") arguments, not $n0"
awk 'BEGIN { for (i = 1; i <= 10000; i++) printf "OTHER_CFLAGS = $(inherited) -D%d\n", i }' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "OTHER_CFLAGS assigned 10,000 times in one .xcconfig" '' '1:*OTHER_CFLAGS*inherited*' $XO "$W/project.xcodeproj"
awk 'BEGIN { s = "x"; while (length(s) < 1048576) s = s s; printf "OTHER_CFLAGS = -D%s\n", s }' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "an argument of a megabyte" '' '0:' $XO "$W/project.xcodeproj"
[ "$(grep -c '^-Dxxxxxxxx' "$T/raw")" = 1 ] && [ "$(grep '^-Dx' "$T/raw" | wc -c | tr -d ' ')" = $((2 + 1048576 + 1)) ] &&
  pass "printed whole, one argument" || flunk "an argument of a megabyte: not printed whole"
# shellcheck disable=SC2086
hostile "an argument of a megabyte, a cap of 1000000" 1000000 '1:*OTHER_CFLAGS*more than 1000000 bytes*' $XO "$W/project.xcodeproj"
awk 'BEGIN { printf "GCC_PREPROCESSOR_DEFINITIONS ="; for (i = 0; i < 100000; i++) printf " e%d", i; printf "\n" }' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "100,000 definitions" '' '0:' $XO "$W/project.xcodeproj"
[ "$(grep -c '^-De[0-9]*$' "$T/raw")" = 100000 ] && pass "each its -D argument" || flunk "100,000 definitions: $(grep -c '^-De' "$T/raw") printed"
# shellcheck disable=SC2086
hostile "100,000 definitions, a cap of 500000" 500000 '1:*GCC_PREPROCESSOR_DEFINITIONS*more than 500000 bytes*' $XO \
  "$W/project.xcodeproj"
xc /dev/null
{ printf '#include "d1.xcconfig"\n'; cat "$W/config/target.xcconfig"; } >"$T/top" && cp "$T/top" "$W/config/target.xcconfig"
i=1
while [ "$i" -le 31 ]; do
  { [ "$i" = 31 ] || printf '#include "d%d.xcconfig"\n' $((i + 1)); printf 'OTHER_CFLAGS = $(inherited) -D%d\n' "$i"; } >"$W/config/d$i.xcconfig"
  i=$((i + 1))
done
# shellcheck disable=SC2086
hostile "\$(inherited) through 32 files of includes" '' '1:*OTHER_CFLAGS*inherited*' $XO "$W/project.xcodeproj"
printf 'OTHER_CFLAGS = -D$(X\n' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "a \$( unterminated" '' '1:*OTHER_CFLAGS*unterminated*' $XO "$W/project.xcodeproj"
awk 'BEGIN { printf "OTHER_CFLAGS = "; for (i = 0; i < 100000; i++) printf "$("; printf "\n" }' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "100,000 \$( unterminated, each in the last" '' '1:*OTHER_CFLAGS*' $XO "$W/project.xcodeproj"
printf 'OTHER_CFLAGS = -Da\377\376b\n' >"$T/lines"
xc "$T/lines"
# shellcheck disable=SC2086
hostile "an argument not UTF-8" '' '1:*config/target.xcconfig:6: not UTF-8*' $XO "$W/project.xcodeproj"

# The output cap: definitions as many as the settings' cap allows give more output than flags may print.
defs=$(awk 'BEGIN { for (i = 0; i < 30000; i++) printf "a "; }')
gen "GCC_PREPROCESSOR_DEFINITIONS = \"$defs\";"
rc=0
# shellcheck disable=SC2086
limit 20 env DRYDOCK_XCODE_OUTPUT_CAP=110000 "$X" flags $ALL --language c "$W/project.xcodeproj" >"$T/raw" 2>"$T/err" || rc=$?
case $rc:$(cat "$T/err") in
  (1:*"more than 110000 bytes"*) [ -s "$T/raw" ] && flunk "the cap: printed" || pass "output past the cap is refused: $(cat "$T/err")" ;;
  (*) flunk "the cap: exit $rc, $(cut -c1-300 "$T/err")" ;;
esac
rc=0
# shellcheck disable=SC2086
limit 20 env DRYDOCK_XCODE_OUTPUT_CAP=200000 "$X" flags $ALL --language c "$W/project.xcodeproj" >"$T/raw" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] && [ "$(grep -c '^-Da$' "$T/raw")" = 30000 ] && pass "control: under the cap they are printed" ||
  flunk "the cap's control: exit $rc, $(cut -c1-300 "$T/err")"

# Every name Xcode 27.2 knows is classified; one it does not is not.
# shellcheck disable=SC2046
"$X" classify $(cat "$FX/CATALOG.txt") >"$T/classes" 2>"$T/err" || flunk "classify: $(cat "$T/err")"
if [ "$(cut -f1 "$T/classes")" = "$(cat "$FX/CATALOG.txt")" ]; then
  if grep -v -e '	translated$' -e '	no-effect$' "$T/classes" >"$T/unk"; then flunk "unclassified: $(tr '\n' ' ' <"$T/unk" | cut -c1-600)"
  else pass "all $(wc -l <"$T/classes" | tr -d ' ') names of CATALOG.txt classify: $(grep -c '	translated$' "$T/classes") translated, $(grep -c '	no-effect$' "$T/classes") with no compile effect"; fi
else flunk "classify did not print one line per catalog name, in order"; fi
for nm in GCC_OPTIMIZATION_LEVEL HEADER_SEARCH_PATHS CLANG_ENABLE_MODULES GCC_PREFIX_HEADER SDKROOT; do
  grep -qxF "$nm	translated" "$T/classes" || flunk "$nm is not classified translated"
done
for nm in INFOPLIST_FILE CODE_SIGN_IDENTITY OTHER_LDFLAGS; do
  grep -qxF "$nm	no-effect" "$T/classes" || flunk "$nm is not classified as no compile effect"
done
case $("$X" classify NOT_A_SETTING_XCODE_KNOWS) in
  ("NOT_A_SETTING_XCODE_KNOWS	unknown") pass "a name Xcode does not know is unknown" ;;
  (*) flunk "a name Xcode does not know is not unknown" ;;
esac

# Usage.
lay settings-inherited-bottom
usage() {  # WHAT ARG...
  _what=$1; shift
  rc=0; "$X" flags "$@" >"$T/raw" 2>"$T/err" || rc=$?
  case $(sed -n 1p "$T/err") in ('usage: drydock-xcode flags '*) _ok=1 ;; (*) _ok=0 ;; esac
  [ "$rc" = 2 ] && [ "$_ok" = 1 ] && [ ! -s "$T/raw" ] && pass "usage: $_what exits 2" || flunk "usage: $_what: exit $rc, $(cat "$T/err")"
}
usage "no language" --target Lib "$W/project.xcodeproj"
usage "a language not of the four" --target Lib --language swift "$W/project.xcodeproj"
usage "two languages" --target Lib --language c --language c "$W/project.xcodeproj"
usage "no target" --language c "$W/project.xcodeproj"
usage "no project" --target Lib --language c
usage "an unknown option" --frob x --target Lib --language c "$W/project.xcodeproj"
usage "a relative --sdk-path" --sdk-path rel --target Lib --language c "$W/project.xcodeproj"
usage "--all-refusals twice" --all-refusals --all-refusals --target Lib --language c "$W/project.xcodeproj"
"$X" flags 2>&1 | grep -q -e '\[--all-refusals\]' && pass "the usage line offers --all-refusals" ||
  flunk "the usage line does not offer --all-refusals"
rc=0; "$X" classify >"$T/raw" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] && pass "usage: classify without a name exits 2" || flunk "classify without a name: exit $rc"
gen 'OTHER_CFLAGS = "";'
# shellcheck disable=SC2086
rc=0; "$X" flags $ALL --language c "$W/project.xcodeproj" >&- 2>"$T/err" || rc=$?
[ "$rc" = 1 ] && pass "a closed stdout exits 1" || flunk "a closed stdout: exit $rc, $(cat "$T/err")"

# The man page states the rules.
MAN=$(cd "$HERE/../.." && pwd)/man/drydock-xcode.1
sed 's/\\-/-/g' "$MAN" | tr '\n' ' ' >"$T/man"
for want in 'drydock-xcode flags' 'compiler-default' 'refused for the target' 'x86_64' 'header maps' \
  'In flags, a header map hmap refuses does not end the list' \
  'relative to PROJECT_DIR, the directory Xcode compiles in'; do
  case $(cat "$T/man") in
    (*"$want"*) pass "the man page says $want" ;;
    (*) flunk "the man page does not say $want" ;;
  esac
done

echo "flags_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: flags_test.sh'
