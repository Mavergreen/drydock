#!/bin/sh
# platform: host-agnostic
set -eu
SELF="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$SELF/.." && pwd)"
usage() { echo "usage: sh scripts/update-vendored.sh puff|utf8proc -- fetches REPO's DIGEST from components/NAME/version, replaces vendor/NAME whole with the listed files of that commit and writes TREE_SHA256 into the pin file. Needs git and the network: a maintainer runs it" >&2; exit 2; }
[ $# -eq 1 ] || usage
name="$1"
# platform: the files each tree keeps, as 'path-in-repo' lines; the vendored tree is these files, byte for byte
case "$name" in
  puff) files="contrib/puff/puff.c contrib/puff/puff.h" ;;
  utf8proc) files="utf8proc.c utf8proc.h utf8proc_data.c LICENSE.md" ;;
  *) usage ;;
esac
PINFILE="$ROOT/components/$name/version"
pin() { sed -n "s/^$1=//p" "$PINFILE"; }
repo="$(pin REPO)"
digest="$(pin DIGEST)"
[ -n "$repo" ] && [ -n "$digest" ] || { echo "update-vendored: $PINFILE needs REPO and DIGEST" >&2; exit 1; }
DEST="$ROOT/vendor/$name"
mkdir -p "$ROOT/vendor"
T="$(mktemp -d "$ROOT/vendor/.update-vendored.XXXXXX")"
trap 'rm -rf "${T:?}"' EXIT
git init -q "$T/git"
git -C "$T/git" fetch -q --depth 1 "$repo" "$digest"
[ "$(git -C "$T/git" rev-parse FETCH_HEAD^{commit})" = "$digest" ] || { echo "update-vendored: $repo did not give commit $digest" >&2; exit 1; }
mkdir "$T/src"
for f in $files; do
  git -C "$T/git" cat-file blob "FETCH_HEAD:$f" > "$T/src/$(basename "$f")"
done
tree="$(sh "$SELF/vendored-tree-hash.sh" "$T/src")"
if [ -e "$DEST" ]; then mv "$DEST" "$T/old"; fi
mv "$T/src" "$DEST"
awk -v v="$tree" 'index($0, "TREE_SHA256=") == 1 { $0 = "TREE_SHA256=" v; seen = 1 } { print } END { if (!seen) print "TREE_SHA256=" v }' "$PINFILE" > "$T/version"
cat "$T/version" > "$PINFILE"
echo "update-vendored: vendor/$name at $digest, TREE_SHA256=$tree" >&2
