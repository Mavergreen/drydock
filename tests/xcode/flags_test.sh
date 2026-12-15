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
#   C or C++ standard unset, where Xcode passes no -std=, gets the -std= of the standard Apple clang 27.2 then uses,
#   as settings-std-default's macros goldens show it in each language, where settings-standards' goldens put a
#   -std=, as for compiler-default, as settings-std-explicit's CompilerDefault shows it. GCC_OPTIMIZATION_LEVEL 3 and s give
#   settings-compile's -O3 and -Os in every language; 0 gives -O0 in every language, with libc++'s debug hardening
#   in C++ and Objective-C++ (settings-optimization-types), refused beside WARNING_CFLAGS or a -std= Xcode passes. Warnings give settings-warnings' arguments for its values (YES, NO, YES_ERROR,
#   YES_AGGRESSIVE as it sets them), in each language as its goldens show, for every product type and with ARC, as
#   the goldens of both show the warnings alike; another value is refused. WARNING_CFLAGS' words follow
#   -Wno-semicolon-before-method-body and a -std= drydock says, before a -std= Xcode passes, -fno-cxx-modules,
#   -fobjc-arc, -fobjc-weak and -fmodules (settings-warnings-beside), a tool's -gmodules in C and Objective-C
#   (settings-warnings-tool) and a static library's -stdlib=libc++ (settings-warnings-libcxx), and are refused beside another argument there; -g is pinned for GCC_GENERATE_DEBUGGING_SYMBOLS and DEBUG_INFORMATION_FORMAT unset and dwarf,
#   YES and dwarf-with-dsym, NO and dwarf, unset and dwarf-with-dsym, YES and dwarf, any other pair refused. -target is x86_64-apple-macosV for a deployment
#   target V a settings golden shows, inferred but for 12.0 and 27.2 (below), another refused. Every name in CATALOG.txt classifies (classify, for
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

B=$T/b S=$T/s D=$T/d B0=$T/b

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

# Most goldens' compiles are x86_64 ones only because the capture built with ARCHS=x86_64 among the build's overrides
# (TOOLS says BUILD_ARCHS=x86_64), Xcode 27.2's ARCHS being arm64 for them; flags refuses an arch ARCHS lacks, so lay
# sets ARCHS = x86_64 in the copy's project-level configurations, as that override does, and lay_plain does not.
# lay_built mirrors the capture: it falls back to ARCHS=x86_64 only where Xcode's ARCHS compiles no x86_64, which is
# where the built configuration's settings golden prints an ARCHS without x86_64 (settings-debug's Debug, arm64 with
# ONLY_ACTIVE_ARCH = YES) or prints ONLY_ACTIVE_ARCH = YES with more than one, whose build compiles the arm64
# runner's alone (settings-debug-archs' Both, x86_64 arm64), and builds with none where it names x86_64 otherwise
# (settings-archs' X86 and Both, settings-debug-archs' X86, whose one is x86_64). The project-level ARCHS lay sets
# stands only where no target level sets one: Both's target sets x86_64 arm64, so its copy keeps that, and its
# x86_64 compile is the one flags gives for --arch x86_64 from it, which is the golden's as the fallback built it.
grep -qx 'Xcode .* BUILD_ARCHS=x86_64' "$FX/TOOLS" || { echo "flags_test: TOOLS does not say BUILD_ARCHS=x86_64" >&2; exit 1; }
lay_plain() {  # NAME: the fixture copied to $T/w/NAME (lay_copy); W its real path, B its build directory
  lay_copy "$1"
}
lay() {  # NAME: lay_plain, with ARCHS = x86_64
  lay_plain "$1" && project_set "$W" 'ARCHS = x86_64;'
}
# fell_back NAME T C: 0 when the capture built T's configuration C with its ARCHS=x86_64 fallback.
fell_back() {
  ! awk '$1 == "ONLY_ACTIVE_ARCH" && $3 == "YES" { y = 1 }
    $1 == "ARCHS" && $2 == "=" { for (i = 3; i <= NF; i++) if ($i == "x86_64") x = 1; a = NF - 2; n++ }
    END { exit !(n == 1 && x && !(y && a > 1)) }' "$FX/$1/golden.settings.$2.$3.txt"
}
lay_built() {  # NAME T C: lay, or lay_plain where the capture built T with Xcode's own ARCHS; counted in plain
  if fell_back "$@"; then lay "$1"; else plain="$plain $1/$2"; lay_plain "$1"; fi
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

# default_std LANG: the -std= of the standard Apple clang 27.2 takes in LANG when Xcode passes none, read off
# settings-std-default's golden.macros.Default.LANG.txt (clang -E -dM under Xcode's own arguments) by the values
# ISO C and C++ give __STDC_VERSION__ and __cplusplus, gnu when __STRICT_ANSI__ is undefined; nothing for another.
default_std() {
  awk '
    $1 == "#define" && $2 == "__STDC_VERSION__" { v = $3 }
    $1 == "#define" && $2 == "__cplusplus" { p = $3 }
    $1 == "#define" && $2 == "__STRICT_ANSI__" { strict = 1 }
    END {
      if (v == "199901L") s = "99"; else if (v == "201112L") s = "11"; else if (v == "201710L") s = "17"
      if (p == "201103L") s2 = "11"; else if (p == "201402L") s2 = "14"; else if (p == "201703L") s2 = "17"
      if (s != "" && p == "") print "-std=" (strict ? "c" : "gnu") s
      else if (s2 != "" && v == "") print "-std=" (strict ? "c++" : "gnu++") s2
    }' "$FX/settings-std-default/golden.macros.Default.$1.txt"
}
# with_std STD < golden-less-lists: the -std= line STD inserted where settings-standards' goldens put it, after
# -Wno-semicolon-before-method-body, in C and in C++.
with_std() {
  awk -v std="$1" '{ print } $0 == "-Wno-semicolon-before-method-body" { print std; n++ } END { exit n != 1 }'
}
for l in c objective-c c++ objective-c++; do
  [ -n "$(default_std "$l")" ] || { echo "flags_test: settings-std-default's $l macros name no standard" >&2; exit 1; }
done
[ "$(default_std c)" = -std=gnu17 ] && [ "$(default_std objective-c)" = -std=gnu11 ] &&
  [ "$(default_std c++)" = -std=gnu++14 ] && [ "$(default_std objective-c++)" = -std=gnu++14 ] &&
  pass "settings-std-default's macros: Apple clang 27.2 defaults to gnu17 in C, gnu11 in Objective-C, gnu++14 in C++ and Objective-C++" ||
  flunk "settings-std-default's macros give $(default_std c) $(default_std objective-c) $(default_std c++) $(default_std objective-c++)"

# The goldens: every built fixture's targets and languages.
: >"$T/fired"
n=0 nstd=0 lines=0 ident=0 npend=0 plain=
: >"$T/stdfx"
for d in "$FX"/*/; do
  name=$(basename "$d")
  pending "$name" && continue
  [ -f "$d/capture.txt" ] || continue
  [ "$(sed -n 's/^kind //p' "$d/capture.txt")" = build ] || continue
  c=$(configs "$name" | sed -n 1p)
  sed -n 's/^languages //p' "$d/capture.txt" >"$T/langs"
  while read -r t langs; do
    for l in $langs; do
      g=$d/golden.flags.$t.$l.txt
      [ -f "$g" ] || { flunk "$name: no golden for $t $l"; continue; }
      if pending_flags "$name/golden.flags.$t.$l.txt"; then
        # Every refusal listed: none of the header maps', none of the standards', and some.
        lay_built "$name" "$t" "$c" || { flunk "$name: could not copy it"; continue; }
        run "$W" --all-refusals --configuration "$c" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" \
          --language "$l" "$W/project.xcodeproj"
        if grep -q 'flags needs the header maps' "$T/err"; then
          flunk "$name $t $l: pending, refused for its header maps: $(grep 'flags needs the header maps' "$T/err" | cut -c1-300)"
        elif [ "$rc" = 0 ]; then
          flunk "$name $t $l: PENDING-FLAGS lists it, yet flags exits 0: take it off once its golden compares"
        elif grep -q '_LANGUAGE_STANDARD' "$T/err"; then
          flunk "$name $t $l: pending, refused for its standard: $(grep '_LANGUAGE_STANDARD' "$T/err" | cut -c1-300)"
        elif grep -q 'CLANG_ENABLE_MODULES' "$T/err"; then
          flunk "$name $t $l: pending, refused for modules: $(grep 'CLANG_ENABLE_MODULES' "$T/err" | cut -c1-300)"
        elif grep -q 'GCC_OPTIMIZATION_LEVEL' "$T/err"; then
          flunk "$name $t $l: pending, refused for its optimization level: $(grep 'GCC_OPTIMIZATION_LEVEL' "$T/err" | cut -c1-300)"
        elif grep -qE '(CLANG|GCC)_WARN|WARNING_CFLAGS|DEBUG_INFORMATION_FORMAT|GCC_GENERATE_DEBUGGING_SYMBOLS' "$T/err" &&
          ! grep -q 'WARNING_CFLAGS = .*: no golden pins where Xcode puts .*, a word not starting -W$' "$T/err" &&
          ! grep -q "WARNING_CFLAGS = .*: SRCROOT, which it refers to, puts a space in it (.*), and no golden pins how Xcode splits WARNING_CFLAGS then$" "$T/err"; then
          flunk "$name $t $l: pending, refused for a warning or debug information: $(grep -E '_WARN|WARNING_CFLAGS|DEBUG' "$T/err" | cut -c1-300)"
        elif [ "$rc" != 1 ] || [ -s "$T/raw" ] || grep -q 'compiler-default' "$T/err"; then
          flunk "$name $t $l: pending: exit $rc, $(cut -c1-300 "$T/err")"
        else npend=$((npend + 1)); fi
        continue
      fi
      n=$((n + 1))
      expect "$g" "$name" "$t" "$l" >"$T/want" || { flunk "$name $t $l: could not read the golden"; continue; }
      lay_built "$name" "$t" "$c" || { flunk "$name: could not copy it"; continue; }
      run "$W" --configuration "$c" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" --language "$l" \
        "$W/project.xcodeproj"
      if ! grep -q '^-std=' "$T/want"; then
        # The golden's target leaves the standard to the compiler: Apple clang 27.2's, said.
        with_std "$(default_std "$l")" <"$T/want" >"$T/want2" && mv "$T/want2" "$T/want" ||
          { flunk "$name $t $l: no place for a -std= in its golden"; continue; }
        nstd=$((nstd + 1)); echo "$name" >>"$T/stdfx"
      fi
      if [ "$rc" != 0 ]; then flunk "$name $t $l: exit $rc, $(cut -c1-400 "$T/err")"; continue; fi
      census_same "$W" --configuration "$c" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target "$t" \
        --language "$l" "$W/project.xcodeproj"
      if cmp -s "$T/out" "$T/want"; then lines=$((lines + $(wc -l <"$T/want")))
      else flunk "$name $t $l: not the golden's arguments: $(diff "$T/want" "$T/out" | head -20 | tr '\n' ' ')"; fi
    done
  done <"$T/langs"
done
[ "$n" -ge 29 ] && pass "$n targets and languages ($nstd with Apple clang 27.2's standard said): $lines arguments equal the goldens'" \
  || flunk "only $n goldens compared (want 29 or more)"
# Laid with Xcode's own ARCHS: settings-archs' X86 and Both, which set ARCHS, and the deployment targets whose
# ARCHS_STANDARD holds x86_64; settings-debug's Lib and settings-debug-archs' Both with the fallback.
case " $plain " in
  (*" settings-archs/X86 settings-archs/Both settings-debug-archs/X86 "*) case " $plain " in
    (*" settings-debug/"* | *" settings-debug-archs/Both "*) flunk "a fallback's build laid with Xcode's own ARCHS: $plain" ;;
    (*) pass "laid as built: Xcode's own ARCHS for$plain; ARCHS=x86_64 for the rest, settings-debug's Debug and settings-debug-archs' Both among them" ;;
  esac ;;
  (*) flunk "settings-archs' X86 and Both, settings-debug-archs' X86, not laid with Xcode's own ARCHS: $plain" ;;
esac
# A golden that pairs them (settings-debug-archs' Both, settings-debug-old's Std) is compared: off PENDING, settings
# printing its ARCHS whole.
noaa=0
for g in "$FX"/*/golden.settings.*.txt; do
  awk '$1 == "ONLY_ACTIVE_ARCH" && $3 == "YES" { y = 1 } $1 == "ARCHS" { n = NF - 2 } END { exit !(y && n > 1) }' "$g" ||
    continue
  f=${g#"$FX/"}; f=${f%%/*} tc=${g##*/golden.settings.}; tc=${tc%.txt}
  noaa=$((noaa + 1))
  pending "$f" && { echo "$g (PENDING)" >>"$T/oaa"; continue; }
  lay_plain "$f" || { echo "$g (could not copy it)" >>"$T/oaa"; continue; }
  rc=0
  limit 20 "$X" settings --configuration "${tc##*.}" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" \
    --target "${tc%.*}" "$W/project.xcodeproj" >"$T/raw" 2>"$T/err" || rc=$?
  [ "$rc" = 0 ] && grep -qxF "$(grep '^ARCHS = ' "$g")" "$T/raw" ||
    echo "$g (settings: exit $rc, $(cut -c1-200 "$T/err"))" >>"$T/oaa"
done
[ ! -s "$T/oaa" ] && [ "$noaa" -ge 2 ] &&
  pass "$noaa goldens pairing ONLY_ACTIVE_ARCH = YES with more than one arch, each compared, its ARCHS whole" ||
  flunk "goldens pairing ONLY_ACTIVE_ARCH = YES with several archs ($noaa): $(cat "$T/oaa" 2>/dev/null)"
[ "$npend" = "$(grep -c . "$FX/PENDING-FLAGS" 2>/dev/null)" ] &&
  pass "$npend goldens PENDING-FLAGS lists: flags refuses each, past its header maps" ||
  flunk "$npend of PENDING-FLAGS' goldens refused past their header maps"
[ "$ident" = "$n" ] && pass "$ident targets and languages: --all-refusals prints the same, exit 0" ||
  flunk "--all-refusals matched the plain run for $ident of $n"
[ "$nstd" -ge 4 ] && grep -qx 'settings-std-default' "$T/stdfx" &&
  pass "$nstd goldens leaving the standard to the compiler, settings-std-default's among them, compared with its -std= said" ||
  flunk "$nstd goldens compared leaving the standard to the compiler (want settings-std-default's four and more)"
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
# arguments, none (its own comparison waits on PENDING-FLAGS); pinned for an application alone, so refused for
# settings-headermap's Lib, a static library.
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
project_set "$W" 'USE_HEADERMAP = NO;' || exit 1
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
case $rc:$(cat "$T/err") in
  (1:*'USE_HEADERMAP = NO (project:Release) for a com.apple.product-type.library.static'*'but for a com.apple.product-type.application'*)
    [ -s "$T/raw" ] && flunk "USE_HEADERMAP = NO for a static library: printed" ||
      pass "flags refuses USE_HEADERMAP = NO for a static library, pinned for an application alone" ;;
  (*) flunk "USE_HEADERMAP = NO for a static library: exit $rc, $(cat "$T/err")" ;;
esac

# Positive control: a golden one argument off fails the comparison.
lay settings-defines
expect "$FX/settings-defines/golden.flags.Lib.c.txt" settings-defines Lib c | sed 's/^-DPLAIN$/-DPLAINER/' |
  with_std "$(default_std c)" >"$T/off2" || exit 1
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
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
has "a quoted search path with a space is one -I argument, an unquoted one two" '-I@PROJECT@/My Dir' \
  '-I@PROJECT@/Split' '-IDir' '-Iother'
lay settings-defines
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
has "a definition's backslash-escaped quote is kept, and its space splits it" '-DQUOTED="a' '-Db"' '-DEMPTY='
# settings-spaced is laid out as its capture.txt's `under with space` had Xcode build it, the project and the build
# directory each in a directory with a space, so its golden compares a compile with a space in each path.
lay settings-spaced
case $W:$B in
  (*"/settings-spaced/with space:$T/b/with space") pass "settings-spaced laid out under 'with space', its --build-dir too" ;;
  (*) flunk "settings-spaced laid out at $W, built in $B, not under 'with space'" ;;
esac
# The arguments go to a consumer one a line, a line break refused: read back into an argument vector, each spaced
# or quoted argument reaches a C compiler whole, its -D defining the macro and its -I finding the header.
# rt_compile W SOURCE-LINES: rc, $T/rt (cc -E -P of the source, given the -D and -I lines of $T/raw).
rt_compile() {
  printf '#define RT_STR(x) #x\n#define XS(x) RT_STR(x)\n%s\n' "$2" >"$T/rt.c" || exit 1
  set --
  while IFS= read -r _a; do
    case $_a in (-D* | -I*) set -- "$@" "$_a" ;; esac
  done <"$T/raw"
  rc=0
  limit 20 cc -E -P "$@" "$T/rt.c" >"$T/rt" 2>"$T/rterr" || rc=$?
}
# shellcheck disable=SC2086
run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
[ "$rc" = 0 ] && grep -qxF -e "-DDIR=$W" "$T/raw" && grep -qxF -e "-I$W/inc" "$T/raw" &&
  grep -qxF -e "-I$B/Release/include" "$T/raw" && grep -qxF -e "-F$B/Release" "$T/raw" &&
  pass "settings-spaced: each path with a space one argument, one line" ||
  flunk "settings-spaced: exit $rc, $(grep -e '^-[DIF]' "$T/raw" | tr '\n' ' ' | cut -c1-400)"
# The 10.9 guest alone has no working cc (its /usr/bin/cc a shim with no developer tools behind it, as
# rebase_oracle_test says): there it is said and not compiled; on any other host a cc that does not work fails.
echo 'int x;' >"$T/probe.c" || exit 1
no_tools_10_9() {
  [ "$(uname -s)" = Darwin ] && case $(uname -r) in (13.*) ! xcode-select -p >/dev/null 2>&1 ;; (*) false ;; esac
}
if ! limit 20 cc -E -P "$T/probe.c" >/dev/null 2>&1; then
  if no_tools_10_9; then echo "NOTE 10.9 with no developer tools, the guest: the spaced and quoted arguments are not compiled"
  else flunk "no working cc here, and this is not 10.9 without developer tools: the spaced and quoted arguments are not compiled"
  fi
else
  echo 'inc_h_found' >>"$W/inc/inc.h" || exit 1
  rt_compile "$W" '#include "inc.h"
XS(DIR)'
  [ "$rc" = 0 ] && [ ! -s "$T/rterr" ] && grep -qxF 'inc_h_found' "$T/rt" && grep -qxF "\"$W\"" "$T/rt" &&
    pass "settings-spaced's arguments, read back one a line, reach cc whole: DIR is the spaced path, inc.h found" ||
    flunk "settings-spaced's arguments through cc: exit $rc, $(cat "$T/rt" "$T/rterr" | tr '\n' ' ' | cut -c1-300)"
  lay settings-quotes
  run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
  rt_compile "$W" 'XS(NAME) XS(A) XS(S)
#if defined(ECD) && defined(XTU)
both
#endif'
  [ "$rc" = 0 ] && [ ! -s "$T/rterr" ] && grep -qxF '"Foo" "x y" "q r"' "$T/rt" && grep -qxF both "$T/rt" &&
    pass "settings-quotes' arguments, read back one a line, reach cc whole: NAME Foo, A x y, S q r, ECD and XTU" ||
    flunk "settings-quotes' arguments through cc: exit $rc, $(cat "$T/rt" "$T/rterr" | tr '\n' ' ' | cut -c1-300)"
fi
B=$B0  # settings-spaced's, with a space, is not the build directory of what follows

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
# A standard left unset: Apple clang 27.2's, said, one -std= in each language.
lay settings-empty
for l in c objective-c c++ objective-c++; do
  # shellcheck disable=SC2086
  run "$W" $ALL --language "$l" "$W/project.xcodeproj"
  [ "$rc" = 0 ] && [ "$(grep -c '^-std=' "$T/out")" = 1 ] && grep -qxF -e "$(default_std "$l")" "$T/out" &&
    pass "a standard left unset gives $(default_std "$l") in $l" ||
    flunk "a standard left unset, in $l: exit $rc, $(grep '^-std=' "$T/out" | tr '\n' ' ') $(cut -c1-200 "$T/err")"
done
# The standard with CLANG_ENABLE_MODULES: -fno-cxx-modules is pinned for the pairs the goldens compared above show
# (gnu++0x with modules unset and NO, settings-standards-modules'; with YES, settings-compile's On); another, gnu++11 or
# c++14 with YES, is refused.
gen 'CLANG_ENABLE_MODULES = YES;'
# shellcheck disable=SC2086
refused "CLANG_CXX_LANGUAGE_STANDARD = c++14 with CLANG_ENABLE_MODULES = YES" "$W" \
  'CLANG_CXX_LANGUAGE_STANDARD = c++14 (target:Release): no golden pins its clang arguments in c++' -- $ALL \
  --language c++ "$W/project.xcodeproj"
lay settings-standards
project_set "$W" 'CLANG_ENABLE_MODULES = YES;' || exit 1
refused "CLANG_CXX_LANGUAGE_STANDARD = gnu++11 with CLANG_ENABLE_MODULES = YES" "$W" \
  'CLANG_CXX_LANGUAGE_STANDARD = gnu++11 (target:Release): no golden pins its clang arguments in objective-c++' -- \
  --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Gnu99 --language objective-c++ "$W/project.xcodeproj"
lay settings-empty
project_set "$W" 'CLANG_ENABLE_MODULES = NO;' || exit 1
refused "the C++ standard unset with CLANG_ENABLE_MODULES = NO, in C++" "$W" \
  'CLANG_CXX_LANGUAGE_STANDARD is unset, and no golden pins its clang arguments in c++' -- --build-dir "$B" \
  --sdk-path "$S" --developer-dir "$D" --target Lib --language c++ "$W/project.xcodeproj"
# GCC_OPTIMIZATION_LEVEL 3 and s: settings-empty set to each compiles as its golden but for the -O line, which is
# settings-compile On's (3) or Off's (s) in each language. 0, which settings-flipped's goldens pin in C and
# Objective-C, is refused in C++ and Objective-C++.
for row in 'On 3' 'Off s'; do
  set -- $row
  lay settings-empty
  project_set "$W" "GCC_OPTIMIZATION_LEVEL = $2;" || exit 1
  for l in c objective-c c++ objective-c++; do
    o=$(grep '^-O' "$FX/settings-compile/golden.flags.$1.$l.txt")
    [ "$(grep -c '^-O' "$FX/settings-compile/golden.flags.$1.$l.txt")" = 1 ] && [ "$o" = "-O$2" ] ||
      flunk "settings-compile $1's $l compile holds not one -O$2: $o"
    expect "$FX/settings-empty/golden.flags.Lib.$l.txt" settings-empty Lib "$l" | with_std "$(default_std "$l")" |
      awk -v o="$o" '$0 == "-Os" { print o; n++; next } { print } END { exit n != 1 }' >"$T/want" ||
      flunk "settings-empty's $l golden holds not one -Os"
    run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language "$l" "$W/project.xcodeproj"
    [ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" &&
      pass "settings-empty at GCC_OPTIMIZATION_LEVEL = $2 compiles $l as its golden, with settings-compile $1's $o" ||
      flunk "settings-empty at GCC_OPTIMIZATION_LEVEL = $2, in $l: exit $rc, $(diff "$T/want" "$T/out" | head -6 | tr '\n' ' ') $(cut -c1-200 "$T/err")"
  done
done
# 0's -D_LIBCPP_HARDENING_MODE in C++, straight after -Wno-semicolon-before-method-body with the standard unset
# (settings-optimization-types' Lib0 and App0), is refused beside an argument no golden shows it with there.
for l in c++ objective-c++; do
  gen 'GCC_OPTIMIZATION_LEVEL = 0;'
  # shellcheck disable=SC2086
  refused "GCC_OPTIMIZATION_LEVEL = 0 in $l beside a -std= Xcode passes" "$W" \
    "GCC_OPTIMIZATION_LEVEL = 0 (target:Release): no golden shows where its -D_LIBCPP_HARDENING_MODE goes beside CLANG_CXX_LANGUAGE_STANDARD's -std=c++14" \
    -- $ALL --language "$l" "$W/project.xcodeproj"
done
lay settings-empty
project_set "$W" 'GCC_OPTIMIZATION_LEVEL = 0;\nWARNING_CFLAGS = -Wall;' || exit 1
refused "GCC_OPTIMIZATION_LEVEL = 0 in C++ beside WARNING_CFLAGS" "$W" \
  "GCC_OPTIMIZATION_LEVEL = 0 (project:Release): no golden shows where its -D_LIBCPP_HARDENING_MODE goes beside WARNING_CFLAGS's -Wall" \
  -- --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c++ "$W/project.xcodeproj"
# Warnings and debug information: settings-warnings' Census, Flipped and Plain compile as their goldens (above). Each
# warning's arguments are pinned per value and language; a value none of them sets is refused, in every language,
# those whose goldens show no argument for it too.
WA="--build-dir $B --sdk-path $S --developer-dir $D"
warnings() {  # SED: settings-warnings laid out, its project edited by SED, which must change it
  lay settings-warnings
  sed "$1" "$W/project.xcodeproj/project.pbxproj" >"$T/pbx" || exit 1
  cmp -s "$T/pbx" "$W/project.xcodeproj/project.pbxproj" && { flunk "settings-warnings: '$1' changed nothing"; return; }
  cp "$T/pbx" "$W/project.xcodeproj/project.pbxproj"
}
warnings 's/CLANG_WARN_COMMA = YES;/CLANG_WARN_COMMA = YES_ERROR;/'
# shellcheck disable=SC2086
refused "a warning's value no golden sets, CLANG_WARN_COMMA = YES_ERROR" "$W" \
  'CLANG_WARN_COMMA = YES_ERROR (target:Release): no golden pins its clang arguments in c' -- $WA --target Census \
  --language c "$W/project.xcodeproj"
warnings 's/CLANG_WARN_OBJC_IMPLICIT_RETAIN_SELF = YES;/CLANG_WARN_OBJC_IMPLICIT_RETAIN_SELF = YES_ERROR;/'
for l in c objective-c; do
  # shellcheck disable=SC2086
  refused "CLANG_WARN_OBJC_IMPLICIT_RETAIN_SELF = YES_ERROR in $l, where YES and NO give nothing in c" "$W" \
    "CLANG_WARN_OBJC_IMPLICIT_RETAIN_SELF = YES_ERROR (target:Release): no golden pins its clang arguments in $l" -- \
    $WA --target Census --language "$l" "$W/project.xcodeproj"
done
warnings 's/GCC_WARN_64_TO_32_BIT_CONVERSION = NO;/GCC_WARN_64_TO_32_BIT_CONVERSION = YES_ERROR;/'
# shellcheck disable=SC2086
refused "GCC_WARN_64_TO_32_BIT_CONVERSION = YES_ERROR" "$W" \
  'GCC_WARN_64_TO_32_BIT_CONVERSION = YES_ERROR (target:Release): no golden pins its clang arguments in c++' -- $WA \
  --target Census --language c++ "$W/project.xcodeproj"
warnings 's/GCC_WARN_PROTOTYPE_CONVERSION = NO;/GCC_WARN_PROTOTYPE_CONVERSION = maybe;/'
# shellcheck disable=SC2086
refused "GCC_WARN_PROTOTYPE_CONVERSION, which Xcode 27.2 does not know, but YES or NO" "$W" \
  'GCC_WARN_PROTOTYPE_CONVERSION = maybe (target:Release): no golden pins its clang arguments in objective-c' -- $WA \
  --target Census --language objective-c "$W/project.xcodeproj"
# -g: three pairs of GCC_GENERATE_DEBUGGING_SYMBOLS and DEBUG_INFORMATION_FORMAT are pinned, and which of the two makes
# it no golden tells: any other pair is refused.
warnings 's/DEBUG_INFORMATION_FORMAT = dwarf;/DEBUG_INFORMATION_FORMAT = "dwarf-with-dsym";/'
# shellcheck disable=SC2086
refused "GCC_GENERATE_DEBUGGING_SYMBOLS = NO with DEBUG_INFORMATION_FORMAT = dwarf-with-dsym" "$W" \
  'GCC_GENERATE_DEBUGGING_SYMBOLS = NO (target:Release) with DEBUG_INFORMATION_FORMAT = dwarf-with-dsym (target:Release): no golden pins' \
  -- $WA --target Flipped --language objective-c++ "$W/project.xcodeproj"
for v in stabs; do
  lay settings-warnings
  project_set "$W" "DEBUG_INFORMATION_FORMAT = $v;" || exit 1
  # shellcheck disable=SC2086
  refused "DEBUG_INFORMATION_FORMAT = $v with GCC_GENERATE_DEBUGGING_SYMBOLS unset" "$W" \
    "DEBUG_INFORMATION_FORMAT = $v (project:Release) with GCC_GENERATE_DEBUGGING_SYMBOLS unset: no golden pins its clang arguments so in c" \
    -- $WA --target Plain --language c "$W/project.xcodeproj"
done
# WARNING_CFLAGS: its words follow -Wno-semicolon-before-method-body, and the -std= drydock says for a standard left
# unset, before what Xcode passes there of the standard, ARC, weak references and modules (settings-warnings-beside's
# goldens), and a static library's -stdlib=libc++ in C++ and Objective-C++ (settings-warnings-libcxx's); no golden
# holds them beside another argument there, so one refuses them. Plain, a static library, so in C++:
lay settings-warnings
project_set "$W" 'CLANG_CXX_LIBRARY = "libc++";\nCLANG_CXX_LANGUAGE_STANDARD = "gnu++11";' || exit 1
# shellcheck disable=SC2086
run "$W" $WA --target Plain --language c++ "$W/project.xcodeproj"
[ "$rc" = 0 ] && [ "$(grep -A3 -x -e -Wno-semicolon-before-method-body "$T/out" | tr '\n' ' ')" = \
  "-Wno-semicolon-before-method-body -Wall -Wpartial-availability -std=gnu++11 " ] &&
  grep -A1 -x -e -std=gnu++11 "$T/out" | grep -qx -e -stdlib=libc++ &&
  pass "WARNING_CFLAGS before a static library's -stdlib=libc++ in C++" ||
  flunk "WARNING_CFLAGS beside a static library's -stdlib=libc++: exit $rc, $(cut -c1-200 "$T/err")"
# shellcheck disable=SC2086
run "$W" $WA --target Plain --language c "$W/project.xcodeproj"
[ "$rc" = 0 ] && pass "control: a C++ library leaves Plain's C compile alone" || flunk "control: Plain in c: exit $rc, $(cat "$T/err")"
# A tool's -stdlib=libc++ no golden shows beside them: settings-warnings-tool's Decoder in C++.
lay settings-warnings-tool
# shellcheck disable=SC2086
refused "WARNING_CFLAGS beside a tool's -stdlib=libc++" "$W" \
  "WARNING_CFLAGS = -Wall (project:Release): no golden shows where its arguments go beside CLANG_CXX_LIBRARY's -stdlib=libc++" \
  -- $WA --target Decoder --language c++ "$W/project.xcodeproj"
# settings-warnings-tool's Decoder puts them before -gmodules, a tool's in C and Objective-C; an application's, and a
# tool's in C++ (its -stdlib=libc++ taken out), no golden shows.
GMOD="WARNING_CFLAGS = -Wall (project:Release): no golden shows where its arguments go beside CLANG_ENABLE_MODULE_DEBUGGING's -gmodules"
lay settings-compile-app
project_set "$W" 'WARNING_CFLAGS = -Wall;' || exit 1
# shellcheck disable=SC2086
refused "WARNING_CFLAGS beside an application's -gmodules" "$W" "$GMOD" -- $WA --target AppOn --language c "$W/project.xcodeproj"
lay settings-warnings-tool
sed '/CLANG_CXX_LIBRARY = /d' "$W/project.xcodeproj/project.pbxproj" >"$T/pbx" && cp "$T/pbx" "$W/project.xcodeproj/project.pbxproj" || exit 1
# shellcheck disable=SC2086
refused "WARNING_CFLAGS beside a tool's -gmodules in C++" "$W" "$GMOD" -- $WA --target Decoder --language c++ "$W/project.xcodeproj"
# compiler-default compiles as a standard left unset (settings-std-explicit), so beside WARNING_CFLAGS too.
lay settings-warnings
# shellcheck disable=SC2086
run "$W" $WA --target Plain --language c "$W/project.xcodeproj"
cp "$T/out" "$T/unset"
project_set "$W" 'GCC_C_LANGUAGE_STANDARD = "compiler-default";' || exit 1
# shellcheck disable=SC2086
run "$W" $WA --target Plain --language c "$W/project.xcodeproj"
[ "$rc" = 0 ] && cmp -s "$T/out" "$T/unset" && grep -q '^-Wpartial-availability$' "$T/out" &&
  pass "WARNING_CFLAGS with the C standard compiler-default: as with it unset" ||
  flunk "WARNING_CFLAGS with compiler-default: exit $rc, $(diff "$T/unset" "$T/out" | head -4 | tr '\n' ' ') $(cut -c1-200 "$T/err")"
# The warnings' arguments are the product type's and ARC's alike wherever a golden shows both: settings-product-types'
# application, framework and tool compile them as settings-empty's static library does, and settings-objc's Arc as
# NoArc but for -fobjc-arc and -fobjc-weak. flags gives a warning's arguments for every product type and with ARC.
for t in App Fw Tool; do
  sed -n '/^-x$/,/^-fpascal-strings$/p' "$FX/settings-empty/golden.flags.Lib.objective-c.txt" >"$T/w1"
  sed -n '/^-x$/,/^-fpascal-strings$/p' "$FX/settings-product-types/golden.flags.$t.objective-c.txt" >"$T/w2"
  [ "$(grep -c '^-W' "$T/w1")" -ge 40 ] && cmp -s "$T/w1" "$T/w2" &&
    pass "settings-product-types' $t warns as settings-empty's static library" ||
    flunk "settings-product-types' $t: its warnings are not settings-empty's: $(diff "$T/w1" "$T/w2" | head -4 | tr '\n' ' ')"
done
grep -v -e '^-fobjc-arc$' -e '^-fobjc-weak$' -e '\.build/' -e 'SharedPrecompiledHeaders' -e '^@PROJECT@/prefix.h$' \
  "$FX/settings-objc/golden.flags.Arc.objective-c.txt" >"$T/w1"
grep -v -e '\.build/' -e '^@PROJECT@/prefix.h$' "$FX/settings-objc/golden.flags.NoArc.objective-c.txt" >"$T/w2"
[ "$(grep -c '^-W' "$T/w1")" -ge 40 ] && cmp -s "$T/w1" "$T/w2" &&
  pass "settings-objc's Arc warns as NoArc" || flunk "settings-objc's Arc warns otherwise than NoArc: $(diff "$T/w1" "$T/w2" | head -4 | tr '\n' ' ')"
warnings '/WARNING_CFLAGS = "-Wextra/d'
project_set "$W" 'CLANG_ENABLE_OBJC_ARC = YES;' || exit 1
expect "$FX/settings-warnings/golden.flags.Census.objective-c.txt" settings-warnings Census objective-c |
  with_std "$(default_std objective-c)" |
  awk '/^-std=/ { print; print "-fobjc-arc"; skip = 1; next } skip && $0 == "-fpascal-strings" { skip = 0 } !skip' >"$T/want"
# shellcheck disable=SC2086
run "$W" $WA --target Census --language objective-c "$W/project.xcodeproj"
[ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" &&
  pass "Census with ARC and no WARNING_CFLAGS compiles objective-c as its golden, less those, with -fobjc-arc" ||
  flunk "Census with ARC: exit $rc, $(diff "$T/want" "$T/out" | head -6 | tr '\n' ' ') $(cut -c1-200 "$T/err")"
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
# Spaces a reference brings into a value split into words: one to $(PROJECT_DIR), $(SRCROOT) or $(BUILT_PRODUCTS_DIR),
# as Xcode derives them, stays within its word in GCC_PREPROCESSOR_DEFINITIONS, HEADER_SEARCH_PATHS and
# FRAMEWORK_SEARCH_PATHS, as settings-spaced's goldens show; anywhere else no golden pins, so it is refused, as is a
# space, quote or backslash another reference brings in. Spaces written in the value split as settings-space-in-path
# pins.
spaced() {  # DIR: W copied to $T/DIR/p, W2 its real path
  rm -rf "$T/$1" && mkdir "$T/$1" && cp -R "$W" "$T/$1/p" && W2=$(cd -P "$T/$1/p" && pwd)
}
setv() {  # NAME VALUE: gen with NAME = VALUE, escaped for the pbxproj and for awk -v
  gen "$1 = \"$(printf '%s' "$2" | sed 's/[\\"]/\\&/g; s/\\/\\\\/g')\";"
}
gen 'HEADER_SEARCH_PATHS = "$(SRCROOT)/include";\nGCC_PREPROCESSOR_DEFINITIONS = "P=$(PROJECT_DIR)";'
spaced 'my proj'
# shellcheck disable=SC2086
run "$W2" $ALL --language c "$W2/project.xcodeproj"
has "a project path's space kept within its word, in a search path and a definition" '-I@PROJECT@/include' '-DP=@PROJECT@'
gen 'HEADER_SEARCH_PATHS = "$(inherited) tinc";'
project_set "$W" 'HEADER_SEARCH_PATHS = "$(SRCROOT)/pinc";' || exit 1
spaced 'my proj'
# shellcheck disable=SC2086
run "$W2" $ALL --language c "$W2/project.xcodeproj"
has "a project path's space kept within its word through \$(inherited)" '-I@PROJECT@/pinc' '-Itinc'
gen 'HEADER_SEARCH_PATHS = "$(inherited:lower)";'
project_set "$W" 'HEADER_SEARCH_PATHS = "$(SRCROOT)/pinc";' || exit 1
spaced 'my proj'
# shellcheck disable=SC2086
refused "a project path's space through \$(inherited) with an operator" "$W2" \
  'HEADER_SEARCH_PATHS, which it refers to, puts a space, tab, quote or backslash in it' -- $ALL --language c \
  "$W2/project.xcodeproj"
gen 'OTHER_CFLAGS = "$(inherited) -DY";'
project_set "$W" 'OTHER_CFLAGS = "-I$(SRCROOT)/x";' || exit 1
spaced 'my proj'
# shellcheck disable=SC2086
run "$W2" $ALL --language c "$W2/project.xcodeproj"
has "a project path's space kept within its word in OTHER_CFLAGS through \$(inherited)" '-I@PROJECT@/x' '-DY'
mkdir -p "$T/b x"
gen 'OTHER_CFLAGS = "";'
run "$W" --build-dir "$T/b x" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
[ "$rc" = 0 ] && grep -qxF -e "-I$T/b x/Release/include" "$T/raw" && grep -qxF -e "-F$T/b x/Release" "$T/raw" &&
  pass "a --build-dir with a space kept within its word in Xcode's default search paths" ||
  flunk "a --build-dir with a space: exit $rc, $(grep -e '^-[IF]' "$T/raw" | tr '\n' ' ') $(cut -c1-200 "$T/err")"
# settings-spaced-flags: a project path's space kept within its word in OTHER_CFLAGS and USER_HEADER_SEARCH_PATHS;
# in OTHER_CPLUSPLUSFLAGS, which no golden splits so, refused. Its WARNING_CFLAGS' -DWC=$(SRCROOT)/w, which Xcode puts
# after the implicit search paths, is refused for the kept space, as is a -W word's, which no golden shows; a word
# not starting -W is refused anyway, as one golden does not tell why it moved.
gen 'OTHER_CFLAGS = "-I$(SRCROOT)/include";\nUSER_HEADER_SEARCH_PATHS = "$(SRCROOT)/u";'
spaced 'my proj'
# shellcheck disable=SC2086
run "$W2" $ALL --language c "$W2/project.xcodeproj"
has "a project path's space kept within its word in OTHER_CFLAGS and USER_HEADER_SEARCH_PATHS" \
  '-I@PROJECT@/include' '-I@PROJECT@/u'
for wc in '-Wall -DWC=$(SRCROOT)/w' '-Wall -Wfoo=$(SRCROOT)/w'; do
  gen "WARNING_CFLAGS = \"$wc\";"
  spaced 'my proj'
  # shellcheck disable=SC2086
  refused "WARNING_CFLAGS = $wc, a project path's space in a word" "$W2" WARNING_CFLAGS \
    'SRCROOT, which it refers to, puts a space in it' 'splits WARNING_CFLAGS then' -- $ALL --language c "$W2/project.xcodeproj"
done
for wc in '-Wall -DWC=1' '-Wall -fno-common'; do
  gen "WARNING_CFLAGS = \"$wc\";"
  spaced 'my proj'
  # shellcheck disable=SC2086
  refused "WARNING_CFLAGS = $wc, a word not starting -W" "$W2" WARNING_CFLAGS 'a word not starting -W' -- \
    $ALL --language c "$W2/project.xcodeproj"
done
gen 'OTHER_CPLUSPLUSFLAGS = "-I$(SRCROOT)/include";'
spaced 'my proj'
# shellcheck disable=SC2086
refused "a project path's space in OTHER_CPLUSPLUSFLAGS, which no golden splits so" "$W2" \
  "OTHER_CPLUSPLUSFLAGS = -I$W2/include (target:Release): SRCROOT, which it refers to, puts a space in it ($W2), and no golden pins how Xcode splits OTHER_CPLUSPLUSFLAGS then" \
  -- $ALL --language c++ "$W2/project.xcodeproj"
# settings-quotes-paths' Multi: another setting's spaces, put in GCC_PREPROCESSOR_DEFINITIONS and OTHER_CFLAGS by a
# reference that is a whole word, split there. Within a word, through an operator, beside a quote, holding a quote
# or a kept reference's space, or in another setting, no golden pins it: refused.
gen 'MULTI = "M1 M2=two";\nGCC_PREPROCESSOR_DEFINITIONS = "$(MULTI) M3";\nOTHER_CFLAGS = "-DMF0 $(MULTIFLAGS)";\nMULTIFLAGS = "-DMF1 -DMF2=two";'
# shellcheck disable=SC2086
run "$W" $ALL --language c "$W/project.xcodeproj"
has "another setting's spaces, a whole word's, split in a definition and in OTHER_CFLAGS" '-DM1' '-DM2=two' '-DM3' \
  '-DMF0' '-DMF1' '-DMF2=two'
while IFS='|' read -r v why <&3; do
  gen "$v"
  # shellcheck disable=SC2086
  refused "a splice $v, which no golden pins" "$W" "$why" 'puts a space, tab, quote or backslash in it' -- \
    $ALL --language c "$W/project.xcodeproj"
done 3<<'EOF'
MULTI = "M1 M2";\nGCC_PREPROCESSOR_DEFINITIONS = "X$(MULTI)";|GCC_PREPROCESSOR_DEFINITIONS
MULTI = "M1 M2";\nGCC_PREPROCESSOR_DEFINITIONS = "$(MULTI)X";|GCC_PREPROCESSOR_DEFINITIONS
MULTI = "M1 M2";\nGCC_PREPROCESSOR_DEFINITIONS = "$(MULTI:lower)";|GCC_PREPROCESSOR_DEFINITIONS
MULTI = "M1 M2";\nGCC_PREPROCESSOR_DEFINITIONS = "$(MULTI) Q=\\"a\\"";|GCC_PREPROCESSOR_DEFINITIONS
MULTI = "M1 Q=\\"a\\"";\nGCC_PREPROCESSOR_DEFINITIONS = "$(MULTI)";|GCC_PREPROCESSOR_DEFINITIONS
INNER = "M1 M2";\nMULTI = "X$(INNER)";\nGCC_PREPROCESSOR_DEFINITIONS = "$(MULTI)";|GCC_PREPROCESSOR_DEFINITIONS
MULTI = "M1 M2";\nHEADER_SEARCH_PATHS = "$(MULTI)";|HEADER_SEARCH_PATHS
EOF
gen 'MULTI = "$(SRCROOT)/a M2";\nGCC_PREPROCESSOR_DEFINITIONS = "$(MULTI)";'
spaced 'my proj'
# shellcheck disable=SC2086
refused "a splice holding a project path's space, which no golden pins" "$W2" GCC_PREPROCESSOR_DEFINITIONS \
  'MULTI, which it refers to, puts a space, tab, quote or backslash in it' -- $ALL --language c "$W2/project.xcodeproj"
gen 'MY_DIR = "a b";\nGCC_PREPROCESSOR_DEFINITIONS = "D=$(MY_DIR)";'
# shellcheck disable=SC2086
refused "another setting's space, put in a definition by a reference" "$W" \
  'GCC_PREPROCESSOR_DEFINITIONS = D=a b (target:Release): MY_DIR, which it refers to, puts a space, tab, quote or backslash in it (a b)' \
  -- $ALL --language c "$W/project.xcodeproj"
gen 'MY_Q = "a\\"b";\nGCC_PREPROCESSOR_DEFINITIONS = "D=$(MY_Q)";'
# shellcheck disable=SC2086
refused "another setting's quote, put in a definition by a reference" "$W" \
  'MY_Q, which it refers to, puts a space, tab, quote or backslash in it (a"b)' -- $ALL --language c "$W/project.xcodeproj"
gen 'MY_DIR = "$(PROJECT_DIR)";\nGCC_PREPROCESSOR_DEFINITIONS = "D=$(MY_DIR)";'
spaced 'my proj'
# shellcheck disable=SC2086
refused "a project path's space through another setting" "$W2" GCC_PREPROCESSOR_DEFINITIONS \
  "MY_DIR, which it refers to, puts a space, tab, quote or backslash in it ($W2)" -- $ALL --language c \
  "$W2/project.xcodeproj"
gen 'GCC_PREPROCESSOR_DEFINITIONS = "D=$(PROJECT_DIR:lower)";'
spaced 'my proj'
# shellcheck disable=SC2086
refused "a project path's space through an operator" "$W2" GCC_PREPROCESSOR_DEFINITIONS \
  'PROJECT_DIR, which it refers to, puts a space, tab, quote or backslash in it' -- $ALL --language c \
  "$W2/project.xcodeproj"
gen 'PROJECT_DIR = "/x y";\nGCC_PREPROCESSOR_DEFINITIONS = "D=$(PROJECT_DIR)";'
# shellcheck disable=SC2086
refused "a space through PROJECT_DIR set by a level, not as Xcode derives it" "$W" GCC_PREPROCESSOR_DEFINITIONS \
  'PROJECT_DIR, which it refers to, puts a space, tab, quote or backslash in it (/x y)' -- $ALL --language c \
  "$W/project.xcodeproj"
# Kept only when the referent's whole chain is Xcode's own derivation: a level setting PROJECT_DIR or
# CONFIGURATION_BUILD_DIR, under SRCROOT and BUILT_PRODUCTS_DIR, makes its space a splice, refused.
gen 'PROJECT_DIR = "/x y";\nHEADER_SEARCH_PATHS = "$(SRCROOT)/inc";'
# shellcheck disable=SC2086
refused "a space through SRCROOT from PROJECT_DIR set by a level" "$W" HEADER_SEARCH_PATHS \
  'SRCROOT, which it refers to, puts a space, tab, quote or backslash in it (/x y)' -- $ALL --language c \
  "$W/project.xcodeproj"
gen 'PROJECT_DIR = "/x -DEVIL=1 y";\nGCC_PREPROCESSOR_DEFINITIONS = "D=$(SRCROOT)";'
# shellcheck disable=SC2086
refused "a definition through SRCROOT smuggling -DEVIL=1 from PROJECT_DIR set by a level" "$W" \
  GCC_PREPROCESSOR_DEFINITIONS 'SRCROOT, which it refers to, puts a space, tab, quote or backslash in it (/x -DEVIL=1 y)' \
  -- $ALL --language c "$W/project.xcodeproj"
gen 'CONFIGURATION_BUILD_DIR = "/cb x";'
# shellcheck disable=SC2086
refused "a space through BUILT_PRODUCTS_DIR from CONFIGURATION_BUILD_DIR set by a level" "$W" \
  'BUILT_PRODUCTS_DIR, which it refers to, puts a space, tab, quote or backslash in it (/cb x)' -- $ALL --language c \
  "$W/project.xcodeproj"
gen 'PROJECT_DIR = "\\"x y";\nGCC_PREPROCESSOR_DEFINITIONS = "D=\\\\$(SRCROOT)";'
# shellcheck disable=SC2086
refused "a backslash before a quote a level's PROJECT_DIR brings in through SRCROOT" "$W" GCC_PREPROCESSOR_DEFINITIONS \
  'SRCROOT, which it refers to, puts a space, tab, quote or backslash in it' -- $ALL --language c \
  "$W/project.xcodeproj"
setv OTHER_CFLAGS '"a\"b"'
# shellcheck disable=SC2086
refused "a whole-word double quote holding a backslash in OTHER_CFLAGS" "$W" OTHER_CFLAGS 'a backslash within quotes' -- \
  $ALL --language c "$W/project.xcodeproj"
# A project path's quote, backslash or $ within a definition: no golden pins one, so it is refused.
gen 'GCC_PREPROCESSOR_DEFINITIONS = "D=$(PROJECT_DIR)";'
for dn in 'q"d' "q'd" 'q\d' 'd$x'; do
  spaced "$dn"
  case $dn in (*'$'*) why='a $ left after expanding' ;; (*) why='a quote or backslash a reference put in it' ;; esac
  # shellcheck disable=SC2086
  refused "a project path holding $dn, in a definition" "$W2" GCC_PREPROCESSOR_DEFINITIONS "$why" -- $ALL --language c \
    "$W2/project.xcodeproj"
done
# Quotes in GCC_PREPROCESSOR_DEFINITIONS as settings-quotes' golden shows them, opening within a word (NAME="Foo",
# E"C"D, S='q r'); any other shape no golden pins is refused, and so are quotes within a word in settings no golden
# shows them in.
setv GCC_PREPROCESSOR_DEFINITIONS "NAME=\"Foo\" A=\"x y\" E\"C\"D S='q r' X'T'U"
# shellcheck disable=SC2086
run "$W" $ALL --language c "$W/project.xcodeproj"
has "quotes opening within a definition's word, as settings-quotes' golden" '-DNAME=Foo' '-DA=x y' '-DECD' '-DS=q r' \
  '-DXTU'
while IFS='|' read -r v why <&3; do
  setv GCC_PREPROCESSOR_DEFINITIONS "$v"
  # shellcheck disable=SC2086
  refused "a definition $v, which no golden pins" "$W" GCC_PREPROCESSOR_DEFINITIONS "$why" -- $ALL --language c \
    "$W/project.xcodeproj"
done 3<<'EOF'
"A"B|a double quote closing within a word
'q r'|a single quote opening a word
'A'B|a single quote opening a word
A="x"'y'|a second quoted part within a word
A="x"B"y"|a second quoted part within a word
A=""|an empty quoted part
A=''|an empty quoted part
""|an empty quoted word
A="x\"y"|a backslash within quotes
A="x'y"|a single quote within double quotes
A='x"y'|a double quote within single quotes
A=\"x"y z"|a quote opening in a word holding a backslash
A="y z"\"|a backslash in a word holding a quoted part
A="x y|an unterminated double quote
A='x y|an unterminated single quote
A=x\y|a backslash before other than a double quote
EOF
gen 'GCC_PREPROCESSOR_DEFINITIONS = "A=x\\ty";'
# shellcheck disable=SC2086
refused "a definition with a tab" "$W" GCC_PREPROCESSOR_DEFINITIONS 'a tab or line break' -- $ALL --language c \
  "$W/project.xcodeproj"
gen 'GCC_PREPROCESSOR_DEFINITIONS = "A=$x";'
# shellcheck disable=SC2086
refused "a definition with a \$ not before a bracket" "$W" GCC_PREPROCESSOR_DEFINITIONS 'a $ not before ( or {' -- \
  $ALL --language c "$W/project.xcodeproj"
# settings-quotes-cflags: either quote within OTHER_CFLAGS' words; settings-quotes-paths: a double quote within a
# search path's.
setv OTHER_CFLAGS "-DQ=x\"y -Dz\"w -DR=x'y -Dv'u -DNAME=\"Foo\""
# shellcheck disable=SC2086
run "$W" $ALL --language c "$W/project.xcodeproj"
has "quotes opening within OTHER_CFLAGS' words, as settings-quotes-cflags' goldens" '-DQ=xy -Dzw' '-DR=xy -Dvu' \
  '-DNAME=Foo'
gen 'HEADER_SEARCH_PATHS = "q\\"a b\\"c";\nUSER_HEADER_SEARCH_PATHS = "u\\"a b\\"c";\nFRAMEWORK_SEARCH_PATHS = "f\\"a b\\"c";'
# shellcheck disable=SC2086
run "$W" $ALL --language c "$W/project.xcodeproj"
has "a double quote opening within a search path's word, as settings-quotes-paths' golden" '-Iqa bc' '-Iua bc' \
  '-Ffa bc'
for sp in HEADER_SEARCH_PATHS USER_HEADER_SEARCH_PATHS FRAMEWORK_SEARCH_PATHS; do
  setv $sp "inc'x y'"
  # shellcheck disable=SC2086
  refused "a single quote opening within a word of $sp, which no golden shows" "$W" $sp \
    'a single quote opening within a word' -- $ALL --language c "$W/project.xcodeproj"
done
setv OTHER_CPLUSPLUSFLAGS '-DNAME="Foo"'
# shellcheck disable=SC2086
refused "a double quote opening within a word of OTHER_CPLUSPLUSFLAGS, which no golden shows" "$W" \
  OTHER_CPLUSPLUSFLAGS 'a double quote opening within a word' -- $ALL --language c++ "$W/project.xcodeproj"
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
# shellcheck disable=SC2086
refused "an arch ARCHS lacks" "$W" CURRENT_ARCH x86_64 ARCHS arm64 -- $ALL --language c "$W/project.xcodeproj"
# ONLY_ACTIVE_ARCH = YES (settings-debug's Debug): with one arch, the compile Xcode ran for it with ONLY_ACTIVE_ARCH =
# NO, as Debug's golden, built with the capture's ARCHS=x86_64 on an arm64 host, is settings-archs' X86 (ARCHS =
# x86_64, ONLY_ACTIVE_ARCH = NO) but for the configuration's and target's names. With more, the same: the compile
# for the arch asked, as settings-debug-archs' Both, x86_64 arm64, built with the fallback, compiled x86_64.
sed 's|/Debug/Lib\.build/Lib-|/Release/X86.build/X86-|; s|/Debug/Lib\.build/|/Release/X86.build/|; s|@BUILD@/Debug|@BUILD@/Release|; s|/Lib\.c$|/X86.c|' \
  "$FX/settings-debug/golden.flags.Lib.c.txt" | cmp -s - "$FX/settings-archs/golden.flags.X86.c.txt" &&
  pass "settings-debug's Debug compiles as settings-archs' X86 but for the names" ||
  flunk "settings-debug's Debug golden is not settings-archs' X86's but for the names"
lay_plain settings-debug
project_set "$W" 'MACOSX_DEPLOYMENT_TARGET = 10.9;' || exit 1
_dbg="--configuration Debug --build-dir $B --sdk-path $S --developer-dir $D --target Lib --language c $W/project.xcodeproj"
# shellcheck disable=SC2086
run "$W" --arch x86_64 $_dbg
[ "$rc" = 0 ] && [ ! -s "$T/err" ] && grep -qxF 'x86_64-apple-macos10.9' "$T/out" &&
  pass "ONLY_ACTIVE_ARCH = YES with two archs: x86_64's compile, as settings-debug-archs' Both" ||
  flunk "ONLY_ACTIVE_ARCH = YES with two archs: exit $rc, $(cut -c1-200 "$T/err")"
lay_plain settings-debug
project_set "$W" 'CURRENT_ARCH = "$(TARGET_NAME:frob)";' || exit 1
# shellcheck disable=SC2086
run "$W" $_dbg
# shellcheck disable=SC2086
census_first "CURRENT_ARCH refused" "$W" $_dbg
[ "$(wc -l <"$T/cerr" | tr -d ' ')" = 1 ] && ! grep -q '(none)' "$T/cerr" &&
  pass "CURRENT_ARCH refused: one line, the settings', none calling it no arch" ||
  flunk "CURRENT_ARCH refused: $(cat "$T/cerr")"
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
# Product types: Xcode's defaults for each, as its goldens show them (settings-product-types' App, Tool and Fw,
# settings-more-products' Bundle and Dylib, settings-unit-test's Tests), give the goldens' arguments in the goldens'
# languages, and in C and Objective-C, whose rows name no product type, for the rest (a bundle's C and a dynamic
# library's Objective-C, which no golden compiles, inferred); in C++ and Objective-C++, a type no golden shows there is
# refused.
as_type() {  # LINES TYPE: gen LINES, its Lib a com.apple.product-type.TYPE
  gen "$1"
  sed "s/com\.apple\.product-type\.library\.static/com.apple.product-type.$2/" "$W/project.xcodeproj/project.pbxproj" >"$T/pbx" &&
    cp "$T/pbx" "$W/project.xcodeproj/project.pbxproj"
}
# The evidence. GCC_SYMBOLS_PRIVATE_EXTERN: Xcode's YES in two types, an application and a tool, each
# -fvisibility=hidden in every language, and no other golden prints it or compiles so. GCC_INLINES_ARE_PRIVATE_EXTERN:
# Xcode's YES in five types in Objective-C and in Dylib's C, none passing -fvisibility-inlines-hidden, and in an
# application's, a tool's and a framework's C++ and Objective-C++, each passing it. CLANG_ENABLE_MODULES = NO in two types,
# settings-compile's Off (a static library, all four languages) and Fw, and no compile of theirs names a module.
_ev=1
: >"$T/vis"; : >"$T/inl"
for g in "$FX"/*/golden.settings.*.txt; do
  f=${g%/golden.settings.*}; f=${f##*/}; tc=${g##*/golden.settings.}; t=${tc%.*.txt}
  pending "$f" && continue
  for c in "$FX/$f"/golden.flags."$t".*.txt; do
    [ -f "$c" ] || continue
    grep -qxF "$f/${c##*/}" "$FX/PENDING-FLAGS" && continue
    if grep -qx 'GCC_SYMBOLS_PRIVATE_EXTERN = YES' "$g"; then
      grep -qx -e -fvisibility=hidden "$c" || _ev=0
      sed -n 's/^PRODUCT_TYPE = //p' "$g" >>"$T/vis"
    else ! grep -qx -e -fvisibility=hidden "$c" || _ev=0; fi
    if grep -qx 'GCC_INLINES_ARE_PRIVATE_EXTERN = YES' "$g"; then
      case $c in
        (*c++.txt) grep -qx -e -fvisibility-inlines-hidden "$c" || _ev=0 ;;
        (*) ! grep -q -e -fvisibility-inlines "$c" || _ev=0 ;;
      esac
      echo "$(sed -n 's/^PRODUCT_TYPE = //p' "$g") ${c##*.flags.$t.}" >>"$T/inl"
    else ! grep -q -e -fvisibility-inlines "$c" || _ev=0; fi
  done
done
[ "$_ev" = 1 ] && [ "$(sort -u "$T/vis" | tr '\n' ' ')" = 'com.apple.product-type.application com.apple.product-type.tool ' ] &&
  grep -qx 'com.apple.product-type.library.dynamic c.txt' "$T/inl" &&
  [ "$(grep -c 'objective-c.txt$' "$T/inl")" -ge 5 ] &&
  [ "$(grep 'c++' "$T/inl" | cut -d' ' -f1 | sort -u | tr '\n' ' ')" = 'com.apple.product-type.application com.apple.product-type.framework com.apple.product-type.tool ' ] &&
  pass "-fvisibility=hidden is GCC_SYMBOLS_PRIVATE_EXTERN's YES, in an application and a tool; Xcode's GCC_INLINES_ARE_PRIVATE_EXTERN gives nothing in C and Objective-C, and -fvisibility-inlines-hidden in theirs and a framework's C++" ||
  flunk "the visibility evidence ($_ev): $(sort -u "$T/vis" | tr '\n' ' '); $(sort -u "$T/inl" | tr '\n' ' ')"
_ev=1
grep -qx 'CLANG_ENABLE_MODULES = NO' "$FX/settings-compile/golden.settings.Off.Release.txt" &&
  grep -qx 'CLANG_ENABLE_MODULES = NO' "$FX/settings-product-types/golden.settings.Fw.Release.txt" &&
  grep -qx 'DEFINES_MODULE = YES' "$FX/settings-product-types/golden.settings.Fw.Release.txt" || _ev=0
for c in "$FX"/settings-compile/golden.flags.Off.*.txt "$FX/settings-product-types/golden.flags.Fw.objective-c.txt"; do
  ! grep -qi module "$c" || _ev=0
done
grep -qx -e -fmodules "$FX/settings-compile/golden.flags.On.c.txt" || _ev=0
[ "$_ev" = 1 ] && pass "CLANG_ENABLE_MODULES = NO names no module in settings-compile's Off (four languages) or Fw; On's YES gives -fmodules" ||
  flunk "the modules evidence does not hold"
# CLANG_ENABLE_MODULES = YES (settings-compile's On, a static library): the five arguments On has straight after
# -target, the same in all four languages, and -fmodules after the standard's -std= (and -stdlib=, -fobjc-weak), before
# gnu++11's -fno-cxx-modules. settings-standards' Gnu99 (C, C++) and settings-empty (all four), set so, compile as
# their goldens with those added. Refused: another product type, as no golden shows modules in one; a level's
# CLANG_MODULES_BUILD_SESSION_FILE, as only Xcode's own is pinned; another value.
sed -n '/^x86_64-apple-macos/,/^-Wno-trigraphs$/p' "$FX/settings-compile/golden.flags.On.c.txt" | sed '1d;$d' >"$T/modargs"
_ev=1
[ "$(wc -l <"$T/modargs" | tr -d ' ')" = 5 ] && [ "$(grep -c module "$T/modargs")" = 5 ] || _ev=0
for l in c objective-c c++ objective-c++; do
  sed -n '/^x86_64-apple-macos/,/^-Wno-trigraphs$/p' "$FX/settings-compile/golden.flags.On.$l.txt" | sed '1d;$d' |
    cmp -s - "$T/modargs" || _ev=0
  case $l in (c|objective-c) _after=-fpascal-strings ;; (*) _after=-fno-cxx-modules ;; esac
  [ "$(awk '/^-std=/ { s = 1; next } s && ($0 == "-stdlib=libc++" || $0 == "-fobjc-weak") { next }
      s { print; getline; print; exit }' "$FX/settings-compile/golden.flags.On.$l.txt" | tr '\n' ' ')" = "-fmodules $_after " ] ||
    _ev=0
  [ "$(grep -c module "$FX/settings-compile/golden.flags.On.$l.txt")" = "$(case $l in (c|objective-c) echo 6 ;; (*) echo 7 ;; esac)" ] ||
    _ev=0
done
[ "$_ev" = 1 ] &&
  pass "settings-compile On's module arguments: five after -target in each language, -fmodules after the standard's, before -fno-cxx-modules" ||
  flunk "settings-compile On's module arguments are not as the modules rule reads them: $(tr '\n' ' ' <"$T/modargs")"
with_modules() {  # [CXX] < golden-less-lists: On's module arguments added where On has them; with CXX, the standard left
  # unset, -fno-cxx-modules after -fmodules, as settings-warnings-beside's Modules shows it
  awk -v args="$(tr '\n' ' ' <"$T/modargs")" -v cxx="${1:-}" '
    { print }
    /^x86_64-apple-macos/ { n = split(args, a, " "); for (i = 1; i <= n; i++) print a[i]; m++ }
    /^-std=/ { print "-fmodules"; if (cxx) print "-fno-cxx-modules"; m++ }
    END { exit m != 2 }'
}
lay settings-standards
project_set "$W" 'CLANG_ENABLE_MODULES = YES;' || exit 1
for l in c; do
  expect "$FX/settings-standards/golden.flags.Gnu99.$l.txt" settings-standards Gnu99 "$l" | with_modules >"$T/want" ||
    flunk "settings-standards' Gnu99 $l: no place for the module arguments"
  run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Gnu99 --language "$l" "$W/project.xcodeproj"
  [ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" &&
    pass "settings-standards' Gnu99 with CLANG_ENABLE_MODULES = YES compiles $l as its golden with On's module arguments" ||
    flunk "settings-standards' Gnu99 with modules, in $l: exit $rc, $(diff "$T/want" "$T/out" | head -6 | tr '\n' ' ') $(cut -c1-200 "$T/err")"
done
lay settings-empty
project_set "$W" 'CLANG_ENABLE_MODULES = YES;' || exit 1
for l in c objective-c c++ objective-c++; do
  case $l in (*c++) cx=1 ;; (*) cx= ;; esac
  expect "$FX/settings-empty/golden.flags.Lib.$l.txt" settings-empty Lib "$l" | with_std "$(default_std "$l")" |
    with_modules $cx >"$T/want" || flunk "settings-empty's $l: no place for the module arguments"
  run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language "$l" "$W/project.xcodeproj"
  [ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" &&
    pass "settings-empty with CLANG_ENABLE_MODULES = YES compiles $l as its golden with On's module arguments" ||
    flunk "settings-empty with modules, in $l: exit $rc, $(diff "$T/want" "$T/out" | head -6 | tr '\n' ' ') $(cut -c1-200 "$T/err")"
done
for _ty in bundle; do
  as_type 'OTHER_CFLAGS = "";\nCLANG_ENABLE_MODULES = YES;' $_ty
  # shellcheck disable=SC2086
  refused "CLANG_ENABLE_MODULES = YES in a $_ty" "$W" 'CLANG_ENABLE_MODULES = YES (target:Release)' \
    "objective-c for a com.apple.product-type.$_ty, only for a com.apple.product-type.library.static, a com.apple.product-type.application, a com.apple.product-type.tool" -- $ALL \
    --language objective-c "$W/project.xcodeproj"
done
# A framework's is refused past its header maps' refusal (HEADERMAP_USES_VFS, modules YES and DEFINES_MODULE NO).
as_type 'OTHER_CFLAGS = "";\nCLANG_ENABLE_MODULES = YES;' framework
# shellcheck disable=SC2086
run "$W" --all-refusals $ALL --language objective-c "$W/project.xcodeproj"
grep -q 'CLANG_ENABLE_MODULES = YES (target:Release): no golden pins its clang arguments in objective-c for a com.apple.product-type.framework, only for a com.apple.product-type.library.static, a com.apple.product-type.application, a com.apple.product-type.tool' "$T/err" &&
  pass "CLANG_ENABLE_MODULES = YES in a framework: refused past its header maps" ||
  flunk "CLANG_ENABLE_MODULES = YES in a framework: exit $rc, $(cut -c1-300 "$T/err")"
gen 'OTHER_CFLAGS = "";\nCLANG_ENABLE_MODULES = YES;\nCLANG_MODULES_BUILD_SESSION_FILE = /tmp/session;'
# shellcheck disable=SC2086
refused "a level's CLANG_MODULES_BUILD_SESSION_FILE beside CLANG_ENABLE_MODULES = YES" "$W" \
  'CLANG_MODULES_BUILD_SESSION_FILE = /tmp/session (target:Release) with CLANG_ENABLE_MODULES = YES' -- $ALL \
  --language c "$W/project.xcodeproj"
gen 'OTHER_CFLAGS = "";\nCLANG_ENABLE_MODULES = yes;'
# shellcheck disable=SC2086
refused "CLANG_ENABLE_MODULES = yes" "$W" 'CLANG_ENABLE_MODULES = yes (target:Release): no golden pins its clang arguments in c' -- \
  $ALL --language c "$W/project.xcodeproj"
# The compile group, as settings-compile's On and Off, both static libraries, show it in each language (their goldens
# compared above): GCC_NO_COMMON_BLOCKS YES -fno-common; ENABLE_NS_ASSERTIONS NO -DNS_BLOCK_ASSERTIONS=1 and
# ENABLE_STRICT_OBJC_MSGSEND YES -DOBJC_OLD_DISPATCH_PROTOTYPES=0 (NO, as unset, =1) and GCC_ENABLE_OBJC_EXCEPTIONS
# NO -fno-objc-exceptions, in Objective-C and Objective-C++ alone; CLANG_CXX_LIBRARY libc++ -stdlib=libc++ in C++
# and Objective-C++ alone; CLANG_ENABLE_OBJC_WEAK YES -fobjc-weak with ARC unset; CLANG_ENABLE_CODE_COVERAGE nothing.
# Each value for another product type, which no golden shows, is refused naming it; another value is refused.
_ev=1
for l in c objective-c c++ objective-c++; do
  case $l in (objective-c|objective-c++) o=1 ;; (*) o=0 ;; esac
  case $l in (c++|objective-c++) x=1 ;; (*) x=0 ;; esac
  on=$FX/settings-compile/golden.flags.On.$l.txt off=$FX/settings-compile/golden.flags.Off.$l.txt
  [ "$(grep -c -x -e -fno-common "$on")" = 1 ] && ! grep -q -x -e -fno-common "$off" || _ev=0
  [ "$(grep -c -x -e -DNS_BLOCK_ASSERTIONS=1 "$on")" = "$o" ] && ! grep -q NS_BLOCK "$off" || _ev=0
  [ "$(grep -c -x -e -DOBJC_OLD_DISPATCH_PROTOTYPES=0 "$on")" = "$o" ] || _ev=0
  [ "$(grep -c -x -e -DOBJC_OLD_DISPATCH_PROTOTYPES=1 "$off")" = "$o" ] || _ev=0
  [ "$(grep -c -x -e -fno-objc-exceptions "$off")" = "$o" ] && ! grep -q objc-exceptions "$on" || _ev=0
  [ "$(grep -c -x -e -stdlib=libc++ "$on")" = "$x" ] && ! grep -q stdlib "$off" || _ev=0
  [ "$(grep -c -x -e -fobjc-weak "$on")" = "$o" ] && ! grep -q objc-weak "$off" || _ev=0
  ! grep -q -i -e coverage -e profile "$on" "$off" || _ev=0
done
for s in On Off; do
  g=$FX/settings-compile/golden.settings.$s.Release.txt
  grep -qx 'PRODUCT_TYPE = com.apple.product-type.library.static' "$g" && ! grep -q '^CLANG_ENABLE_OBJC_ARC = ' "$g" ||
    _ev=0
done
[ "$_ev" = 1 ] &&
  pass "settings-compile's On and Off, static libraries without ARC: each compile setting's arguments in the languages flags gives them" ||
  flunk "settings-compile's goldens do not show the compile group as flags gives it"
for nv in GCC_NO_COMMON_BLOCKS=YES GCC_NO_COMMON_BLOCKS=NO ENABLE_NS_ASSERTIONS=NO ENABLE_NS_ASSERTIONS=YES \
  ENABLE_STRICT_OBJC_MSGSEND=YES ENABLE_STRICT_OBJC_MSGSEND=NO GCC_ENABLE_OBJC_EXCEPTIONS=NO GCC_ENABLE_OBJC_EXCEPTIONS=YES \
  CLANG_CXX_LIBRARY=libc++ CLANG_ENABLE_OBJC_WEAK=YES CLANG_ENABLE_OBJC_WEAK=NO CLANG_ENABLE_CODE_COVERAGE=YES \
  CLANG_ENABLE_CODE_COVERAGE=NO; do
  _why="${nv%=*} = ${nv#*=} (target:Release): no golden pins its clang arguments in"
  # The On values (settings-compile's On, AppOn, ToolOn, FwOn) and the Off values (Off, AppOff, ToolOff, FwOff).
  _ty="for a com.apple.product-type.bundle, only for a com.apple.product-type.library.static, a com.apple.product-type.application, a com.apple.product-type.tool, a com.apple.product-type.framework"
  as_type "OTHER_CFLAGS = \"\";\\n${nv%=*} = ${nv#*=};" bundle
  # shellcheck disable=SC2086
  run "$W" --all-refusals $ALL --language objective-c "$W/project.xcodeproj"
  grep -qF "$_why objective-c $_ty" "$T/err" && [ "$rc" = 1 ] && [ ! -s "$T/out" ] &&
    pass "${nv%=*} = ${nv#*=} for a bundle, in objective-c: refused, naming the types" ||
    flunk "${nv%=*} = ${nv#*=} for a bundle, in objective-c: exit $rc, $(cut -c1-300 "$T/err")"
  [ "${nv%=*}" = CLANG_ENABLE_OBJC_WEAK ] && continue
  # shellcheck disable=SC2086
  run "$W" --all-refusals $ALL --language c++ "$W/project.xcodeproj"
  grep -qF "$_why c++ $_ty" "$T/err" && pass "${nv%=*} = ${nv#*=} for a bundle, in c++: refused, naming the types" ||
    flunk "${nv%=*} = ${nv#*=} for a bundle, in c++: exit $rc, $(cut -c1-300 "$T/err")"
done
for nv in GCC_NO_COMMON_BLOCKS=maybe ENABLE_NS_ASSERTIONS=maybe ENABLE_STRICT_OBJC_MSGSEND=maybe \
  GCC_ENABLE_OBJC_EXCEPTIONS=maybe CLANG_CXX_LIBRARY=libstdc++ CLANG_ENABLE_OBJC_WEAK=maybe CLANG_ENABLE_CODE_COVERAGE=maybe; do
  for l in objective-c c++; do
    [ "$nv:$l" = CLANG_ENABLE_OBJC_WEAK=maybe:c++ ] && continue
    gen "OTHER_CFLAGS = \"\";\\n${nv%=*} = ${nv#*=};"
    # shellcheck disable=SC2086
    refused "${nv%=*} = ${nv#*=}, in $l" "$W" "${nv%=*} = ${nv#*=} (target:Release): no golden pins its clang arguments in $l" \
      -- $ALL --language "$l" "$W/project.xcodeproj"
  done
done
# A framework's On values, as settings-compile-framework-on's FwOn shows them: its goldens are ToolOn's but for the
# module name, the VFS overlay and the header map it reads (which modules YES brings, refused for a framework) and a
# tool's -fvisibility=hidden. With modules NO, as ColorPicker, they compile there.
_ev=1
for l in c objective-c c++ objective-c++; do
  grep -v -e '^-fmodule-name=' -e '^-ivfsoverlay$' -e 'VFS/all-product-headers\.yaml$' -e 'all-non-framework-target-headers\.hmap$' \
    "$FX/settings-compile-framework-on/golden.flags.FwOn.$l.txt" | sed 's/FwOn/X/g' >"$T/fwon"
  grep -v -e '^-fvisibility=hidden$' -e 'all-target-headers\.hmap$' "$FX/settings-compile-tool/golden.flags.ToolOn.$l.txt" |
    sed 's/ToolOn/X/g' | cmp -s - "$T/fwon" || _ev=0
done
[ "$_ev" = 1 ] && pass "settings-compile-framework-on's FwOn compiles the On values as ToolOn, in each language" ||
  flunk "FwOn's goldens are not ToolOn's but for its modules and visibility"
as_type 'OTHER_CFLAGS = "";\nCLANG_ENABLE_MODULES = NO;\nGCC_NO_COMMON_BLOCKS = YES;\nENABLE_NS_ASSERTIONS = NO;\nENABLE_STRICT_OBJC_MSGSEND = YES;\nCLANG_CXX_LIBRARY = libc++;\nGCC_ENABLE_OBJC_EXCEPTIONS = YES;\nCLANG_ENABLE_CODE_COVERAGE = YES;' framework
# shellcheck disable=SC2086
run "$W" $ALL --language objective-c++ "$W/project.xcodeproj"
has "a framework's On values, modules NO, in Objective-C++, as FwOn" -fno-common -DNS_BLOCK_ASSERTIONS=1 \
  -DOBJC_OLD_DISPATCH_PROTOTYPES=0 -stdlib=libc++
# CLANG_ENABLE_OBJC_WEAK = YES with ARC unset, in a static library: -fobjc-weak after the standard's -std=, as On.
gen 'OTHER_CFLAGS = "";\nCLANG_ENABLE_OBJC_WEAK = YES;'
# shellcheck disable=SC2086
run "$W" $ALL --language objective-c "$W/project.xcodeproj"
[ "$rc" = 0 ] && [ "$(grep -A1 '^-std=' "$T/out" | tr '\n' ' ')" = "-std=gnu11 -fobjc-weak " ] &&
  pass "CLANG_ENABLE_OBJC_WEAK = YES, ARC unset: -fobjc-weak after -std=" ||
  flunk "CLANG_ENABLE_OBJC_WEAK = YES, ARC unset: exit $rc, $(grep -A1 '^-std=' "$T/out" | tr '\n' ' ') $(cut -c1-200 "$T/err")"
# GCC_PREPROCESSOR_DEFINITIONS after -fno-common and before -DNS_BLOCK_ASSERTIONS=1 (settings-compile-defines' OnDefs);
# beside their NO and YES, which give nothing, where the goldens put definitions.
gen 'GCC_NO_COMMON_BLOCKS = YES;\nGCC_PREPROCESSOR_DEFINITIONS = FOO;'
# shellcheck disable=SC2086
run "$W" $ALL --language c "$W/project.xcodeproj"
[ "$rc" = 0 ] && [ "$(grep -B1 '^-DFOO$' "$T/out" | tr '\n' ' ')" = "-fno-common -DFOO " ] &&
  pass "definitions after -fno-common" || flunk "definitions after -fno-common: exit $rc, $(cut -c1-200 "$T/err")"
gen 'ENABLE_NS_ASSERTIONS = NO;\nGCC_PREPROCESSOR_DEFINITIONS = FOO;'
# shellcheck disable=SC2086
run "$W" $ALL --language objective-c "$W/project.xcodeproj"
[ "$rc" = 0 ] && [ "$(grep -A1 '^-DFOO$' "$T/out" | tr '\n' ' ')" = "-DFOO -DNS_BLOCK_ASSERTIONS=1 " ] &&
  pass "definitions before -DNS_BLOCK_ASSERTIONS=1" ||
  flunk "definitions before -DNS_BLOCK_ASSERTIONS=1: exit $rc, $(grep -A1 '^-DFOO$' "$T/out" | tr '\n' ' ') $(cut -c1-200 "$T/err")"
gen 'GCC_NO_COMMON_BLOCKS = YES;\nGCC_PREPROCESSOR_DEFINITIONS = "$(inherited)";'
# shellcheck disable=SC2086
run "$W" $ALL --language c "$W/project.xcodeproj"
[ "$rc" = 0 ] && grep -qx -e -fno-common "$T/out" && pass "no definitions beside -fno-common: compiled" ||
  flunk "no definitions beside -fno-common: exit $rc, $(cut -c1-200 "$T/err")"
gen 'GCC_NO_COMMON_BLOCKS = NO;\nENABLE_NS_ASSERTIONS = YES;\nGCC_PREPROCESSOR_DEFINITIONS = FOO;'
# shellcheck disable=SC2086
run "$W" $ALL --language objective-c "$W/project.xcodeproj"
[ "$rc" = 0 ] && [ "$(grep -B1 -A1 '^-DFOO$' "$T/out" | tr '\n' ' ')" = "-Os -DFOO -DOBJC_OLD_DISPATCH_PROTOTYPES=1 " ] &&
  pass "definitions beside GCC_NO_COMMON_BLOCKS = NO and ENABLE_NS_ASSERTIONS = YES: after -Os, as settings-defines'" ||
  flunk "definitions beside their NO and YES: exit $rc, $(grep -B1 -A1 '^-DFOO$' "$T/out" | tr '\n' ' ') $(cut -c1-200 "$T/err")"
# GCC_VERSION: settings gives it DEFAULT_COMPILER alone, every golden's, in every product type, with no argument;
# set empty by a level, as iTerm2's targets, it compiles as unset.
gen 'OTHER_CFLAGS = "";'
# shellcheck disable=SC2086
run "$W" $ALL --language objective-c "$W/project.xcodeproj"
cp "$T/out" "$T/nover"
gen 'OTHER_CFLAGS = "";\nGCC_VERSION = "";'
# shellcheck disable=SC2086
run "$W" $ALL --language objective-c "$W/project.xcodeproj"
[ "$rc" = 0 ] && cmp -s "$T/out" "$T/nover" && pass "GCC_VERSION set empty compiles as unset" ||
  flunk "GCC_VERSION set empty: exit $rc, $(diff "$T/nover" "$T/out" | head -4 | tr '\n' ' ') $(cut -c1-200 "$T/err")"
# A level's DEFAULT_COMPILER, which GCC_VERSION follows: refused in each language, as no golden shows another.
gen 'DEFAULT_COMPILER = com.apple.compilers.llvmgcc42;'
for l in c objective-c c++ objective-c++; do
  # shellcheck disable=SC2086
  refused "a level's DEFAULT_COMPILER, in $l" "$W" \
    "GCC_VERSION = com.apple.compilers.llvmgcc42 (default:27): no golden pins its clang arguments in $l" -- $ALL \
    --language "$l" "$W/project.xcodeproj"
done
[ "$(cat "$FX"/*/golden.settings.*.txt | grep -c '^GCC_VERSION = ')" = "$(ls "$FX"/*/golden.settings.*.txt | wc -l | tr -d ' ')" ] &&
  [ "$(cat "$FX"/*/golden.settings.*.txt | sed -n 's/^GCC_VERSION = //p' | sort -u)" = com.apple.compilers.llvm.clang.1_0 ] &&
  pass "every settings golden prints GCC_VERSION = com.apple.compilers.llvm.clang.1_0" ||
  flunk "a settings golden prints another GCC_VERSION, or none"
as_type 'OTHER_CFLAGS = "";' application
# shellcheck disable=SC2086
run "$W" $ALL --language objective-c "$W/project.xcodeproj"
has "an application's Objective-C compile: -fvisibility=hidden" -fvisibility=hidden
as_type 'OTHER_CFLAGS = "";' tool
# shellcheck disable=SC2086
run "$W" $ALL --language objective-c "$W/project.xcodeproj"
has "a tool's Objective-C compile: -fvisibility=hidden" -fvisibility=hidden
for tl in bundle:objective-c library.dynamic:c library.dynamic:objective-c; do
  as_type 'OTHER_CFLAGS = "";' "${tl%:*}"
  # shellcheck disable=SC2086
  run "$W" $ALL --language "${tl#*:}" "$W/project.xcodeproj"
  [ "$rc" = 0 ] && ! grep -q -e -fvisibility "$T/out" && pass "a ${tl%:*}'s ${tl#*:} compile: no visibility argument" ||
    flunk "a ${tl%:*}'s ${tl#*:} compile: exit $rc, $(grep -e -fvisibility "$T/out") $(cut -c1-200 "$T/err")"
done
for tl in application:c application:c++ tool:objective-c++; do
  as_type 'OTHER_CFLAGS = "";' "${tl%:*}"
  # shellcheck disable=SC2086
  run "$W" $ALL --language "${tl#*:}" "$W/project.xcodeproj"
  case ${tl#*:} in (*c++) want='-fvisibility=hidden -fvisibility-inlines-hidden' ;; (*) want=-fvisibility=hidden ;; esac
  [ "$rc" = 0 ] && [ "$(grep -e -fvisibility "$T/out" | tr '\n' ' ')" = "$want " ] &&
    pass "a ${tl%:*}'s ${tl#*:} compile: Xcode's defaults give $want" ||
    flunk "a ${tl%:*}'s ${tl#*:} compile: exit $rc, $(grep -e -fvisibility "$T/out" | tr '\n' ' ') $(cut -c1-200 "$T/err")"
done
for nv in GCC_SYMBOLS_PRIVATE_EXTERN=YES GCC_INLINES_ARE_PRIVATE_EXTERN=YES GCC_DYNAMIC_NO_PIC=NO GCC_DYNAMIC_NO_PIC=YES; do
  gen "${nv%=*} = ${nv#*=};"
  # shellcheck disable=SC2086
  refused "a static library setting ${nv%=*} = ${nv#*=}, which only Xcode's default for another type pins" "$W" \
    "${nv%=*} = ${nv#*=} (target:Release): no golden pins its clang arguments in objective-c" -- $ALL \
    --language objective-c "$W/project.xcodeproj"
done
gen 'OTHER_CFLAGS = "";'
for l in c objective-c c++ objective-c++; do
  # shellcheck disable=SC2086
  run "$W" $ALL --language "$l" "$W/project.xcodeproj"
  cp "$T/out" "$T/nomod"
  gen 'CLANG_ENABLE_MODULES = NO;\nDEFINES_MODULE = NO;'
  # shellcheck disable=SC2086
  run "$W" $ALL --language "$l" "$W/project.xcodeproj"
  [ "$rc" = 0 ] && cmp -s "$T/out" "$T/nomod" &&
    pass "CLANG_ENABLE_MODULES = NO and DEFINES_MODULE = NO give nothing in $l" ||
    flunk "CLANG_ENABLE_MODULES = NO in $l: exit $rc, $(diff "$T/nomod" "$T/out" | head -4 | tr '\n' ' ') $(cut -c1-200 "$T/err")"
  gen 'OTHER_CFLAGS = "";'
done
gen 'CLANG_ENABLE_MODULES = NO;\nDEFINES_MODULE = YES;'
for l in c objective-c; do
  # shellcheck disable=SC2086
  refused "DEFINES_MODULE = YES for a static library with modules NO, in $l, which no golden shows" "$W" \
    "DEFINES_MODULE = YES (target:Release): no golden pins its clang arguments in $l" \
    'for a com.apple.product-type.library.static, only for a com.apple.product-type.framework' -- $ALL \
    --language $l "$W/project.xcodeproj"
done
as_type 'CLANG_ENABLE_MODULES = NO;\nDEFINES_MODULE = YES;' framework
# shellcheck disable=SC2086
refused "DEFINES_MODULE = YES for a framework, in C++, which no golden shows" "$W" \
  'DEFINES_MODULE = YES (target:Release): no golden pins its clang arguments in c++' -- $ALL --language c++ \
  "$W/project.xcodeproj"
as_type 'CLANG_ENABLE_MODULES = YES;\nDEFINES_MODULE = YES;' framework
# shellcheck disable=SC2086
run "$W" --all-refusals $ALL --language objective-c "$W/project.xcodeproj"
grep -q 'DEFINES_MODULE = YES (target:Release): no golden pins' "$T/err" &&
  grep -q 'CLANG_ENABLE_MODULES = YES (target:Release): no golden pins' "$T/err" &&
  pass "DEFINES_MODULE = YES for a framework with CLANG_ENABLE_MODULES = YES: both refused" ||
  flunk "DEFINES_MODULE = YES with modules YES: exit $rc, $(cut -c1-300 "$T/err")"
# A unit test's testing search paths: -iframework, in C and Objective-C, before OTHER_CFLAGS (settings-unit-test-more).
# Its product-type check guards a later capture: today the table gives no product type but a unit test a
# SYSTEM_FRAMEWORK_SEARCH_PATHS of its own, so no input reaches it.
tab=$HERE/../../src/xcode/defaults_27.h
[ "$(sed -n '/^static const XdEntry kTyped27_/h; /"SYSTEM_FRAMEWORK_SEARCH_PATHS"/{x;p;}' "$tab")" = \
  'static const XdEntry kTyped27_bundle_unit_test[] = {' ] &&
  ! sed -n '/^static const XdEntry kDefaults27\[\]/,/^};/p' "$tab" | grep -q '"SYSTEM_FRAMEWORK_SEARCH_PATHS", "[^"]' &&
  pass "only a unit test has Xcode's SYSTEM_FRAMEWORK_SEARCH_PATHS" ||
  flunk "SYSTEM_FRAMEWORK_SEARCH_PATHS in the table: another product type has one; pin sysfpaths' product-type check"
as_type 'OTHER_CFLAGS = "";' bundle.unit-test
# shellcheck disable=SC2086
run "$W" $ALL --language objective-c "$W/project.xcodeproj"
has "a unit test's Objective-C compile: Xcode's testing framework path, -iframework" -iframework \
  "@DEVELOPER@/Platforms/MacOSX.platform/Developer/Library/Frameworks"
# shellcheck disable=SC2086
run "$W" $ALL --language c "$W/project.xcodeproj"
has "a unit test's C compile: Xcode's testing framework path, -iframework" -iframework \
  "@DEVELOPER@/Platforms/MacOSX.platform/Developer/Library/Frameworks"
# shellcheck disable=SC2086
run "$W" --all-refusals $ALL --language c++ "$W/project.xcodeproj"
[ "$rc" = 1 ] && [ ! -s "$T/raw" ] &&
  grep -q 'SYSTEM_FRAMEWORK_SEARCH_PATHS =   .*no golden shows where its arguments go but for a unit test.*, in c or objective-c$' "$T/err" &&
  pass "a unit test's C++ compile, where no golden shows the testing search paths: refused" ||
  flunk "a unit test's C++ compile: exit $rc, $(cut -c1-300 "$T/err")"
refused "a unit test's Objective-C compile without --developer-dir, which its testing search paths refer to" "$W" \
  SYSTEM_FRAMEWORK_SEARCH_PATHS --developer-dir -- --build-dir "$B" --sdk-path "$S" --target Lib --language objective-c \
  "$W/project.xcodeproj"
as_type 'OTHER_CFLAGS = "-DX";' bundle.unit-test
for l in c objective-c; do
  # shellcheck disable=SC2086
  run "$W" $ALL --language $l "$W/project.xcodeproj"
  [ "$rc" = 0 ] && grep -A2 -x -e -iframework "$T/out" | tr '\n' ' ' |
    grep -qxF -e '-iframework @DEVELOPER@/Platforms/MacOSX.platform/Developer/Library/Frameworks -DX ' &&
    pass "a unit test's testing search paths before OTHER_CFLAGS in $l, as settings-unit-test-more's" ||
    flunk "a unit test's testing search paths beside OTHER_CFLAGS in $l: exit $rc, $(cut -c1-200 "$T/err")"
done
as_type 'OTHER_CFLAGS = "";\nGCC_PREFIX_HEADER = pch.h;' bundle.unit-test
: >"$W/pch.h"
# shellcheck disable=SC2086
refused "a unit test's testing search paths beside a prefix header" "$W" 'beside a prefix header' -- $ALL \
  --language objective-c "$W/project.xcodeproj"
for nv in ENABLE_TESTING_SEARCH_PATHS=NO ENABLE_TESTING_SEARCH_PATHS=YES TEST_FRAMEWORK_SEARCH_PATHS=/x; do
  as_type "OTHER_CFLAGS = \"\";\\n${nv%=*} = ${nv#*=};" bundle.unit-test
  # shellcheck disable=SC2086
  refused "a unit test whose level sets ${nv%=*}" "$W" "${nv%=*} (target:Release) for a com.apple.product-type.bundle.unit-test" \
    'testing search paths without it' -- $ALL --language objective-c "$W/project.xcodeproj"
done
as_type 'OTHER_CFLAGS = "";\nSYSTEM_FRAMEWORK_SEARCH_PATHS = "$(inherited) /x";' bundle.unit-test
# shellcheck disable=SC2086
refused "a unit test whose level adds to its testing search paths" "$W" \
  'SYSTEM_FRAMEWORK_SEARCH_PATHS =   ' '/Platforms/MacOSX.platform/Developer/Library/Frameworks /x (target:Release)' -- \
  $ALL --language objective-c "$W/project.xcodeproj"
as_type 'OTHER_CFLAGS = "";\nSYSTEM_FRAMEWORK_SEARCH_PATHS = "$(CONTENTS_FOLDER_PATH)";' application
# shellcheck disable=SC2086
refused "SYSTEM_FRAMEWORK_SEARCH_PATHS referring to a name the table refuses for an application" "$W" \
  SYSTEM_FRAMEWORK_SEARCH_PATHS CONTENTS_FOLDER_PATH -- $ALL --language objective-c "$W/project.xcodeproj"
gen 'SYSTEM_FRAMEWORK_SEARCH_PATHS = /x;'
# shellcheck disable=SC2086
refused "a static library's SYSTEM_FRAMEWORK_SEARCH_PATHS" "$W" 'SYSTEM_FRAMEWORK_SEARCH_PATHS = /x (target:Release)' -- \
  $ALL --language objective-c "$W/project.xcodeproj"
gen 'OTHER_CFLAGS = "";'
# shellcheck disable=SC2086
refused "an arch no golden compiled" "$W" arm64 x86_64 -- $ALL --arch arm64 --language c "$W/project.xcodeproj"
refused "no --build-dir, which the header maps' directory needs" "$W" TARGET_TEMP_DIR --build-dir -- --sdk-path "$S" --target Lib --language c \
  "$W/project.xcodeproj"
refused "no --sdk-path" "$W" SDKROOT --sdk-path -- --build-dir "$B" --target Lib --language c "$W/project.xcodeproj"

# Deployment targets. settings-deployment-12's Lib, built at 12.0, compiles as settings-header-missing's Lib at 27.2
# but for -target's token. Xcode 27.2 builds no deployment target below 12.0, and the capture built none but these
# two, so for another whose settings a golden shows (settings-deployment-range's, settings-deployment's 10.9) -target
# is inferred: the same substitution of LLVM_TARGET_TRIPLE_OS_VERSION, which each of those goldens prints as macosV.
dep12=$FX/settings-deployment-12/golden.flags.Lib.c.txt
[ "$(diff "$dep12" "$FX/settings-header-missing/golden.flags.Lib.c.txt" | grep -c '^[<>]')" = 2 ] &&
  [ "$(sed -n 4,5p "$dep12" | tr '\n' ' ')" = '-target x86_64-apple-macos12.0 ' ] &&
  [ "$(sed -n 5p "$FX/settings-header-missing/golden.flags.Lib.c.txt")" = x86_64-apple-macos27.2 ] &&
  pass "settings-deployment-12's compile at 12.0 is settings-header-missing's at 27.2 but for -target's token" ||
  flunk "settings-deployment-12's compile differs from settings-header-missing's in more than -target's token"
dep_set() {  # LINES: settings-deployment-12 laid out, its MACOSX_DEPLOYMENT_TARGET = 12.0 replaced by LINES
  lay settings-deployment-12 &&
    sed "s/MACOSX_DEPLOYMENT_TARGET = 12\.0;/$1/" "$FX/settings-deployment-12/project.xcodeproj/project.pbxproj" >"$T/pbx" &&
    ! cmp -s "$T/pbx" "$FX/settings-deployment-12/project.xcodeproj/project.pbxproj" &&
    cp "$T/pbx" "$W/project.xcodeproj/project.pbxproj" || exit 1
  project_set "$W" 'ARCHS = x86_64;' || exit 1
}
ndep=0
for g in "$FX"/settings-deployment-range/golden.settings.*.Release.txt "$FX/settings-deployment/golden.settings.Lib.Release.txt"; do
  v=$(sed -n 's/^MACOSX_DEPLOYMENT_TARGET = //p' "$g")
  grep -qxF "LLVM_TARGET_TRIPLE_OS_VERSION = macos$v" "$g" ||
    { flunk "$g: LLVM_TARGET_TRIPLE_OS_VERSION is not macos$v"; continue; }
  dep_set "MACOSX_DEPLOYMENT_TARGET = $v;"
  expect "$dep12" settings-deployment-12 Lib c | sed "s/^x86_64-apple-macos12\.0\$/x86_64-apple-macos$v/" |
    with_std "$(default_std c)" >"$T/want" || exit 1
  grep -qxF "x86_64-apple-macos$v" "$T/want" || { flunk "$v: no -target token to substitute"; continue; }
  run "$W" --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
  [ "$rc" = 0 ] && cmp -s "$T/out" "$T/want" && ndep=$((ndep + 1)) ||
    flunk "deployment target $v: exit $rc, $(diff "$T/want" "$T/out" | head -6 | tr '\n' ' ') $(cut -c1-300 "$T/err")"
done
[ "$ndep" = 11 ] && pass "$ndep deployment targets a settings golden shows compile as 12.0 does, -target x86_64-apple-macosV" ||
  flunk "$ndep of 11 deployment targets compile as 12.0 does"
# Another deployment target no golden shows is refused, between pinned ones, one Xcode 27.2 suggests, another
# spelling of a pinned one and a pinned one with more after it; so is one whose settings a level sets, which leaves only -target to refuse it.
for v in 10.6 12.4 27.1 10.07 12.0.1; do
  dep_set "MACOSX_DEPLOYMENT_TARGET = $v;"
  refused "deployment target $v" "$W" "MACOSX_DEPLOYMENT_TARGET is $v (target:Release); no golden pins" -- \
    --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"
done
dep_set 'MACOSX_DEPLOYMENT_TARGET = 10.6; ARCHS_STANDARD = x86_64; LLVM_TARGET_TRIPLE_OS_VERSION = macos10.6; LLVM_TARGET_TRIPLE_OS_VERSION_NO = macos10.6;'
refused "deployment target 10.6 with its settings a level's" "$W" "MACOSX_DEPLOYMENT_TARGET = 10.6 (target:Release)" -target -- \
  --build-dir "$B" --sdk-path "$S" --developer-dir "$D" --target Lib --language c "$W/project.xcodeproj"

# The census: past a header map hmap refuses, flags goes on to the arguments; a refusal the settings' list holds is
# not listed again, at its root or through it.
# With --all-refusals, -target's settings refused are listed once, by the settings' list, -target adding none.
dep_set 'MACOSX_DEPLOYMENT_TARGET = 10.6;'
census "deployment target 10.6: the three settings following it, once each" 3 c
! grep -q '(unset)' "$T/cerr" && pass "deployment target 10.6: no line calls a refused setting unset" ||
  flunk "deployment target 10.6: $(grep '(unset)' "$T/cerr")"
dep_set 'MACOSX_DEPLOYMENT_TARGET = 12.0; LLVM_TARGET_TRIPLE_VENDOR = "$(TARGET_NAME:frob)";'
census "LLVM_TARGET_TRIPLE_VENDOR refused: listed once" 1 c
cline "LLVM_TARGET_TRIPLE_VENDOR refused: the settings' line" 1 'LLVM_TARGET_TRIPLE_VENDOR (target:Release): $(TARGET_NAME:frob)'
gen 'ALWAYS_USE_SEPARATE_HEADERMAPS = YES;\nGCC_ENABLE_PASCAL_STRINGS = NO;'
census "a header-map setting and an argument no golden places" 2 c
cline "the header maps' first, worded as without the option" 1 \
  'drydock-xcode: target Lib, c: flags needs the header maps hmap cannot write: ALWAYS_USE_SEPARATE_HEADERMAPS = YES (target:Release)'
cline "then the arguments'" 2 'drydock-xcode: target Lib, c: GCC_ENABLE_PASCAL_STRINGS = NO (target:Release)'
gen 'ALWAYS_USE_SEPARATE_HEADERMAPS = YES;\nUSE_HEADER_SYMLINKS = YES;\nGCC_OPTIMIZATION_LEVEL = 7;\nGCC_ENABLE_PASCAL_STRINGS = NO;'
census "two header-map settings, and two arguments" 4 objective-c
cline "each header-map setting" 2 'objective-c: flags needs the header maps hmap cannot write: USE_HEADER_SYMLINKS = YES'
cline "each argument, in the compile line's order" 3 'objective-c: GCC_ENABLE_PASCAL_STRINGS = NO (target:Release)'
cline "the next past it" 4 'objective-c: GCC_OPTIMIZATION_LEVEL = 7 (target:Release)'
# Past a name flags does not know, and past a setting no golden shows set: each listed, in order.
gen 'GCC_ENABLE_OBJC_GC = supported;\nPER_ARCH_CFLAGS_x86_64 = "-DX";\nCLANG_ENABLE_BOUNDS_SAFETY = YES;\nCLANG_DEBUG_MODULES = YES;'
census "two names flags does not know, and two settings no golden shows set" 4 c
cline "the first unknown name" 1 'target Lib, c: GCC_ENABLE_OBJC_GC = supported (target:Release): Xcode 27.2 does not know it'
cline "the second, past the first" 2 'target Lib, c: PER_ARCH_CFLAGS_x86_64 = -DX (target:Release): Xcode 27.2 does not know it'
cline "the first setting no golden shows set, past them" 3 'target Lib, c: CLANG_DEBUG_MODULES = YES (target:Release): no golden shows'
cline "the second, past the first" 4 'target Lib, c: CLANG_ENABLE_BOUNDS_SAFETY = YES (target:Release): no golden shows'
gen 'GCC_OPTIMIZATION_LEVEL = "$(TARGET_NAME:frob)";\nGCC_ENABLE_PASCAL_STRINGS = NO;'
census "a setting the settings refuse, which flags translates" 2 c
cline "it is the settings' line, naming no language" 1 'drydock-xcode: target Lib: GCC_OPTIMIZATION_LEVEL (target:Release)'
grep -q 'which flags translates' "$T/cerr" && flunk "the refused setting is listed again by flags: $(cat "$T/cerr")" ||
  pass "flags does not list it again"
gen 'BADOP = "$(TARGET_NAME:frob)";\nGCC_OPTIMIZATION_LEVEL = "$(BADOP)";'
census "a setting flags translates, refused through another" 1 c
case $(cat "$T/cerr") in
  (*'drydock does not know the operator frob (also refused through it: GCC_OPTIMIZATION_LEVEL, IS_UNOPTIMIZED_BUILD)')
    pass "it is named on its root's line only, with IS_UNOPTIMIZED_BUILD, which refers to it" ;;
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
  'relative to PROJECT_DIR, the directory Xcode compiles in' 'In \fBGCC_PREPROCESSOR_DEFINITIONS\fR and \fBOTHER_CFLAGS\fR, a quoted part' \
  'as Xcode compiled \fBsettings-spaced\fR and \fBsettings-spaced-flags\fR under a directory with a space' 'a consumer takes each line as one argument' \
  'drydock infers the whole compile line there'; do
  case $(cat "$T/man") in
    (*"$want"*) pass "the man page says $want" ;;
    (*) flunk "the man page does not say $want" ;;
  esac
done

echo "flags_test: $fails failed"
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: flags_test.sh'
