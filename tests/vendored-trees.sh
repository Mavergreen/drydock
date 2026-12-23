#!/bin/sh
# platform: host-agnostic
set -eu
cd "$(dirname "$0")/.."
fail=0
bad() { echo "FAIL: $*"; fail=1; }
passed=
D="$(mktemp -d "${TMPDIR:-/tmp}/vendored-trees.XXXXXX")"
trap 'rc=$?; rm -rf "${D:?}"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM

n=0
for pin in components/*/version; do
  grep -q '^TREE_SHA256=' "$pin" || continue
  name="$(basename "$(dirname "$pin")")"
  V="vendor/$name"
  [ "$name" != electron-converter ] || V=electron/upstream
  n=$((n + 1))
  want="$(sed -n 's/^TREE_SHA256=//p' "$pin")"
  [ -d "$V" ] || { bad "$V does not exist"; continue; }
  got="$(sh scripts/vendored-tree-hash.sh "$V")"
  [ "$got" = "$want" ] || bad "$V hashes to $got, TREE_SHA256 is $want: refresh it only with sh scripts/update-vendored.sh $name"
  first="$(find "$V" -type f | LC_ALL=C sort | head -1)"; first="${first#"$V"/}"
  rm -rf "$D/copy"
  cp -R "$V" "$D/copy"
  printf 'x' >> "$D/copy/$first"
  [ "$(sh scripts/vendored-tree-hash.sh "$D/copy")" != "$want" ] || bad "a changed byte in $first did not change the hash"
done
[ "$n" -ge 3 ] || bad "found $n pinned vendored trees, expected at least puff, utf8proc and electron-converter"

[ -z "$(find vendor electron/upstream ! -type f ! -type d -print | head -1)" ] || bad "vendor/ or electron/upstream holds a symlink or special file"
if command -v git >/dev/null 2>&1 && git rev-parse --git-dir >/dev/null 2>&1; then
  ignored="$(find vendor electron/upstream -print | git check-ignore --stdin | head -3 || :)"
  [ -z "$ignored" ] || bad "vendored trees hold ignored paths: $ignored"
fi

[ "$fail" = 0 ] || exit 1
passed=1
echo 'PASS: vendored-trees.sh'
