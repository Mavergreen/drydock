#!/bin/sh
# platform: host-agnostic -- mandoc on the committed pages; skips (77) where no mandoc is found
# tests/manpage_lint_test.sh -- every page in man/ lints clean under mandoc -T lint -W warning:
# any warning or error is a failure. Every page is linted before the test fails, so one run names
# them all. MANDOC names the binary; else the family product's, else the one on PATH.
#
#   sh tests/manpage_lint_test.sh [MANDIR]
set -eu
passed=
T=
trap 'rc=$?; [ -z "$T" ] || rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
if [ -z "${MANDOC:-}" ]; then
  if [ -x /usr/local/mavergreen/mandoc/bin/mandoc ]; then MANDOC=/usr/local/mavergreen/mandoc/bin/mandoc
  else MANDOC=$(command -v mandoc 2>/dev/null) || { echo "SKIP manpage_lint: no mandoc"; exit 77; }
  fi
fi
here=$(cd "$(dirname "$0")" && pwd)
dir=${1:-$here/../man}
T=$(mktemp -d "${TMPDIR:-/tmp}/manpage_lint.XXXXXX")

# A page with an unknown macro must fail, or a clean result proves nothing.
printf '.TH BAD 1 2026-01-01\n.SH NAME\nbad \\- a page\n.SH DESCRIPTION\n.BOGUS\n' >"$T/bad.1"
if "$MANDOC" -T lint -W warning "$T/bad.1" >"$T/bad.out" 2>&1 || [ ! -s "$T/bad.out" ]; then
  cat "$T/bad.out"; echo "FAIL: $MANDOC passes a page with an unknown macro"; exit 1
fi

n=0 bad=0
for page in drydock-codesign drydock-electron drydock-macho-rewrite drydock-objc drydock-patch drydock-resources drydock-verdict drydock-xcode; do
  f=$dir/$page.1
  [ -f "$f" ] || { echo "FAIL: no $f"; bad=$((bad+1)); continue; }
  if out=$("$MANDOC" -T lint -W warning "$f" 2>&1) && [ -z "$out" ]; then
    n=$((n+1))
  else
    echo "$out"; echo "FAIL: mandoc warns about $f"; bad=$((bad+1))
  fi
done
[ "$bad" -eq 0 ] || exit 1
echo "ok: $n pages lint clean under $MANDOC"
passed=1
echo 'PASS: manpage_lint_test.sh'
