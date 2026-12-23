#!/bin/sh
# platform: host-agnostic
set -eu
SELF="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$SELF/.." && pwd)"
usage() { echo "usage: sh scripts/update-vendored.sh puff|utf8proc|electron-converter -- fetches REPO's DIGEST from components/NAME/version, replaces vendor/NAME (electron/upstream for electron-converter) whole with the listed files of that commit and writes TREE_SHA256 into the pin file. Needs git and the network: a maintainer runs it" >&2; exit 2; }
[ $# -eq 1 ] || usage
name="$1"
# platform: the files each tree keeps, as 'path-in-repo' lines; the vendored tree is these files, byte for byte
case "$name" in
  puff) files="contrib/puff/puff.c contrib/puff/puff.h" ;;
  utf8proc) files="utf8proc.c utf8proc.h utf8proc_data.c LICENSE.md" ;;
  # platform: electron-converter keeps whole paths, directories included: 'files' are git archive pathspecs and the tree keeps their layout
  electron-converter) files=".gitignore LICENSE README.md docs bin src tools"; keep=layout; dest=electron/upstream ;;
  *) usage ;;
esac
keep="${keep:-flat}"
dest="${dest:-vendor/$name}"
PINFILE="$ROOT/components/$name/version"
pin() { sed -n "s/^$1=//p" "$PINFILE"; }
repo="$(pin REPO)"
digest="$(pin DIGEST)"
[ -n "$repo" ] && [ -n "$digest" ] || { echo "update-vendored: $PINFILE needs REPO and DIGEST" >&2; exit 1; }
DEST="$ROOT/$dest"
mkdir -p "$(dirname "$DEST")"
T="$(mktemp -d "$(dirname "$DEST")/.update-vendored.XXXXXX")"
trap 'rm -rf "${T:?}"' EXIT
git init -q "$T/git"
# platform: a commit this repo already holds (the Electron-Converter import) is read from here, so the writer is checkable offline
if git -C "$ROOT" cat-file -e "$digest^{commit}" 2>/dev/null; then repo="file://$ROOT"; fi
git -C "$T/git" fetch -q --depth 1 "$repo" "$digest"
[ "$(git -C "$T/git" rev-parse FETCH_HEAD^{commit})" = "$digest" ] || { echo "update-vendored: $repo did not give commit $digest" >&2; exit 1; }
mkdir "$T/src"
if [ "$keep" = layout ]; then
  git -C "$T/git" -c tar.umask=0022 archive --format=tar FETCH_HEAD -- $files | tar -xf - -C "$T/src"
  [ -z "$(find "$T/src" ! -type f ! -type d -print | head -1)" ] || { echo "update-vendored: the commit holds a symlink or special file; a vendored tree is regular files only" >&2; exit 1; }
else
  for f in $files; do
    git -C "$T/git" cat-file blob "FETCH_HEAD:$f" > "$T/src/$(basename "$f")"
  done
fi
tree="$(sh "$SELF/vendored-tree-hash.sh" "$T/src")"
if [ -e "$DEST" ]; then mv "$DEST" "$T/old"; fi
mv "$T/src" "$DEST"
awk -v v="$tree" 'index($0, "TREE_SHA256=") == 1 { $0 = "TREE_SHA256=" v; seen = 1 } { print } END { if (!seen) print "TREE_SHA256=" v }' "$PINFILE" > "$T/version"
cat "$T/version" > "$PINFILE"
echo "update-vendored: $dest at $digest, TREE_SHA256=$tree" >&2
