#!/bin/sh
# platform: host-agnostic -- groff on the committed pages; skips (77) where groff is absent
# tests/manpage_lint_test.sh -- every page in man/ lints clean under groff's
# warnings: any warning is a failure.
#
#   sh tests/manpage_lint_test.sh [MANDIR]
set -eu
passed=
trap 'rc=$?; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
command -v groff >/dev/null 2>&1 || { echo "SKIP manpage_lint: no groff"; exit 77; }
here=$(cd "$(dirname "$0")" && pwd)
dir=${1:-$here/../man}
n=0
for page in drydock-macho-rewrite drydock-objc drydock-resources; do
  f=$dir/$page.1
  [ -f "$f" ] || { echo "FAIL: no $f"; exit 1; }
  out=$(groff -man -ww -z "$f" 2>&1) || { echo "$out"; echo "FAIL: groff failed on $f"; exit 1; }
  [ -z "$out" ] || { echo "$out"; echo "FAIL: groff warns about $f"; exit 1; }
  n=$((n+1))
done
echo "ok: $n pages lint clean"
passed=1
echo 'PASS: manpage_lint_test.sh'
