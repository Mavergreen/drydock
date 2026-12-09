#!/bin/sh
# platform: host-agnostic -- reads tests/ and the CTestTestfile.cmake this build wrote, and runs the family's trap
#   under /bin/sh and every bash it finds; /bin/sh is bash 3.2 on 10.9 and on macOS, dash on Linux
#   usage: runs_to_end_test.sh CTESTFILE
# spec: a test that didn't run must never read as a pass. Every EXIT trap in tests/ keeps the status it was
#   entered with. Every test script -- each tests/ script an add_test line runs, and every tests/**/*test.sh --
#   sets passed= before its first trap, ends each EXIT trap with the sentinel below, and ends with passed=1 and
#   a PASS line naming itself. bash 3.2 enters an EXIT trap with $? = 0 after an unbound variable under set -eu,
#   so keeping the status alone still passes a run that stopped early: the sentinel is what fails it.
set -u
CTESTFILE=${1:?usage: runs_to_end_test.sh CTESTFILE}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/runs-to-end-test.XXXXXX") || exit 1
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fails=0
ok() { echo "PASS $1"; }
bad() { echo "FAIL $1"; fails=$((fails + 1)); }
KEEP='exit $rc'
SENTINEL='[ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc'

trap_bodies() {  # FILE: each EXIT trap's body on a line of its own, its newlines as spaces
  awk '{ s = s $0 "\n" } END {
    while ((i = index(s, "trap '\''")) > 0) {
      s = substr(s, i + 6); j = index(s, "'\''"); body = substr(s, 1, j - 1); s = substr(s, j + 1)
      sigs = substr(s, 1, index(s, "\n") - 1); sub(/;.*/, "", sigs)
      if (sigs ~ /(^|[ \t])EXIT([ \t]|$)/) { gsub(/\n/, " ", body); print body }
    } }' "$1"
}
ends_with() { case $1 in *"$2") return 0 ;; esac; return 1; }

problems() {  # FILE NAME KIND: what FILE breaks of the rule, one line each; KIND is test or helper
  grep -nE '(^|[;&|{(])[[:space:]]*trap[[:space:]]+("[^"]*"|-|[A-Za-z_][A-Za-z0-9_]*)[[:space:]]+([A-Z0-9]+[[:space:]]+)*EXIT([^A-Za-z0-9_]|$)' "$1" |
    sed 's/^/an EXIT trap not in single quotes: /'
  trap_bodies "$1" >"$T/bodies"
  while IFS= read -r b; do
    case $b in 'rc=$?;'*) ;; *) echo "an EXIT trap that does not start rc=\$?: $b"; continue ;; esac
    if [ "$3" = test ]; then ends_with "$b" "$SENTINEL" || echo "an EXIT trap that does not end with the sentinel: $b"
    else ends_with "$b" "$KEEP" || echo "an EXIT trap that does not end exit \$rc: $b"; fi
  done <"$T/bodies"
  [ "$3" = test ] || return 0
  [ -s "$T/bodies" ] || echo "no EXIT trap"
  awk '/^[[:space:]]*passed=$/ { if (!t) p = 1 } index($0, "trap '\''") { t = 1 } END { exit !p }' "$1" ||
    echo "no passed= before its first trap"
  awk 'NF { a = b; b = $0 } END { print a; print b }' "$1" >"$T/tail"
  [ "$(sed -n 1p "$T/tail")" = 'passed=1' ] || echo "its next-to-last line is not passed=1"
  case $(sed -n 2p "$T/tail") in "echo 'PASS: $2'"|"echo \"PASS: $2\"") ;;
    *) echo "its last line is not echo 'PASS: $2'" ;; esac
}

# The mutants: a script that keeps every rule, and one copy of it for each way of breaking one.
cat >"$T/good-test.sh" <<'EOF'
#!/bin/sh
set -eu
T=$(mktemp -d "${TMPDIR:-/tmp}/runs-to-end-probe.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
[ -d "$T" ]
passed=1
echo 'PASS: good-test.sh'
EOF
mutant() {  # NAME SED: good-test.sh, edited by SED, as NAME
  sed "$2" "$T/good-test.sh" >"$T/$1"
}
mutant drop-test.sh "s/^trap .*/trap 'rm -rf \"\$T\"' EXIT/"
mutant keep-only-test.sh "s/^trap .*/trap 'rc=\$?; rm -rf \"\$T\"; exit \$rc' EXIT/"
mutant nopass-test.sh '$d'
mutant othername-test.sh 's/good-test/other-test/'
mutant nosentinel-test.sh '/^passed=1$/d'
mutant late-test.sh '/^passed=$/d; /^\[ -d/a\
passed='
mutant dquote-test.sh "s/^trap .*/trap \"rc=\$?; rm -rf \$T; exit \$rc\" EXIT/"
mutant multiline-test.sh "s/; \[ \"\$rc\" -ne 0 \].*/; if :; then\\
  :; fi' EXIT INT TERM/"
[ -z "$(problems "$T/good-test.sh" good-test.sh test)" ] && ok "the rule-keeping script breaks no rule" ||
  bad "the rule-keeping script breaks: $(problems "$T/good-test.sh" good-test.sh test)"
caught() {  # FILE KIND WANT: the sweep says WANT of FILE
  problems "$T/$1" "$1" "$2" >"$T/said"
  grep -qF "$3" "$T/said" && ok "the sweep catches $1: $3" || bad "the sweep misses $1 ($3); it said: $(cat "$T/said")"
}
caught drop-test.sh test 'does not start rc=$?'
caught keep-only-test.sh test 'does not end with the sentinel'
caught nopass-test.sh test "its last line is not echo 'PASS: nopass-test.sh'"
caught othername-test.sh test "its last line is not echo 'PASS: othername-test.sh'"
caught nosentinel-test.sh test 'its next-to-last line is not passed=1'
caught late-test.sh test 'no passed= before its first trap'
caught dquote-test.sh test 'an EXIT trap not in single quotes'
caught multiline-test.sh test 'does not end with the sentinel'
caught drop-test.sh helper 'does not start rc=$?'
mutant helper.sh "s/^trap .*/trap 'rc=\$?; rm -rf \"\$T\"; exit \$rc' EXIT/; /^passed/d; \$d"
[ -z "$(problems "$T/helper.sh" helper.sh helper)" ] && ok "a helper whose trap keeps the status needs no PASS line" ||
  bad "a helper whose trap keeps the status breaks: $(problems "$T/helper.sh" helper.sh helper)"

# The enumeration: what CTESTFILE runs from tests/ (the launchers aside), and every tests/**/*test.sh.
SRC=$(sed -n 's/^# Source directory: //p' "$CTESTFILE")
[ -n "$SRC" ] || bad "$CTESTFILE names no source directory"
grep '^add_test(' "$CTESTFILE" | grep -oE '"[^"]*\.sh"' | tr -d '"' | while IFS= read -r p; do
  case $p in "$SRC"/tests/lib/exec-arch.sh|"$SRC"/tests/lib/leaves-no-tmp.sh) ;; "$SRC"/tests/*) echo "${p#"$SRC"/}" ;; esac
done | LC_ALL=C sort -u >"$T/registered"
for want in tests/objc/objc-classification-test.sh tests/characterize.sh tests/runs_to_end_test.sh tests/xcode/plist_test.sh; do
  grep -qx "$want" "$T/registered" && ok "the parse finds $want" || bad "the parse of $CTESTFILE misses $want"
done
grep -qx tests/lib/toolchain.sh "$T/registered" && bad "the parse takes a script ctest only sources, tests/lib/toolchain.sh" ||
  ok "the parse leaves out tests/lib/toolchain.sh, which ctest only sources"
(cd "$ROOT" && find tests -name '*test.sh' -type f; cat "$T/registered") | LC_ALL=C sort -u >"$T/tests"
(cd "$ROOT" && find tests -name '*.sh' -type f) | LC_ALL=C sort | LC_ALL=C comm -23 - "$T/tests" >"$T/helpers"
n=$(wc -l <"$T/tests" | tr -d ' ') h=$(wc -l <"$T/helpers" | tr -d ' ')
[ "$n" -ge 90 ] && ok "$n test scripts, $h other scripts" || bad "only $n test scripts found"

while IFS= read -r f; do
  [ -f "$ROOT/$f" ] || { bad "$f: registered, but not in the checkout"; continue; }
  problems "$ROOT/$f" "${f##*/}" test >"$T/p"
  [ -s "$T/p" ] && while IFS= read -r l; do bad "$f: $l"; done <"$T/p"
done <"$T/tests"
while IFS= read -r f; do
  problems "$ROOT/$f" "${f##*/}" helper >"$T/p"
  [ -s "$T/p" ] && while IFS= read -r l; do bad "$f: $l"; done <"$T/p"
done <"$T/helpers"
[ "$fails" -eq 0 ] && ok "every test script runs to its PASS line, and every EXIT trap keeps its status"

# The trap at work: under each shell, a run that stops early fails, whether by an unbound variable or an early exit 0.
shells=/bin/sh
for b in /bin/bash $(command -v bash 2>/dev/null); do
  [ -x "$b" ] && case " $shells " in *" $b "*) ;; *) shells="$shells $b" ;; esac
done
mutant unbound-test.sh 's/^\[ -d "\$T" \]$/: "$no_such_variable"/'
mutant early-test.sh 's/^\[ -d "\$T" \]$/exit 0/'
mutant fail-test.sh 's/^\[ -d "\$T" \]$/false/'
mutant skip-test.sh 's/^\[ -d "\$T" \]$/exit 77/'
sed "s/^trap .*/trap 'rm -rf \"\$T\"' EXIT/" "$T/unbound-test.sh" >"$T/old-unbound-test.sh"
for sh in $shells; do
  rc=0; "$sh" "$T/good-test.sh" >"$T/out" 2>&1 || rc=$?
  [ "$rc" = 0 ] && [ "$(tail -1 "$T/out")" = 'PASS: good-test.sh' ] && ok "$sh: a run to the end passes, its last line PASS" ||
    bad "$sh: a run to the end exits $rc: $(cat "$T/out")"
  # platform: an unbound variable's own status is the shell's (dash exits 2, bash 1); any failure but 77 will do.
  for m in unbound:failure early:1 fail:1 skip:77; do
    rc=0; "$sh" "$T/${m%:*}-test.sh" >"$T/out" 2>&1 || rc=$?
    want=${m#*:}
    case $want in failure) case $rc in 0|77) got=no ;; *) got=yes ;; esac ;; *) [ "$rc" = "$want" ] && got=yes || got=no ;; esac
    [ "$got" = yes ] && ! grep -q PASS "$T/out" && ok "$sh: ${m%:*} exits $rc, with no PASS line" ||
      bad "$sh: ${m%:*} exits $rc, not $want: $(cat "$T/out")"
  done
  case $("$sh" -c 'echo "${BASH_VERSION:-}"') in
    3.2*) rc=0; "$sh" "$T/old-unbound-test.sh" >/dev/null 2>&1 || rc=$?
      [ "$rc" = 0 ] && ok "$sh: the control, an unbound variable through the old trap, exits 0 on bash 3.2" ||
        bad "$sh: the control, an unbound variable through the old trap, exits $rc: bash 3.2 no longer needs the sentinel" ;;
  esac
done

[ "$fails" -eq 0 ] || { echo "runs_to_end_test: $fails failure(s)"; exit 1; }
passed=1
echo 'PASS: runs_to_end_test.sh'
