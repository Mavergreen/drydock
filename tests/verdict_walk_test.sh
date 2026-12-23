#!/bin/sh
# platform: host-agnostic -- runs drydock-verdict --walk on committed fixtures and on trees built here from them
#   usage: verdict_walk_test.sh   (DRYDOCK_VERDICT names the drydock-verdict to run; CTest sets it)
#          Each input's output is compared byte for byte with tests/fixtures/walk/NAME.expected, named
#          relatively and absolutely, from inside and outside its directory. With DRYDOCK_VERDICT_GMALLOC=1
#          drydock-verdict runs under macOS guard malloc, and the test SKIPs (77) without it.
set -u
: "${DRYDOCK_VERDICT:?names the built drydock-verdict (CTest sets it)}"
V=$DRYDOCK_VERDICT
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
FIX=$ROOT/tests/fixtures/walk
T=$(mktemp -d "${TMPDIR:-/tmp}/verdict-walk.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
pass() { echo "PASS: $1"; }
fail() { echo "FAIL: $1"; echo "$1" >> "$T/failed"; }
if [ "${DRYDOCK_VERDICT_GMALLOC:-}" = 1 ]; then
  GMALLOC=/usr/lib/libgmalloc.dylib
  [ -f "$GMALLOC" ] || { echo "SKIP: no $GMALLOC"; exit 77; }
  # GuardMalloc's banner on stderr is set aside, and its presence recorded: the positive control that it loaded.
  cat > "$T/verdict" <<EOF || exit 1
#!/bin/sh
DYLD_INSERT_LIBRARIES=$GMALLOC MALLOC_STRICT_SIZE=1 "$V" "\$@" 2> "$T/gm.err"
rc=\$?
grep -v '^GuardMalloc\[' "$T/gm.err" >&2
grep -q '^GuardMalloc\[' "$T/gm.err" && : > "$T/gm.seen"
exit \$rc
EOF
  chmod +x "$T/verdict" || exit 1
  V=$T/verdict
fi

# The inputs: committed fixtures copied as they are, and trees built from them.
mkdir "$T/in"
for f in outer.jar prefixed.zip hostile.zip hostile.asar member-problems.zip deep.zip; do cp "$FIX/$f" "$T/in/$f"; done
mkdir -p "$T/in/tree/Contents/MacOS" "$T/in/tree/Contents/Frameworks"
cp "$FIX/fat.macho" "$T/in/tree/Contents/MacOS/app"
cp "$FIX/lib.a" "$T/in/tree/Contents/Frameworks/libx.a"
ln -s app "$T/in/tree/Contents/MacOS/alias"
printf 'plain text\n' > "$T/in/tree/Contents/Info.txt"
: > "$T/in/tree/Contents/empty"
mkdir -p "$T/in/electron/electron-asar-4.3.4.asar.unpacked"
cp "$FIX/electron-asar-4.3.4.asar" "$T/in/electron/"
printf '\177ELF' > "$T/in/electron/electron-asar-4.3.4.asar.unpacked/native.node"
mkdir "$T/in/names"
for n in 'tab	in' 'new
line' 'back\slash' 'bang!x' 'cr'"$(printf '\r')"'x'; do printf '%s\n' "$n" > "$T/in/names/$n"; done

walks() {  # NAME RC INPUT: every way of naming INPUT prints NAME.expected and exits RC
  name=$1 want=$2 in=$3
  [ -f "$FIX/$name.expected" ] || { fail "$name: no $FIX/$name.expected"; return; }
  for how in absolute-from-root relative-from-parent dot-relative trailing-slash; do
    case $how in
      absolute-from-root) (cd / && "$V" --walk "$T/in/$in") > "$T/out" 2> "$T/err" ;;
      relative-from-parent) (cd "$T/in" && "$V" --walk "$in") > "$T/out" 2> "$T/err" ;;
      dot-relative) (cd "$T/in" && "$V" --walk "./$in") > "$T/out" 2> "$T/err" ;;
      trailing-slash) [ -d "$T/in/$in" ] || continue; (cd "$T" && "$V" --walk "in/$in/") > "$T/out" 2> "$T/err" ;;
    esac
    rc=$?
    if [ "$rc" -eq "$want" ] && [ ! -s "$T/err" ] && cmp -s "$FIX/$name.expected" "$T/out"; then
      pass "$name ($how): exit $rc, $(($(wc -l < "$T/out") - 1)) rows as expected"
    else
      fail "$name ($how): exit $rc (wanted $want), stderr '$(cat "$T/err")', $(diff "$FIX/$name.expected" "$T/out" | head -5 | tr '\n' ' ')"
    fi
  done
}
walks tree 0 tree
walks outer.jar 0 outer.jar
walks prefixed.zip 0 prefixed.zip
walks deep.zip 1 deep.zip
walks hostile.zip 1 hostile.zip
walks hostile.asar 1 hostile.asar
walks member-problems.zip 1 member-problems.zip
walks electron 1 electron
walks names 0 names

# The input named as "." is its directory's name, as from its parent.
(cd "$T/in/tree" && "$V" --walk .) > "$T/out" 2>&1
rc=$?
[ "$rc" -eq 0 ] && cmp -s "$FIX/tree.expected" "$T/out" && pass "tree as '.': exit 0, tree.expected" \
  || fail "tree as '.': exit $rc, $(head -3 "$T/out" | tr '\n' ' ')"

# Every row of an output is the header's five columns, and exit 1 exactly when a row has a problem.
for e in "$FIX"/*.expected; do
  bad=$(awk -F'\t' 'NR == 1 && $0 != "address\tkind\tsize\tsha256\tproblem" { print "header: " $0 }
                    NF != 5 { print NR ": " NF " fields" }
                    NR > 1 && $4 != "-" && $4 !~ /^[0-9a-f]+$/ { print NR ": sha256 " $4 }
                    NR > 1 && $4 != "-" && length($4) != 64 { print NR ": sha256 length " length($4) }' "$e")
  [ -z "$bad" ] && pass "${e##*/}: five columns, a 64-digit sha256 or -" || fail "${e##*/}: $bad"
done

# The limits: the defaults spelled out change nothing, and each one given is the one applied.
DEFAULTS=8,1000000,4294967296,68719476736,1000
(cd "$T/in" && "$V" --walk --limits "$DEFAULTS" deep.zip) > "$T/out" 2>&1
rc=$?
[ "$rc" -eq 1 ] && cmp -s "$FIX/deep.zip.expected" "$T/out" && pass "--limits $DEFAULTS is the default" || fail "--limits $DEFAULTS: exit $rc, $(diff "$FIX/deep.zip.expected" "$T/out" | head -3 | tr '\n' ' ')"
limit() {  # NAME RC LIMITS INPUT ROW: --limits LIMITS INPUT exits RC and prints ROW (an awk test of $0)
  name=$1 want=$2 lim=$3 in=$4 row=$5
  (cd "$T/in" && "$V" --walk --limits "$lim" "$in") > "$T/out" 2> "$T/err"; rc=$?
  if [ "$rc" -eq "$want" ] && [ ! -s "$T/err" ] && [ -n "$(awk -F'\t' "$row" "$T/out")" ]; then
    pass "$name: exit $rc, $(awk -F'\t' "$row" "$T/out" | head -1)"
  else
    fail "$name: exit $rc (wanted $want), stderr '$(cat "$T/err")', no row for $row"
  fi
}
limit depth_9_opens_d9 0 9,1000000,4294967296,68719476736,1000 deep.zip '$1 ~ /d9.zip!leaf.txt$/ && $5 == "-"'
limit depth_0_opens_only_the_input 1 0,1000000,4294967296,68719476736,1000 outer.jar '$1 == "outer.jar!inner.jar" && $5 == "nested too deep"'
limit members_3 1 8,3,4294967296,68719476736,1000 tree '$5 == "too many members in the input"'
limit member_bytes 1 8,1000000,8000,68719476736,1000 tree '$1 == "tree/Contents/MacOS/app" && $5 == "larger than the member size limit"'
limit total_bytes 1 8,1000000,4294967296,30000,1000 tree '$5 == "past the input'"'"'s total size limit"'
limit ratio 1 8,1000000,4294967296,68719476736,1 prefixed.zip '$1 == "prefixed.zip!two.txt" && $5 == "compression ratio over the limit"'

exits() {  # NAME RC ERR-PATTERN ARG...: drydock-verdict ARG... exits RC, prints nothing on stdout, stderr's first line matching
  name=$1 want=$2 pat=$3; shift 3
  (cd "$T/in" && "$V" "$@") > "$T/out" 2> "$T/err"; rc=$?
  first=$(sed -n 1p "$T/err")
  case "$rc:$first" in
    "$want:"$pat) [ -s "$T/out" ] && fail "$name: exit $rc but stdout '$(head -1 "$T/out")'" || pass "$name: exit $rc, '$first'" ;;
    *) fail "$name: wanted exit $want and '$pat', got exit $rc, '$first'" ;;
  esac
}
USAGE='usage: drydock-verdict --walk *'
exits no_arguments 2 "$USAGE"
exits no_mode 2 "$USAGE" outer.jar
exits no_input 2 "$USAGE" --walk
exits two_inputs 2 "$USAGE" --walk outer.jar deep.zip
exits unknown_option 2 "$USAGE" --walk --frob outer.jar
exits limits_without_value 2 "$USAGE" --walk outer.jar --limits
for bad in '' 8 8,1000000,4294967296,68719476736 8,1000000,4294967296,68719476736,1000,1 8,,4294967296,68719476736,1000 \
           x,1000000,4294967296,68719476736,1000 -1,1000000,4294967296,68719476736,1000 +8,1000000,4294967296,68719476736,1000 \
           '8 ,1000000,4294967296,68719476736,1000' 8,1000000,4294967296,68719476736,1000, \
           4294967296,1000000,4294967296,68719476736,1000 8,1000000,4294967296,68719476736,4294967296 \
           8,18446744073709551616,4294967296,68719476736,1000; do
  exits "malformed_limits '$bad'" 2 'drydock-verdict: malformed --limits: *' --walk --limits "$bad" outer.jar
done
exits missing_input 4 'drydock-verdict: nonesuch: cannot be read' --walk nonesuch
exits missing_input_absolute 4 "drydock-verdict: $T/in/nonesuch: cannot be read" --walk "$T/in/nonesuch"
exits missing_parent 4 'drydock-verdict: no/such: cannot be read' --walk no/such
(cd "$T/in" && "$V" --walk outer.jar >&- 2> "$T/err"); rc=$?
[ "$rc" -eq 4 ] && grep -qx 'drydock-verdict: cannot write the output' "$T/err" \
  && pass "closed stdout: exit 4, '$(cat "$T/err")'" || fail "closed stdout: exit $rc, '$(cat "$T/err")'"
# -- ends the options, so an input may start with -.
cp "$FIX/outer.jar" "$T/in/-o.jar"
(cd "$T/in" && "$V" --walk -- -o.jar) > "$T/out" 2> "$T/err"; rc=$?
[ "$rc" -eq 0 ] && sed -n 2p "$T/out" | grep -q '^-o\.jar	zip	' && pass "-- then -o.jar: walked" || fail "-- then -o.jar: exit $rc, $(cat "$T/err")"

if [ "${DRYDOCK_VERDICT_GMALLOC:-}" = 1 ]; then
  [ -f "$T/gm.seen" ] && pass "guard malloc was loaded" || fail "guard malloc never loaded: DYLD_INSERT_LIBRARIES did not take"
fi
if [ -s "$T/failed" ]; then
  echo "verdict_walk_test: $(($(wc -l < "$T/failed"))) failed"
  exit 1
fi
passed=1
echo 'PASS: verdict_walk_test.sh'
