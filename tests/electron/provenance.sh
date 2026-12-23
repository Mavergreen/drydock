#!/bin/sh
# platform: host-agnostic
set -eu
export GIT_NO_REPLACE_OBJECTS=1
cd "$(dirname "$0")/../.."
base=d991a20f903154f08a7ab7c62d6e1e34e3f6259b
merge=0398da60e502e5a054a0893645eba29d8f90ea36
pin=50646792971a554743669c2276d9c23ee8758b52
initial=a8c8bfc4359d3e0cdc9b4286b57ab7989351eee1
prefix=electron/upstream

fail() { echo "provenance: $*" >&2; exit 1; }
test "$(sed -n 's/^DIGEST=//p' components/electron-converter/version)" = "$pin" ||
    fail "components/electron-converter/version DIGEST is not the pin $pin"
git cat-file -e "$pin^{commit}" 2>/dev/null ||
    fail "missing prerequisite: full clone containing upstream commit $pin"
case $#:${1-} in
    0:) tip=HEAD ;;
    1:--index) tip=$(git write-tree) ;;
    *) fail 'usage: sh tests/electron/provenance.sh [--index]' ;;
esac

tree=$(git rev-parse "$pin^{tree}")
test "$(git show -s --format=%P "$merge")" = "$base $pin" || fail 'import parents'
test "$(git rev-parse "$merge:$prefix")" = "$tree" || fail 'import subtree'
git merge-base --is-ancestor "$initial" "$merge" || fail 'initial commit ancestry'
git merge-base --is-ancestor "$merge" HEAD || fail 'import ancestry of HEAD'
test "$(git rev-parse "$merge:$prefix/LICENSE")" = "$(git rev-parse "$pin:LICENSE")" ||
    fail 'imported license'
git diff --exit-code "$base" "$merge" -- . ":(exclude)$prefix/**" || fail 'changes outside import'

work=$(mktemp -d "${TMPDIR:-/tmp}/electron-provenance.XXXXXX")
work=$(cd "$work" && pwd -P)
trap 'rc=$?; rm -rf "$work"; exit $rc' EXIT
trap 'exit 1' HUP INT TERM

git ls-tree -r "$pin" -- .gitignore LICENSE README.md docs bin src tools > "$work/expected"
git ls-tree -r "$tip:$prefix" > "$work/actual"
diff -u "$work/expected" "$work/actual" || fail 'retained paths, modes or blobs differ from the upstream pin'

dest="$work/complete reference"
exporter=tests/electron/export-reference.sh
git clone -q --bare --shared . "$work/replaced.git"
git --git-dir="$work/replaced.git" replace "$pin" "$initial"
(
    unset GIT_NO_REPLACE_OBJECTS
    export GIT_DIR="$work/replaced.git"
    exec sh "$exporter" "$dest"
) || fail 'reference export with a local replacement'
test -x "$dest/bin/electron-convert" && test -x "$dest/tests/run.sh" ||
    fail 'reference is missing an executable from one side of the split'
test "$(git hash-object --no-filters "$dest/.gitignore")" = "$(git rev-parse "$pin:.gitignore")" ||
    fail 'reference is missing the pinned dotfile'
printf 'sentinel\000preserve\n' > "$work/marker"
cp "$work/marker" "$dest/marker"
if sh "$exporter" "$dest"; then fail 'accepted existing directory'; fi
cmp "$work/marker" "$dest/marker" || fail 'existing file changed'
ln -s "$dest" "$work/link"
if sh "$exporter" "$work/link"; then fail 'accepted symlink to directory'; fi
cmp "$work/marker" "$dest/marker" || fail 'symlink target changed'
ln -s "$work/absent" "$work/dangling"
if sh "$exporter" "$work/dangling"; then fail 'accepted dangling symlink'; fi
test -L "$work/dangling" && test ! -e "$work/absent" || fail 'dangling symlink changed'
echo 'provenance: import, retained paths and reference export verified'
