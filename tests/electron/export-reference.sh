#!/bin/sh
# platform: host-agnostic
# Reconstruct the test oracle from Git objects into a new directory.
set -eu
export GIT_NO_REPLACE_OBJECTS=1
fail() { echo "export-reference: $*" >&2; exit 1; }
[ "$#" -eq 1 ] || fail 'usage: sh tests/electron/export-reference.sh /new/directory'
dest=$1
case $dest in /*) ;; *) fail 'destination must be absolute' ;; esac
cd "$(dirname "$0")/../.."
pin=50646792971a554743669c2276d9c23ee8758b52
git cat-file -e "$pin^{commit}" 2>/dev/null ||
    fail "missing prerequisite: full clone containing upstream commit $pin"
expected=b551fbd385b2310ad07b936ff70ae5640b9bec59

umask 077
work=$(mktemp -d "${TMPDIR:-/tmp}/electron-export.XXXXXX")
work=$(cd "$work" && pwd -P)
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM
# mkdir without -p also refuses an existing directory and a dangling symlink.
mkdir "$dest" || fail "cannot create new directory $dest"
git -c tar.umask=0022 archive --format=tar "$pin" > "$work/reference.tar"
tar -xpf "$work/reference.tar" -C "$dest"

# Index the extracted bytes and executable bits without using the caller's
# index, clean filters, ignore rules, or filesystem mode configuration.
cd "$dest"
unset GIT_DIR GIT_COMMON_DIR GIT_WORK_TREE GIT_OBJECT_DIRECTORY GIT_ALTERNATE_OBJECT_DIRECTORIES
export HOME="$work" XDG_CONFIG_HOME="$work" GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
export GIT_ATTR_NOSYSTEM=1 GIT_INDEX_FILE="$work/index"
git init -q --bare --template= "$work/check.git"
export GIT_DIR="$work/check.git" GIT_WORK_TREE="$dest"
git -c core.filemode=true add --force -- .
actual=$(git write-tree)
[ "$actual" = "$expected" ] || fail "expected tree $expected, exported $actual"
echo "export-reference: verified $expected"
