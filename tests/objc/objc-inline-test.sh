#!/bin/sh
# platform: host-agnostic -- builds the inline fixture with clang22 (ThinLTO, lld) and its dsymutil, then analyzes it;
#           the analyzer reads the .dSYM alone.
# spec: src/objc/main.c --dsym -- analyze and resolve take a link-time .dSYM, bound to every 64-bit artifact slice by
#       LC_UUID, and give each send its inline chain; a .dSYM of another build, missing a slice, unreadable, or
#       disagreeing with the artifact's own symbols is exit 4. Without inlined rows, the report differs only by its
#       hash. resolve --dsym records each inlined copy of a row's function as an inlined_path entry, its outer symbol
#       joining the row's symbols; analyze refuses an inlined_path the .dSYM does not confirm. A guard, R2 or R3 row
#       reaches a send in an inlined copy of its function, nested copies included, and nothing else its outer function
#       holds; each copy is checked as an out-of-line function is, and one that disagrees is inline-match-disagrees.
#       A row's functions, out of line and inlined, are copies of one instance, else resolve-ambiguous (resolve) or
#       malformed-build-evidence (analyze); a copy of another version of a pinned crate is not the row's, and a row
#       reaches a copy only as analyze confirmed it.
set -eu
# Assertions below compare sorted labels byte for byte, independent of the host's locale.
export LC_ALL=C
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
FX="$HERE/fixtures/inline"
REF="$ROOT/reference/objc"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-inline-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/err" ] || tail -5 "$T/err" >&2; exit 1; }

# spec: build NAME SRCDIR [CFLAG]...: $T/NAME/root/bin/app linked by lld from SRCDIR's app.c and other.c under ThinLTO
#       and -dead_strip, and $T/NAME/app.dSYM; LDX adds link flags
build() {
  bn=$1 bs=$2; shift 2
  mkdir -p "$T/$bn/root/bin" "$T/$bn/lto"
  # platform: env -i keeps CPATH and SDKROOT from steering the fixture away from the pinned SDK.
  env -i PATH=/usr/bin:/bin "$CC" -g -O2 -flto=thin "$@" -c "$bs/app.c" -o "$T/$bn/app.o" &&
  env -i PATH=/usr/bin:/bin "$CC" -g -O2 -flto=thin "$@" -c "$bs/other.c" -o "$T/$bn/other.o" &&
  env -i PATH=/usr/bin:/bin "$CC" -O2 -flto=thin "$T/$bn/app.o" "$T/$bn/other.o" -lobjc ${LDX:-} -Wl,-dead_strip \
    -o "$T/$bn/root/bin/app" -Wl,-object_path_lto,"$T/$bn/lto" &&
  "$DSYMUTIL" "$T/$bn/root/bin/app" -o "$T/$bn/app.dSYM" 2>"$T/err"
}
uuid() { "$DWARFDUMP" --uuid "$1" | awk -v a="($2)" '$3 == a { print $2 }'; }
sha() { shasum -a 256 "$1" | cut -c1-64; }
n=0
# spec: analyze ROOT ARTIFACT [--dsym X]...: rc, $T/report and $T/err
analyze() {
  r=$1 art=$2; shift 2
  n=$((n + 1))
  rc=0; "$DRYDOCK_OBJC" analyze --artifact "$art" --root "$r" --references "$REF" --report "$T/report.$n" --mode strict \
    "$@" 2>"$T/err" || rc=$?
  ln -sf "$T/report.$n" "$T/report"
}
codes() { sed -n 's/.*"code": "\([^"]*\)".*/\1/p' "$T/report" | sort -u | tr '\n' ' '; }
# spec: refused WHAT DETAIL-FRAGMENT: the last analysis exited 4 with dsym-mismatch alone, a detail holding the fragment
refused() {
  [ "$rc" = 4 ] || fail "$1: exit $rc, want 4"
  [ "$(codes)" = "dsym-mismatch " ] || fail "$1: errors '$(codes)', want 'dsym-mismatch '"
  grep '"code": "dsym-mismatch"' "$T/report" | grep -F -- "$2" >/dev/null || fail "$1: no dsym-mismatch detail with '$2'"
}
undsym() { sed 's/, "dsym": {"sha256": "[0-9a-f]*"}//' "$1"; }

build a "$FX" || fail 'building the fixture'
A=$T/a/root/bin/app
DW=$T/a/app.dSYM/Contents/Resources/DWARF/app
UA=$(uuid "$A" x86_64)
[ -n "$UA" ] && [ "$UA" = "$(uuid "$DW" x86_64)" ] || fail "the fixture and its .dSYM do not share an LC_UUID"

# Positive control: the fixture measures on its own.
analyze "$T/a/root" "$A"
bare_rc=$rc
[ "$bare_rc" = 0 ] || [ "$bare_rc" = 1 ] || fail "the fixture without --dsym: exit $bare_rc"
cp "$T/report" "$T/bare"
grep -F '"dsym"' "$T/bare" >/dev/null && fail 'a report without --dsym names a .dSYM'

# The matching .dSYM, as its bundle and as its DWARF file: the same exit, the report gains the file's hash alone.
for x in "$T/a/app.dSYM" "$DW"; do
  analyze "$T/a/root" "$A" --dsym "$x"
  [ "$rc" = "$bare_rc" ] || fail "--dsym $x: exit $rc, want $bare_rc; errors '$(codes)'"
  grep -F "\"dsym\": {\"sha256\": \"$(sha "$DW")\"}" "$T/report" >/dev/null || fail "--dsym $x: the report lacks the .dSYM's sha256"
  undsym "$T/report" | cmp - "$T/bare" >/dev/null || fail "--dsym $x: the report differs beyond the .dSYM hash"
done

# --dsym at most once.
rc=0; "$DRYDOCK_OBJC" analyze --artifact "$A" --root "$T/a/root" --references "$REF" --report "$T/twice" \
  --dsym "$DW" --dsym "$DW" 2>"$T/err" || rc=$?
[ "$rc" = 2 ] || fail "--dsym twice: exit $rc, want 2"

# The same sources with one constant changed: the same function names, another LC_UUID.
mkdir -p "$T/src-b"
sed 's/argc > 99/argc > 98/' "$FX/app.c" >"$T/src-b/app.c"
cmp "$FX/app.c" "$T/src-b/app.c" >/dev/null && fail 'the constant was not changed'
cp "$FX/other.c" "$T/src-b/other.c"
build b "$T/src-b" || fail 'building the changed fixture'
UB=$(uuid "$T/b/app.dSYM" x86_64)
[ -n "$UB" ] && [ "$UB" != "$UA" ] || fail "the changed build has the same LC_UUID"
analyze "$T/a/root" "$A" --dsym "$T/b/app.dSYM"
refused 'another build' "x86_64"
grep '"code": "dsym-mismatch"' "$T/report" | grep -F "$UA" | grep -F "$UB" >/dev/null || fail "another build: the detail does not name $UA and $UB"

# A fat artifact (x86_64 and arm64) whose .dSYM holds x86_64 alone: the arm64 slice is not bound.
# platform: the arm64 slice is built by $CC_ARM64 where clang22 targets arm64; elsewhere (10.9's clang22 has no
#           AArch64 backend) it is the x86_64 build under arm64's cputype, as objc-inline-map-test.sh's is.
if [ -x "${DRYDOCK_MAKEFAT:-}" ]; then cp "$DRYDOCK_MAKEFAT" "$T/makefat"
else "$HOST_CC" -O2 -o "$T/makefat" "$ROOT/tests/makefat.c" || fail 'building makefat'; fi
CC_SAVE=$CC
if CC=$CC_ARM64 build arm "$FX" 2>/dev/null; then
  arm_art=$T/arm/root/bin/app arm_dw=$T/arm/app.dSYM/Contents/Resources/DWARF/app
else
  arm_art=$A arm_dw=$DW
fi
CC=$CC_SAVE
mkdir -p "$T/fat/root/bin" "$T/fat/app.dSYM/Contents/Resources/DWARF"
"$T/makefat" "$T/fat/root/bin/app" "$A" 0x1000007 3 12 "$arm_art" 0x100000c 0 14 >/dev/null || fail 'makefat: the artifact'
"$T/makefat" "$T/fat/app.dSYM/Contents/Resources/DWARF/app" "$DW" 0x1000007 3 12 "$arm_dw" 0x100000c 0 14 >/dev/null ||
  fail 'makefat: the .dSYM'
analyze "$T/fat/root" "$T/fat/root/bin/app"
fat_rc=$rc
[ "$fat_rc" = 0 ] || [ "$fat_rc" = 1 ] || fail "the fat fixture without --dsym: exit $fat_rc"
analyze "$T/fat/root" "$T/fat/root/bin/app" --dsym "$T/fat/app.dSYM"
[ "$rc" = "$fat_rc" ] || fail "the fat fixture with its fat .dSYM: exit $rc, want $fat_rc; errors '$(codes)'"
analyze "$T/fat/root" "$T/fat/root/bin/app" --dsym "$T/a/app.dSYM"
refused 'a .dSYM without arm64' 'arm64'

# A .dSYM with the artifact's LC_UUID whose functions are named otherwise disagrees with the artifact's symbols.
mkdir -p "$T/src-c"
sed 's/7fixture5outer/7fixture5outar/' "$FX/app.c" >"$T/src-c/app.c"
cmp "$FX/app.c" "$T/src-c/app.c" >/dev/null && fail 'outer was not renamed'
cp "$FX/other.c" "$T/src-c/other.c"
build c "$T/src-c" || fail 'building the renamed fixture'
UC=$(uuid "$T/c/app.dSYM" x86_64)
[ -n "$UC" ] || fail 'the renamed build has no LC_UUID'
DC=$T/c/app.dSYM/Contents/Resources/DWARF/app
OLD=$(echo "$UC" | tr -d '-') NEW=$(echo "$UA" | tr -d '-') perl -0777 -pi -e \
  '$o = pack("H*", $ENV{OLD}); $n = pack("H*", $ENV{NEW}); s/\Q$o\E/$n/ == 1 or die "LC_UUID not found once\n"' "$DC" ||
  fail 'rewriting the renamed .dSYM to the fixture LC_UUID'
[ "$(uuid "$DC" x86_64)" = "$UA" ] || fail 'the renamed .dSYM does not carry the fixture LC_UUID'
analyze "$T/a/root" "$A" --dsym "$T/c/app.dSYM"
refused 'a .dSYM naming other functions' '__RNvCs1In_7fixture5outar'

# An unreadable path, and files that are not a .dSYM, are refused.
for x in "$T/absent.dSYM" "$FX/app.c" "$A"; do
  analyze "$T/a/root" "$A" --dsym "$x"
  [ "$rc" = 4 ] || fail "--dsym $x: exit $rc, want 4"
  [ -n "$(codes)" ] || fail "--dsym $x: no error recorded"
done

# resolve takes --dsym too, bound the same way.
cat >"$T/reviewed.json" <<'EOF'
{"schema": 2, "kind": "objc-build-evidence", "crates": [{"name": "fixture", "version": "1.0.0"}],
 "guards": [], "type_evidence": [], "position_evidence": [{"id": "p-alone", "path": "fixture::alone"}]}
EOF
rc=0; "$DRYDOCK_OBJC" resolve --artifact "$A" --reviewed "$T/reviewed.json" --output "$T/resolved" 2>"$T/err" || rc=$?
[ "$rc" = 0 ] || fail "resolve without --dsym: exit $rc"
rc=0; "$DRYDOCK_OBJC" resolve --artifact "$A" --reviewed "$T/reviewed.json" --output "$T/resolved.d" --dsym "$T/a/app.dSYM" \
  2>"$T/err" || rc=$?
[ "$rc" = 0 ] || fail "resolve with the matching --dsym: exit $rc"
cmp "$T/resolved" "$T/resolved.d" >/dev/null || fail 'resolve with the matching --dsym writes otherwise'
rc=0; "$DRYDOCK_OBJC" resolve --artifact "$A" --reviewed "$T/reviewed.json" --output "$T/resolved.b" --dsym "$T/b/app.dSYM" \
  2>"$T/err" || rc=$?
[ "$rc" = 4 ] || fail "resolve with another build's --dsym: exit $rc, want 4"
grep -F "dsym-mismatch" "$T/err" | grep -F "$UB" >/dev/null || fail "resolve with another build's --dsym: no dsym-mismatch naming $UB"
[ ! -e "$T/resolved.b" ] || fail 'resolve wrote output despite the mismatch'

# spec: resolve --dsym: a function with no symbol of its own resolves to the outer functions of its inlined copies,
#       each copy's chain recorded once; one also out of line keeps its own symbol beside them; one never inlined is
#       unchanged.
cat >"$T/rows.json" <<'EOF'
{"schema": 2, "kind": "objc-build-evidence", "crates": [{"name": "fixture", "version": "1.0.0"}],
 "guards": [], "type_evidence": [],
 "position_evidence": [{"id": "p-leaf", "path": "fixture::leaf"}, {"id": "p-mid", "path": "fixture::mid"},
                       {"id": "p-alone", "path": "fixture::alone"}, {"id": "p-both", "path": "fixture::both"}]}
EOF
rc=0; "$DRYDOCK_OBJC" resolve --artifact "$A" --reviewed "$T/rows.json" --output "$T/rows.bare" 2>"$T/err" || rc=$?
[ "$rc" = 4 ] || fail "resolve without --dsym: exit $rc, want 4"
[ "$(grep -c 'stale-build-evidence: p-' "$T/err")" = 2 ] || fail 'resolve without --dsym: not two stale rows'
grep -F 'stale-build-evidence: p-leaf: no function of' "$T/err" | grep -F 'has path fixture::leaf' >/dev/null ||
  fail 'resolve without --dsym: fixture::leaf is not stale'
grep -F 'stale-build-evidence: p-mid: no function of' "$T/err" >/dev/null || fail 'resolve without --dsym: fixture::mid is not stale'
rc=0; "$DRYDOCK_OBJC" resolve --artifact "$A" --reviewed "$T/rows.json" --output "$T/rows.d" --dsym "$T/a/app.dSYM" \
  2>"$T/err" || rc=$?
[ "$rc" = 0 ] || fail "resolve --dsym of inlined rows: exit $rc"
OUTER=__RNvCs1In_7fixture5outer REMOTE=__RNvCs1In_7fixture6remote HOST=__RNvCs1In_7fixture4host
# spec: entry SYMBOL PATH...: one inlined_path entry as resolve prints it, its chain PATH...
entry() {
  s=$1; shift
  printf '        {\n          "chain": [\n'
  for p in "$@"; do [ "$p" = "$1" ] || printf ',\n'; printf '            "%s"' "$p"; done
  printf '\n          ],\n          "symbol": "%s"\n        }' "$s"
}
cat >"$T/rows.want" <<EOF
{
  "crates": [
    {
      "disambiguator": "1In",
      "name": "fixture",
      "version": "1.0.0"
    }
  ],
  "guards": [],
  "kind": "objc-build-evidence",
  "position_evidence": [
    {
      "id": "p-leaf",
      "inlined_path": [
$(entry $OUTER fixture::outer fixture::leaf),
$(entry $OUTER fixture::outer fixture::mid fixture::leaf),
$(entry $REMOTE fixture::remote fixture::leaf)
      ],
      "path": "fixture::leaf",
      "symbols": [
        "$OUTER",
        "$REMOTE"
      ]
    },
    {
      "id": "p-mid",
      "inlined_path": [
$(entry $OUTER fixture::outer fixture::mid)
      ],
      "path": "fixture::mid",
      "symbol": "$OUTER"
    },
    {
      "id": "p-alone",
      "path": "fixture::alone",
      "symbol": "__RNvCs1In_7fixture5alone"
    },
    {
      "id": "p-both",
      "inlined_path": [
$(entry $HOST fixture::host fixture::both)
      ],
      "path": "fixture::both",
      "symbols": [
        "__RNvCs1In_7fixture4both",
        "$HOST"
      ]
    }
  ],
  "schema": 2,
  "type_evidence": []
}
EOF
diff "$T/rows.want" "$T/rows.d" >"$T/err" || fail 'resolve --dsym: the inlined rows are not as the fixture inlines them'

# spec: analyze takes resolve's inlined_path when the .dSYM confirms it, and refuses it otherwise.
# spec: evid OUT ROW...: schema-2 evidence for $A holding position rows ROW...
evid() {
  out=$1; shift
  printf '{"schema": 2, "kind": "objc-build-evidence", "artifact": {"path": "bin/app", "sha256": "%s"},
 "source": {"tree_sha256": "%s", "revision": "r", "patches_sha256": "p", "features": "f"},
 "crates": [{"name": "fixture", "version": "1.0.0", "checksum": "c", "disambiguator": "1In"}],
 "type_map": [], "type_evidence": [], "binding_receipt": [], "guards": [], "position_evidence": [%s]}\n' \
    "$(sha "$A")" 1111111111111111111111111111111111111111111111111111111111111111 "$(IFS=,; echo "$*")" >"$out"
}
# spec: row ID PATH KEYS: a position row of objectForKey: on NSDictionary, resolved by KEYS
row() {
  printf '{"id": "%s", "path": "%s", %s, "selectors": ["objectForKey:"], "kind": "-", "class": "NSDictionary", "position": {"form": "result", "selector": "dictionary"}, "sources": [{"cite": "tree:lib.rs", "sha256": "2222222222222222222222222222222222222222222222222222222222222222"}], "note": "n"}' \
    "$1" "$2" "$3"
}
# spec: chain SYMBOL PATH...: one inlined_path entry, compact
chain() { s=$1; shift; printf '{"symbol": "%s", "chain": [' "$s"; for p in "$@"; do [ "$p" = "$1" ] || printf ', '; printf '"%s"' "$p"; done; printf ']}'; }
LEAF_INL="$(chain $OUTER fixture::outer fixture::leaf), $(chain $OUTER fixture::outer fixture::mid fixture::leaf), $(chain $REMOTE fixture::remote fixture::leaf)"
# spec: rejected WHAT DETAIL-FRAGMENT: the last analysis exited 4 with a malformed-build-evidence detail holding the
#       fragment
rejected() {
  [ "$rc" = 4 ] || fail "$1: exit $rc, want 4"
  grep '"code": "malformed-build-evidence"' "$T/report" | grep -F -- "$2" >/dev/null ||
    fail "$1: no malformed-build-evidence detail with '$2'; errors '$(codes)'"
}
evid "$T/ev-leaf" "$(row p-leaf fixture::leaf "\"symbols\": [\"$OUTER\", \"$REMOTE\"], \"inlined_path\": [$LEAF_INL]")"
analyze "$T/a/root" "$A" --build-evidence "$T/ev-leaf" --dsym "$T/a/app.dSYM"
grep '"code": "malformed-build-evidence"' "$T/report" >/dev/null && fail "resolve's inlined_path: refused: $(grep '"code": "malformed-build-evidence"' "$T/report")"
grep '"code": "source-tree-mismatch"' "$T/report" | grep -F 'p-leaf' >/dev/null ||
  fail "resolve's inlined_path: p-leaf was not used, or its symbols not taken; errors '$(codes)'"
analyze "$T/a/root" "$A" --build-evidence "$T/ev-leaf"
rejected 'inlined_path without --dsym' 'p-leaf: inlined_path needs the .dSYM'
evid "$T/ev-chain" "$(row p-leaf fixture::leaf "\"symbols\": [\"$OUTER\", \"$REMOTE\"], \"inlined_path\": [$(chain $OUTER fixture::outer fixture::alone fixture::leaf), $(chain $REMOTE fixture::remote fixture::leaf)]")"
analyze "$T/a/root" "$A" --build-evidence "$T/ev-chain" --dsym "$T/a/app.dSYM"
rejected 'a chain the .dSYM lacks' 'p-leaf: the .dSYM holds no copy of fixture::leaf inlined along fixture::outer > fixture::alone > fixture::leaf'
evid "$T/ev-hand" "$(row p-alone fixture::alone "\"symbols\": [\"__RNvCs1In_7fixture5alone\", \"$OUTER\"], \"inlined_path\": [$(chain $OUTER fixture::outer fixture::alone)]")"
analyze "$T/a/root" "$A" --build-evidence "$T/ev-hand" --dsym "$T/a/app.dSYM"
rejected 'a hand-written inlined_path' 'p-alone: the .dSYM holds no inlined copy of fixture::alone'
evid "$T/ev-short" "$(row p-leaf fixture::leaf "\"symbols\": [\"$OUTER\", \"$REMOTE\"], \"inlined_path\": [$(chain $REMOTE fixture::remote fixture::leaf)]")"
analyze "$T/a/root" "$A" --build-evidence "$T/ev-short" --dsym "$T/a/app.dSYM"
rejected 'an outer symbol with no inlined_path entry' "p-leaf: symbol $OUTER demangles to fixture::outer, not the record's path fixture::leaf"

# spec: a row reaches the inlined copies of its function, nested ones included, and nothing else in their outer functions.
mkdir -p "$T/src"
printf 'reviewed\n' >"$T/src/lib.rs"
TREE=$("$DRYDOCK_OBJC" evidence --tree-digest-only --source-root "$T/src") || fail "--tree-digest-only: exit $?"
SRC="\"sources\": [{\"cite\": \"tree:lib.rs\", \"sha256\": \"$(sha "$T/src/lib.rs")\"}]"
# spec: ev3 OUT ARTIFACT GUARDS POSITIONS TYPES [CRATES]: schema-2 evidence for ARTIFACT, its cites under $T/src,
#       pinning fixture and CRATES
ev3() {
  printf '{"schema": 2, "kind": "objc-build-evidence", "artifact": {"path": "bin/app", "sha256": "%s"},
 "source": {"tree_sha256": "%s", "revision": "r", "patches_sha256": "p", "features": "f"},
 "crates": [{"name": "fixture", "version": "1.0.0", "checksum": "c", "disambiguator": "1In"}%s],
 "type_map": [{"rust_type": "fixture::Dict", "class": "NSDictionary", "source": "s"}, {"rust_type": "fixture::Other", "class": "NSArray", "source": "s"}],
 "type_evidence": [%s], "binding_receipt": [], "guards": [%s], "position_evidence": [%s]}\n' \
    "$(sha "$2")" "$TREE" "${6:+, $6}" "$5" "$3" "$4" >"$1"
}
ALL_SELS='"objectForKey:", "count", "description"'
# spec: pos ID PATH KEYS [CLASS [SELECTORS]]: a position row, a downcast to CLASS (NSDictionary), of SELECTORS ($ALL_SELS)
pos() {
  printf '{"id": "%s", "path": "%s", %s, "selectors": [%s], "kind": "-", "class": "%s", "position": {"form": "downcast", "rust_type": "fixture::Dict"}, %s, "note": "n"}' \
    "$1" "$2" "$3" "${5:-$ALL_SELS}" "${4:-NSDictionary}" "$SRC"
}
# spec: closures FUNCTION SELECTOR: how each send of SELECTOR in FUNCTION closed ("null" open), sorted
closures() {
  grep "\"function\": \"$1\"" "$T/report" | grep "\"selector\": \"$2\"" |
    sed -n 's/.*"receiver_closure": "\([^"]*\)".*/\1/p; s/.*"receiver_closure": null.*/null/p' | sort | tr '\n' ' '
}
# spec: verdicts FUNCTION SELECTOR: the verdict of each send of SELECTOR in FUNCTION, sorted
verdicts() {
  grep "\"function\": \"$1\"" "$T/report" | grep "\"selector\": \"$2\"" | sed -n 's/.*"verdict": "\([^"]*\)".*/\1/p' | sort | tr '\n' ' '
}
# spec: proofs TEXT: how many findings' lines hold TEXT
proofs() { grep '"function": "' "$T/report" | grep -cF -- "$1" || true; }
# spec: clean WHAT: no error, and exit 1 for the fixture's sends no row reaches
clean() { [ -z "$(codes)" ] || fail "$1: errors '$(codes)'"; [ "$rc" = 1 ] || fail "$1: exit $rc, want 1"; }
# spec: disagrees WHAT DETAIL...: exit 4, inline-match-disagrees alone, one detail holding every DETAIL
disagrees() {
  w=$1; shift
  [ "$rc" = 4 ] || fail "$w: exit $rc, want 4"
  [ "$(codes)" = "inline-match-disagrees " ] || fail "$w: errors '$(codes)', want 'inline-match-disagrees '"
  grep '"code": "inline-match-disagrees"' "$T/report" >"$T/lines"
  for d in "$@"; do grep -F -- "$d" "$T/lines" >"$T/lines.next" || fail "$w: no inline-match-disagrees detail with '$d'"; mv "$T/lines.next" "$T/lines"; done
}
VIA_MID='reviewed in fixture::leaf, inlined into fixture::mid, inlined into fixture::outer"'
VIA_OUTER='reviewed in fixture::leaf, inlined into fixture::outer"'
VIA_REMOTE='reviewed in fixture::leaf, inlined into fixture::remote"'
LEAF_KEYS="\"symbols\": [\"$OUTER\", \"$REMOTE\"], \"inlined_path\": [$LEAF_INL]"

# Mixed reviews: a retired selector stays unused while the live leaf needs its inline binding.
RETIRED=$(pos p-retired fixture::retired '"symbol": "old"' NSDictionary '"retiredOnly"' |
  sed "s/$(sha "$T/src/lib.rs")/2222222222222222222222222222222222222222222222222222222222222222/")
ev3 "$T/ev-mixed-reviewed" "$A" '' "$(pos p-leaf fixture::leaf '"symbol": "old"'),
  $RETIRED" ''
for debug in none wrong renamed; do
  case "$debug" in
    none) set -- ;;
    wrong) set -- --dsym "$T/b/app.dSYM" ;;
    renamed) set -- --dsym "$DC" ;;
  esac
  rc=0; "$DRYDOCK_OBJC" resolve --artifact "$A" --reviewed "$T/ev-mixed-reviewed" --output "$T/mixed.$debug" \
    "$@" 2>"$T/err" || rc=$?
  [ "$rc" = 4 ] && [ ! -e "$T/mixed.$debug" ] || fail "mixed reviews with $debug debug evidence: exit $rc"
  [ "$debug" != renamed ] || grep -F 'dsym-mismatch' "$T/err" >/dev/null || fail 'resolve trusted a renamed function with a matching UUID'
done
"$DRYDOCK_OBJC" resolve --artifact "$A" --reviewed "$T/ev-mixed-reviewed" --output "$T/mixed.resolved" \
  --dsym "$DW" 2>"$T/err" || fail 'mixed reviews with matching debug evidence'
analyze "$T/a/root" "$A" --build-evidence "$T/mixed.resolved" --source-root "$T/src" --dsym "$DW"
clean 'mixed reviews with unresolved sends'
grep -F '"unused_position_evidence": ["p-retired"]' "$T/report" >/dev/null || fail 'mixed reviews: missing unused row'
[ "$(closures $REMOTE objectForKey:)" = 'R3 ' ] || fail 'mixed reviews: missing inlined proof'
[ "$(closures $OUTER count)" = 'null null ' ] || fail 'mixed reviews: other sends inherited the review'
sed "s/$(sha "$T/src/lib.rs")/2222222222222222222222222222222222222222222222222222222222222222/" \
  "$T/mixed.resolved" >"$T/mixed.changed"
analyze "$T/a/root" "$A" --build-evidence "$T/mixed.changed" --source-root "$T/src" --dsym "$DW"
[ "$rc" = 4 ] && [ "$(codes)" = "position-source-changed " ] ||
  fail "mixed reviews with a changed live citation: exit $rc, errors '$(codes)'"
grep '"code": "position-source-changed"' "$T/report" | grep -F 'p-leaf: tree:lib.rs has sha256' >/dev/null ||
  fail 'mixed reviews: missing changed citation for live row'

# R3, a leaf row: its four copies close, outer's own sends stay open though the row names their selectors.
ev3 "$T/ev-r3-leaf" "$A" '' "$(pos p-leaf fixture::leaf "$LEAF_KEYS")" ''
analyze "$T/a/root" "$A" --build-evidence "$T/ev-r3-leaf" --source-root "$T/src" --dsym "$T/a/app.dSYM"
clean 'R3 leaf'
[ "$(closures $OUTER objectForKey:)" = 'R3 R3 R3 ' ] || fail "R3 leaf: outer's objectForKey: sends are '$(closures $OUTER objectForKey:)'"
[ "$(closures $REMOTE objectForKey:)" = 'R3 ' ] || fail "R3 leaf: remote's objectForKey: is '$(closures $REMOTE objectForKey:)'"
[ "$(closures $OUTER description)" = 'null ' ] || fail "R3 leaf: outer's own description is '$(closures $OUTER description)'"
[ "$(closures $OUTER count)" = 'null null ' ] || fail "R3 leaf: mid's count sends are '$(closures $OUTER count)'"
[ "$(closures __RNvCs1In_7fixture5alone objectForKey:)" = 'null ' ] || fail 'R3 leaf: alone was closed'
[ "$(proofs "$VIA_MID")" = 2 ] && [ "$(proofs "$VIA_OUTER")" = 1 ] && [ "$(proofs "$VIA_REMOTE")" = 1 ] ||
  fail "R3 leaf: the proofs do not name each copy's chain"

# R3, a mid row: mid's copies, with the leaf nested in each; not the leaf outer holds directly, nor outer's own send.
ev3 "$T/ev-r3-mid" "$A" '' "$(pos p-mid fixture::mid "\"symbol\": \"$OUTER\", \"inlined_path\": [$(chain $OUTER fixture::outer fixture::mid)]")" ''
analyze "$T/a/root" "$A" --build-evidence "$T/ev-r3-mid" --source-root "$T/src" --dsym "$T/a/app.dSYM"
clean 'R3 mid'
[ "$(closures $OUTER objectForKey:)" = 'R3 R3 null ' ] || fail "R3 mid: outer's objectForKey: sends are '$(closures $OUTER objectForKey:)'"
[ "$(closures $OUTER count)" = 'R3 R3 ' ] || fail "R3 mid: mid's count sends are '$(closures $OUTER count)'"
[ "$(closures $OUTER description)" = 'null ' ] || fail "R3 mid: outer's own description is '$(closures $OUTER description)'"
[ "$(proofs 'reviewed in fixture::mid, inlined into fixture::outer"')" = 4 ] || fail 'R3 mid: the proofs do not name the chain'

# A row that reaches no send is not checked, even where its outer function's own sends have its selectors.
ev3 "$T/ev-r3-none" "$A" '' "$(pos p-outer fixture::outer "\"symbol\": \"$OUTER\"" NSDictionary '"description"'),
  $(pos p-bad fixture::leaf "$LEAF_KEYS" NSNoSuchClass '"description"')" ''
analyze "$T/a/root" "$A" --build-evidence "$T/ev-r3-none" --source-root "$T/src" --dsym "$T/a/app.dSYM"
clean 'R3 reaching nothing'
[ "$(closures $OUTER description)" = 'R3 ' ] || fail "R3 reaching nothing: outer's own description is '$(closures $OUTER description)'"
grep -F '"unused_position_evidence": ["p-bad"]' "$T/report" >/dev/null || fail 'R3 reaching nothing: p-bad was used'

# A hand-written outer symbol the artifact lacks does not stand on its base.
FAKE=$OUTER.llvm.999
ev3 "$T/ev-fake" "$A" '' "$(pos p-leaf fixture::leaf "\"symbols\": [\"$FAKE\", \"$REMOTE\"], \"inlined_path\": [$(chain $FAKE fixture::outer fixture::leaf), $(chain $REMOTE fixture::remote fixture::leaf)]")" ''
analyze "$T/a/root" "$A" --build-evidence "$T/ev-fake" --source-root "$T/src" --dsym "$T/a/app.dSYM"
rejected 'an outer symbol the artifact lacks' "p-leaf: inlined_path symbol $FAKE is not a symbol of the artifact"

# A .dSYM whose ranges do not nest at the sends in mid's copies: a leaf row cannot tell whether they are its own.
DA=$T/amb.dSYM/Contents/Resources/DWARF/app
mkdir -p "$T/amb.dSYM/Contents/Resources/DWARF"
cp "$DW" "$DA"
"$DWARFDUMP" --debug-info "$DW" >"$T/dump"
# spec: the direct leaf copy in outer (an inlined leaf one level down), and outer's own low_pc
LOHI=$(awk '/DW_TAG_/ { sp = 0; inl = 0 } /DW_TAG_subprogram/ { sp = 1; outer = 0; lo = "" }
  /DW_TAG_inlined_subroutine/ { inl = match($0, /:     DW_TAG/) ? 1 : 0; leaf = 0 }
  sp && /DW_AT_low_pc/ { lo = $2 } sp && /linkage_name/ && /fixture5outer/ { outer = 1; olo = lo }
  inl && outer && /abstract_origin/ && /fixture4leaf/ { leaf = 1 } inl && outer && leaf && /DW_AT_low_pc/ { ll = $2 }
  inl && outer && leaf && /DW_AT_high_pc/ { lh = $2; leaf = 0 } END { print olo, ll, lh }' "$T/dump" | tr -d '()')
set -- $LOHI
[ $# = 3 ] || fail "the fixture's .dSYM: no outer low_pc and direct leaf copy in '$LOHI'"
OLO=$1 LLO=$2 LHI=$3 perl -0777 -pi -e '$o = pack("Q<Q<", hex $ENV{LLO}, hex $ENV{LHI}); $n = pack("Q<Q<", hex $ENV{OLO}, hex $ENV{LHI});
  s/\Q$o\E/$n/ == 1 or die "the direct leaf copy not found once\n"' "$DA" || fail 'widening the direct leaf copy'
analyze "$T/a/root" "$A" --build-evidence "$T/ev-r3-leaf" --source-root "$T/src" --dsym "$T/amb.dSYM"
disagrees 'ranges that do not nest' 'p-leaf: this send in' "may lie in an inlined copy of fixture::leaf, but the .dSYM's ranges do not nest here"
# A row whose selectors no send there has is not asked about those sends, so their ranges do not fail the run.
ev3 "$T/ev-amb-r3" "$A" '' "$(pos p-leaf fixture::leaf "$LEAF_KEYS" NSDictionary '"copy"')" ''
analyze "$T/a/root" "$A" --build-evidence "$T/ev-amb-r3" --source-root "$T/src" --dsym "$T/amb.dSYM"
clean 'ranges that do not nest, an R3 row of another selector'
grep -F '"unused_position_evidence": ["p-leaf"]' "$T/report" >/dev/null || fail 'ranges that do not nest: the R3 row was used'
ev3 "$T/ev-amb-r2" "$A" '' '' "$(printf '{"id": "t-leaf", "path": "fixture::leaf", %s, "rust_type": "fixture::Dict", "position": "self", "selectors": ["copy"], "kind": "-", %s, "note": "n"}' "$LEAF_KEYS" "$SRC")"
analyze "$T/a/root" "$A" --build-evidence "$T/ev-amb-r2" --source-root "$T/src" --dsym "$T/amb.dSYM"
clean 'ranges that do not nest, an R2 row of another selector'
grep -F '"unused_type_evidence": ["t-leaf"]' "$T/report" >/dev/null || fail 'ranges that do not nest: the R2 row was used'

# A .dSYM with no subprogram over outer's code: a send there in a row's outer function has no chain, so is refused.
DN=$T/nochain.dSYM/Contents/Resources/DWARF/app
mkdir -p "$T/nochain.dSYM/Contents/Resources/DWARF"
cp "$DW" "$DN"
OHI=$(awk '/DW_TAG_subprogram/ { sp = 1; lo = ""; hi = "" } /DW_TAG_inlined_subroutine/ { sp = 0 }
  sp && /DW_AT_low_pc/ { lo = $2 } sp && /DW_AT_high_pc/ { hi = $2 } sp && /linkage_name/ && /fixture5outer/ { print lo, hi; exit }' \
  "$T/dump" | tr -d '()')
set -- $OHI
[ $# = 2 ] || fail "the fixture's .dSYM: no outer low_pc and high_pc in '$OHI'"
OLO=$1 OHI=$2 perl -0777 -pi -e '$o = pack("Q<Q<", hex $ENV{OLO}, hex $ENV{OHI}); $n = pack("Q<Q<", hex $ENV{OLO}, hex $ENV{OLO});
  s/\Q$o\E/$n/ == 1 or die "outer'"'"'s ranges not found once\n"' "$DN" || fail 'emptying outer'"'"'s ranges'
ev3 "$T/ev-nochain" "$A" '' "$(pos p-leaf fixture::leaf "$LEAF_KEYS" NSDictionary '"description"')" ''
analyze "$T/a/root" "$A" --build-evidence "$T/ev-nochain" --source-root "$T/src" --dsym "$T/nochain.dSYM"
disagrees 'a send with no chain' "p-leaf: this send in $OUTER may lie in an inlined copy of fixture::leaf, but the .dSYM gives no inline chain here"
analyze "$T/a/root" "$A" --build-evidence "$T/mixed.resolved" --source-root "$T/src" --dsym "$DN"
disagrees 'mixed reviews with incomplete debug evidence' 'p-leaf:' 'no inline chain here'

# A function on a send's chain with no v0 linkage name is no path, and matches no entry: with mid's linkage name
# unreadable, the leaf copies nested in mid stay open, the others close.
DX=$T/nomid.dSYM/Contents/Resources/DWARF/app
mkdir -p "$T/nomid.dSYM/Contents/Resources/DWARF"
cp "$DW" "$DX"
perl -0777 -pi -e 's/__RNvCs1In_7fixture3mid\0/__XNvCs1In_7fixture3mid\0/ == 1 or die "mid'"'"'s linkage name not found once\n"' "$DX" ||
  fail 'renaming mid'
ev3 "$T/ev-nomid" "$A" '' "$(pos p-leaf fixture::leaf "\"symbols\": [\"$OUTER\", \"$REMOTE\"], \"inlined_path\": [$(chain $OUTER fixture::outer fixture::leaf), $(chain $REMOTE fixture::remote fixture::leaf)]")" ''
analyze "$T/a/root" "$A" --build-evidence "$T/ev-nomid" --source-root "$T/src" --dsym "$T/nomid.dSYM"
clean 'a chain with no path for mid'
[ "$(closures $OUTER objectForKey:)" = 'R3 null null ' ] || fail "a chain with no path for mid: outer's objectForKey: sends are '$(closures $OUTER objectForKey:)'"
[ "$(closures $REMOTE objectForKey:)" = 'R3 ' ] || fail "a chain with no path for mid: remote's objectForKey: is '$(closures $REMOTE objectForKey:)'"

# A function both out of line and inlined: the row reaches its own sends and its copy's, not host's own.
ev3 "$T/ev-both" "$A" '' "$(pos p-both fixture::both "\"symbols\": [\"__RNvCs1In_7fixture4both\", \"$HOST\"], \"inlined_path\": [$(chain $HOST fixture::host fixture::both)]" NSDictionary '"copy", "hash"')" ''
analyze "$T/a/root" "$A" --build-evidence "$T/ev-both" --source-root "$T/src" --dsym "$T/a/app.dSYM"
clean 'a function both out of line and inlined'
[ "$(closures __RNvCs1In_7fixture4both copy)" = 'R3 ' ] || fail "out of line and inlined: both's own copy is '$(closures __RNvCs1In_7fixture4both copy)'"
[ "$(closures $HOST copy)" = 'R3 ' ] || fail "out of line and inlined: host's copy of both is '$(closures $HOST copy)'"
[ "$(closures $HOST hash)" = 'null ' ] || fail "out of line and inlined: host's own hash is '$(closures $HOST hash)'"
[ "$(proofs 'reviewed in fixture::both, inlined into fixture::host"')" = 1 ] || fail 'out of line and inlined: the proof in host'

# Refused before use: an inlined_path entry whose symbol the row does not list, and entries that are not
# {symbol, chain} with a chain of two or more paths ending at the row's path.
ev3 "$T/ev-unlisted" "$A" '' "$(pos p-leaf fixture::leaf "\"symbols\": [\"$REMOTE\"], \"inlined_path\": [$LEAF_INL]")" ''
analyze "$T/a/root" "$A" --build-evidence "$T/ev-unlisted" --source-root "$T/src" --dsym "$T/a/app.dSYM"
rejected 'an inlined_path symbol not among the symbols' "p-leaf: inlined_path symbol $OUTER is not among the record's symbols"
for bad in "[]|inlined_path is not a non-empty list" \
  "[{\"symbol\": \"$REMOTE\", \"chain\": [\"fixture::remote\", \"fixture::leaf\"], \"why\": \"x\"}]|is not exactly {symbol, chain} with two or more paths" \
  "[{\"symbol\": \"$REMOTE\"}]|is not exactly {symbol, chain} with two or more paths" \
  "[{\"symbol\": \"$REMOTE\", \"chain\": [\"fixture::leaf\"]}]|is not exactly {symbol, chain} with two or more paths" \
  "[{\"symbol\": \"$REMOTE\", \"chain\": [\"fixture::remote\", 7]}]|an inlined_path chain is not a list of non-empty strings" \
  "[{\"symbol\": \"$REMOTE\", \"chain\": [\"fixture::leaf\", \"fixture::remote\"]}]|an inlined_path chain ends at fixture::remote, not the record's path fixture::leaf"; do
  ev3 "$T/ev-parse" "$A" '' "$(pos p-leaf fixture::leaf "\"symbols\": [\"$REMOTE\"], \"inlined_path\": ${bad%%|*}")" ''
  analyze "$T/a/root" "$A" --build-evidence "$T/ev-parse" --source-root "$T/src" --dsym "$T/a/app.dSYM"
  rejected "inlined_path ${bad%%|*}" "${bad#*|}"
done

# A row whose function is not inlined: the same report with and without the .dSYM, but for its hash.
ev3 "$T/ev-alone" "$A" '' "$(pos p-alone fixture::alone '"symbol": "__RNvCs1In_7fixture5alone"')" ''
analyze "$T/a/root" "$A" --build-evidence "$T/ev-alone" --source-root "$T/src"
clean 'alone without --dsym'
[ "$(closures __RNvCs1In_7fixture5alone objectForKey:)" = 'R3 ' ] || fail 'alone without --dsym: its send did not close'
cp "$T/report" "$T/alone.bare"
analyze "$T/a/root" "$A" --build-evidence "$T/ev-alone" --source-root "$T/src" --dsym "$T/a/app.dSYM"
clean 'alone with --dsym'
undsym "$T/report" | cmp - "$T/alone.bare" >/dev/null || fail 'alone: --dsym changes the report beyond its hash'

# An outer symbol with an LLVM suffix: its copies match on the symbol's base.
build s "$FX" -DSUFFIX || fail 'building the suffixed fixture'
OUTER_S=$OUTER.llvm.1234
ev3 "$T/ev-suffix" "$T/s/root/bin/app" '' "$(pos p-leaf fixture::leaf "\"symbols\": [\"$OUTER_S\", \"$REMOTE\"], \"inlined_path\": [$(chain $OUTER_S fixture::outer fixture::leaf), $(chain $OUTER_S fixture::outer fixture::mid fixture::leaf), $(chain $REMOTE fixture::remote fixture::leaf)]")" ''
analyze "$T/s/root" "$T/s/root/bin/app" --build-evidence "$T/ev-suffix" --source-root "$T/src" --dsym "$T/s/app.dSYM"
clean 'a suffixed outer symbol'
[ "$(closures $OUTER_S objectForKey:)" = 'R3 R3 R3 ' ] || fail "a suffixed outer symbol: its objectForKey: sends are '$(closures $OUTER_S objectForKey:)'"
[ "$(closures $OUTER_S description)" = 'null ' ] || fail 'a suffixed outer symbol: its own description closed'

# R2, a row for mid named as an impl method: mid's copies' open sends, the nested leaf's included, and not outer's.
build i "$FX" -DIMPL || fail 'building the impl fixture'
IMID='<fixture::Dict>::mid'
# spec: ty ID RUST-TYPE [SELECTORS]: a type row of SELECTORS ($ALL_SELS) for $IMID
ty() {
  printf '{"id": "%s", "path": "%s", "symbol": "%s", "inlined_path": [%s], "rust_type": "%s", "position": "self", "selectors": [%s], "kind": "-", %s, "note": "n"}' \
    "$1" "$IMID" "$OUTER" "$(chain $OUTER fixture::outer "$IMID")" "$2" "${3:-$ALL_SELS}" "$SRC"
}
ev3 "$T/ev-r2" "$T/i/root/bin/app" '' '' "$(ty t-mid fixture::Dict)"
analyze "$T/i/root" "$T/i/root/bin/app" --build-evidence "$T/ev-r2" --source-root "$T/src" --dsym "$T/i/app.dSYM"
clean 'R2 mid'
[ "$(closures $OUTER objectForKey:)" = 'R2 R2 null ' ] || fail "R2 mid: outer's objectForKey: sends are '$(closures $OUTER objectForKey:)'"
[ "$(closures $OUTER count)" = 'R2 R2 ' ] || fail "R2 mid: mid's count sends are '$(closures $OUTER count)'"
[ "$(closures $OUTER description)" = 'null ' ] || fail "R2 mid: outer's own description is '$(closures $OUTER description)'"
[ "$(proofs "reviewed in $IMID, inlined into fixture::outer\"")" = 4 ] || fail 'R2 mid: the proofs do not name the chain'
# Each copy is checked as the function would be: a type its impl does not hold disagrees.
ev3 "$T/ev-r2-other" "$T/i/root/bin/app" '' '' "$(ty t-other fixture::Other)"
analyze "$T/i/root" "$T/i/root/bin/app" --build-evidence "$T/ev-r2-other" --source-root "$T/src" --dsym "$T/i/app.dSYM"
disagrees 'R2 of a type the copy lacks' "the copy of $IMID inlined along fixture::outer > $IMID in $OUTER" \
  't-other: fixture::Other is not in the impl self type of'

# A type row that reaches no send is not checked, though outer's own send has its selector.
ev3 "$T/ev-r2-none" "$T/i/root/bin/app" '' '' "$(ty t-bad fixture::Other '"description"')"
analyze "$T/i/root" "$T/i/root/bin/app" --build-evidence "$T/ev-r2-none" --source-root "$T/src" --dsym "$T/i/app.dSYM"
clean 'R2 reaching nothing'
grep -F '"unused_type_evidence": ["t-bad"]' "$T/report" >/dev/null || fail 'R2 reaching nothing: t-bad was used'

# A guard row for leaf: each copy, nested ones included, holds exactly the guarded sends it covers.
LDX=-Wl,-needed_framework,Foundation build g "$FX" -DGUARD || fail 'building the guarded fixture'
LDX=-Wl,-needed_framework,Foundation build ge "$FX" -DGUARD -DEXTRA_SEND || fail 'building the twice-guarded fixture'
# spec: guard COUNT: a reviewed guard row for leaf covering COUNT guarded objectForKey: sends
guard() {
  printf '{"id": "g-leaf", "path": "fixture::leaf", %s, "selector": "objectForKey:", "guard": "respondsToSelector:", "fallback": "returns d", %s, "covers": [{"selector": "objectForKey:", "count": %s}], "provenance": {"revision": "r", "patches_sha256": "p", "features": "f"}, "review": {"status": "reviewed", "reviewer": "A. Reviewer", "reason": "NO returns d"}}' \
    "$LEAF_KEYS" "$SRC" "$1"
}
G=$T/g/root/bin/app
ev3 "$T/ev-g1" "$G" "$(guard 1)" '' ''
analyze "$T/g/root" "$G" --build-evidence "$T/ev-g1" --source-root "$T/src" --dsym "$T/g/app.dSYM"
clean 'guard'
[ "$(verdicts $OUTER objectForKey:)" = 'guarded guarded guarded ' ] || fail "guard: outer's objectForKey: sends are '$(verdicts $OUTER objectForKey:)'"
[ "$(verdicts $REMOTE objectForKey:)" = 'guarded ' ] || fail "guard: remote's objectForKey: is '$(verdicts $REMOTE objectForKey:)'"
[ "$(proofs "$VIA_MID")" = 2 ] && [ "$(proofs "$VIA_OUTER")" = 1 ] && [ "$(proofs "$VIA_REMOTE")" = 1 ] ||
  fail "guard: the proofs do not name each copy's chain"
grep -F '"unused_guard_records": []' "$T/report" >/dev/null || fail 'guard: the record was not used'
ev3 "$T/ev-g2" "$G" "$(guard 2)" '' ''
analyze "$T/g/root" "$G" --build-evidence "$T/ev-g2" --source-root "$T/src" --dsym "$T/g/app.dSYM"
disagrees 'a guard covering more than a copy holds' 'g-leaf: the copy of fixture::leaf inlined along fixture::outer > ' \
  "in $OUTER (DIE 0x" 'measures 1 guarded objectForKey: sends in x86_64; the record covers 2'
ev3 "$T/ev-ge" "$T/ge/root/bin/app" "$(guard 1)" '' ''
analyze "$T/ge/root" "$T/ge/root/bin/app" --build-evidence "$T/ev-ge" --source-root "$T/src" --dsym "$T/ge/app.dSYM"
disagrees 'a copy holding a guarded send the guard does not cover' 'g-leaf: the copy of fixture::leaf inlined along ' \
  'measures 2 guarded objectForKey: sends in x86_64; the record covers 1'

# spec: one path inlined from two versions of one crate: demo::helper of demo 1.0.0 and of 2.0.0 read alike, but are
#       not copies of one instance. With both pinned, resolve is resolve-ambiguous and analyze refuses a row that
#       lists both; with one pinned, the row reaches that version's copies alone, the other's sends staying open.
VX=$HERE/fixtures/inline-versions
# spec: vbuild NAME [CFLAG]...: $T/NAME/root/bin/app and $T/NAME/app.dSYM from inline-versions, demo built in a
#       registry-style NAME-VERSION directory per version, since the debug map is what ties a disambiguator to a version
vbuild() {
  vn=$1; shift
  mkdir -p "$T/$vn/root/bin" "$T/$vn/lto"
  for v in 1 2; do
    mkdir -p "$T/$vn/reg/demo-$v.0.0/src"
    cp "$VX/demo.c" "$T/$vn/reg/demo-$v.0.0/src/lib.c"
    (cd "$T/$vn/reg/demo-$v.0.0" && env -i PATH=/usr/bin:/bin "$CC" -g -O2 -flto=thin -DDIS=${v}V$v "$@" -c src/lib.c -o lib.o) ||
      return 1
  done
  env -i PATH=/usr/bin:/bin "$CC" -g -O2 -flto=thin -c "$VX/app.c" -o "$T/$vn/app.o" &&
  env -i PATH=/usr/bin:/bin "$CC" -O2 -flto=thin "$T/$vn/app.o" "$T/$vn/reg/demo-1.0.0/lib.o" "$T/$vn/reg/demo-2.0.0/lib.o" \
    -lobjc ${LDX:-} -Wl,-dead_strip -o "$T/$vn/root/bin/app" -Wl,-object_path_lto,"$T/$vn/lto" &&
  "$DSYMUTIL" "$T/$vn/root/bin/app" -o "$T/$vn/app.dSYM" 2>"$T/err"
}
vbuild v || fail 'building the two-version fixture'
VA=$T/v/root/bin/app VONE=__RNvCs7Ab_3app3one VTWO=__RNvCs7Ab_3app3two VBOTH=__RNvCs7Ab_3app4both
analyze "$T/v/root" "$VA" --dsym "$T/v/app.dSYM"
[ "$(closures $VONE objectForKey:)" = 'null ' ] && [ "$(closures $VTWO objectForKey:)" = 'null ' ] &&
  [ "$(closures $VBOTH objectForKey:)" = 'null null ' ] || fail 'the two-version fixture does not inline helper as its header says'
DEMO1='{"name": "demo", "version": "1.0.0", "checksum": "c1", "disambiguator": "1V1"}'
DEMO2='{"name": "demo", "version": "2.0.0", "checksum": "c2", "disambiguator": "2V2"}'
# spec: vresolve OUT CRATES: resolve --dsym of a row for demo::helper, the reviewed evidence pinning CRATES; rc, $T/err
vresolve() {
  printf '{"schema": 2, "kind": "objc-build-evidence", "crates": [%s], "guards": [], "type_evidence": [],
 "position_evidence": [{"id": "p-helper", "path": "demo::helper"}]}\n' "$2" >"$T/v/reviewed.json"
  rc=0; "$DRYDOCK_OBJC" resolve --artifact "$VA" --reviewed "$T/v/reviewed.json" --output "$1" --dsym "$T/v/app.dSYM" \
    2>"$T/err" || rc=$?
}
vresolve "$T/v/both.json" '{"name": "demo", "version": "1.0.0"}, {"name": "demo", "version": "2.0.0"}'
[ "$rc" = 4 ] || fail "resolve, two versions pinned: exit $rc, want 4"
grep -F 'resolve-ambiguous: p-helper: path demo::helper' "$T/err" | grep -F 'not copies of one instance' >/dev/null ||
  fail 'resolve, two versions pinned: not resolve-ambiguous'
[ ! -e "$T/v/both.json" ] || fail 'resolve, two versions pinned: wrote output'
ev3 "$T/v/ev-both" "$VA" '' "$(pos p-helper demo::helper "\"symbols\": [\"$VONE\", \"$VTWO\", \"$VBOTH\"], \"inlined_path\": [$(chain $VONE app::one demo::helper), $(chain $VTWO app::two demo::helper), $(chain $VBOTH app::both demo::helper)]")" '' "$DEMO1, $DEMO2"
analyze "$T/v/root" "$VA" --build-evidence "$T/v/ev-both" --source-root "$T/src" --dsym "$T/v/app.dSYM"
rejected 'a row listing two versions' 'p-helper: symbols '
grep '"code": "malformed-build-evidence"' "$T/report" | grep -F 'are not copies of one instance of the record'"'"'s path demo::helper' >/dev/null ||
  fail "a row listing two versions: not 'not copies of one instance'"
grep -F '"receiver_closure": "R3"' "$T/report" >/dev/null && fail 'a row listing two versions closed a send'
vresolve "$T/v/one.json" '{"name": "demo", "version": "1.0.0"}'
[ "$rc" = 0 ] || fail "resolve, one version pinned: exit $rc"
cat >"$T/v/one.want" <<EOW
{
  "crates": [
    {
      "disambiguator": "1V1",
      "name": "demo",
      "version": "1.0.0"
    }
  ],
  "guards": [],
  "kind": "objc-build-evidence",
  "position_evidence": [
    {
      "id": "p-helper",
      "inlined_path": [
$(entry $VONE app::one demo::helper),
$(entry $VBOTH app::both demo::helper)
      ],
      "path": "demo::helper",
      "symbols": [
        "$VONE",
        "$VBOTH"
      ]
    }
  ],
  "schema": 2,
  "type_evidence": []
}
EOW
diff "$T/v/one.want" "$T/v/one.json" >"$T/err" || fail 'resolve, one version pinned: not its copies alone'
ev3 "$T/v/ev-one" "$VA" '' "$(pos p-helper demo::helper "\"symbols\": [\"$VONE\", \"$VBOTH\"], \"inlined_path\": [$(chain $VONE app::one demo::helper), $(chain $VBOTH app::both demo::helper)]")" '' "$DEMO1"
analyze "$T/v/root" "$VA" --build-evidence "$T/v/ev-one" --source-root "$T/src" --dsym "$T/v/app.dSYM"
clean 'one version pinned'
[ "$(closures $VONE objectForKey:)" = 'R3 ' ] || fail "one version pinned: one's send is '$(closures $VONE objectForKey:)'"
[ "$(closures $VBOTH objectForKey:)" = 'R3 null ' ] || fail "one version pinned: both's sends are '$(closures $VBOTH objectForKey:)'"
[ "$(closures $VTWO objectForKey:)" = 'null ' ] || fail "one version pinned: two's send is '$(closures $VTWO objectForKey:)'"
[ "$(proofs 'reviewed in demo::helper, inlined into app::both"')" = 1 ] || fail 'one version pinned: the proof in both'

# The same for a guard row: listing both versions is refused, and with one pinned each copy of it holds what it covers.
LDX=-Wl,-needed_framework,Foundation vbuild vg -DGUARD || fail 'building the guarded two-version fixture'
VG=$T/vg/root/bin/app
# spec: vguard KEYS: a reviewed guard row for demo::helper, resolved by KEYS, covering one guarded objectForKey: send
vguard() {
  printf '{"id": "g-helper", "path": "demo::helper", %s, "selector": "objectForKey:", "guard": "respondsToSelector:", "fallback": "returns d", %s, "covers": [{"selector": "objectForKey:", "count": 1}], "provenance": {"revision": "r", "patches_sha256": "p", "features": "f"}, "review": {"status": "reviewed", "reviewer": "A. Reviewer", "reason": "NO returns d"}}' \
    "$1" "$SRC"
}
ev3 "$T/vg/ev-both" "$VG" "$(vguard "\"symbols\": [\"$VONE\", \"$VTWO\", \"$VBOTH\"], \"inlined_path\": [$(chain $VONE app::one demo::helper), $(chain $VTWO app::two demo::helper), $(chain $VBOTH app::both demo::helper)]")" '' '' "$DEMO1, $DEMO2"
analyze "$T/vg/root" "$VG" --build-evidence "$T/vg/ev-both" --source-root "$T/src" --dsym "$T/vg/app.dSYM"
rejected 'a guard row listing two versions' 'are not copies of one instance of the record'"'"'s path demo::helper'
grep -F '"verdict": "guarded"' "$T/report" >/dev/null && fail 'a guard row listing two versions guarded a send'
ev3 "$T/vg/ev-one" "$VG" "$(vguard "\"symbols\": [\"$VONE\", \"$VBOTH\"], \"inlined_path\": [$(chain $VONE app::one demo::helper), $(chain $VBOTH app::both demo::helper)]")" '' '' "$DEMO1"
analyze "$T/vg/root" "$VG" --build-evidence "$T/vg/ev-one" --source-root "$T/src" --dsym "$T/vg/app.dSYM"
clean 'a guard row, one version pinned'
[ "$(verdicts $VONE objectForKey:)" = 'guarded ' ] || fail "a guard row, one version pinned: one's send is '$(verdicts $VONE objectForKey:)'"
[ "$(verdicts $VBOTH objectForKey:)" = 'guarded unresolved ' ] ||
  fail "a guard row, one version pinned: both's sends are '$(verdicts $VBOTH objectForKey:)'"
[ "$(verdicts $VTWO objectForKey:)" = 'unresolved ' ] || fail "a guard row, one version pinned: two's send is '$(verdicts $VTWO objectForKey:)'"

# Rows whose function is not inlined: objc-evidence-schema2-test.sh's row cases, with and without a matching .dSYM,
# give the same report but for its hash.
SDK=$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch x86_64)
mkdir -p "$T/plain/root/bin"
# platform: env -i keeps CPATH and SDKROOT from steering the fixture away from the pinned SDK.
env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$SDK" -mmacosx-version-min=10.9 -O1 -g \
  "$HERE/fixtures/plain.c" -o "$T/plain/root/bin/plain" || fail 'building plain'
"$DSYMUTIL" "$T/plain/root/bin/plain" -o "$T/plain/plain.dSYM" 2>"$T/err" || fail 'dsymutil: plain'
P=$T/plain/root/bin/plain
for ev in valid.json no-records.json crate-prerelease.json; do
  sed "s/@ARTIFACT_SHA256@/$(sha "$P")/" "$HERE/fixtures/evidence-schema2/$ev" >"$T/ev"
  analyze "$T/plain/root" "$P" --build-evidence "$T/ev"
  [ "$rc" = 0 ] || fail "$ev without --dsym: exit $rc, errors '$(codes)'"
  cp "$T/report" "$T/plain.bare"
  analyze "$T/plain/root" "$P" --build-evidence "$T/ev" --dsym "$T/plain/plain.dSYM"
  [ "$rc" = 0 ] || fail "$ev with --dsym: exit $rc, errors '$(codes)'"
  grep -F '"dsym": {"sha256": "' "$T/report" >/dev/null || fail "$ev: the report lacks the .dSYM's sha256"
  undsym "$T/report" | cmp - "$T/plain.bare" >/dev/null || fail "$ev: --dsym changes the report beyond its hash"
done

# Linkage names Mach-O spells with one more leading '_' (a block's invoke function) or alike (asm("_plain")) bind.
mkdir -p "$T/spell/root/bin"
env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$SDK" -mmacosx-version-min=10.9 -O1 -g -c \
  "$HERE/fixtures/dsym-spellings.m" -o "$T/spell/s.o" &&
  env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$SDK" -mmacosx-version-min=10.9 "$T/spell/s.o" -lobjc \
    -o "$T/spell/root/bin/s" || fail 'building dsym-spellings'
"$DSYMUTIL" "$T/spell/root/bin/s" -o "$T/spell/s.dSYM" 2>"$T/err" || fail 'dsymutil: dsym-spellings'
"$DWARFDUMP" --debug-info "$T/spell/s.dSYM" >"$T/dump"
grep -F '("__main_block_invoke")' "$T/dump" >/dev/null && grep -F '("_plain")' "$T/dump" >/dev/null ||
  fail 'dsym-spellings: the .dSYM lacks the linkage names __main_block_invoke and _plain'
analyze "$T/spell/root" "$T/spell/root/bin/s"
spell_rc=$rc
[ "$spell_rc" = 1 ] || fail "dsym-spellings without --dsym: exit $spell_rc, want 1"
for f in ___main_block_invoke _plain; do
  grep -F "\"function\": \"$f\"" "$T/report" >/dev/null || fail "dsym-spellings: no send in $f"
done
cp "$T/report" "$T/spell.bare"
analyze "$T/spell/root" "$T/spell/root/bin/s" --dsym "$T/spell/s.dSYM"
[ "$rc" = "$spell_rc" ] || fail "dsym-spellings with --dsym: exit $rc, errors '$(codes)'"
undsym "$T/report" | cmp - "$T/spell.bare" >/dev/null || fail 'dsym-spellings: --dsym changes the report beyond its hash'

passed=1
echo 'PASS: objc-inline-test.sh'
