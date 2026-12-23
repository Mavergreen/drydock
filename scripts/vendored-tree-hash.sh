#!/bin/sh
# platform: host-agnostic
set -eu
[ $# -eq 1 ] && [ -d "$1" ] || { echo "usage: sh scripts/vendored-tree-hash.sh DIR -- prints the SHA-256 of DIR's sorted 'sha256  relpath' lines, one per regular file" >&2; exit 2; }
# platform: LC_ALL=C makes the sort the same on every host; shasum is on 10.9 (perl) and on Linux
cd "$1"
find . -type f -exec shasum -a 256 {} + | sed 's|^\([0-9a-f]*\)  \./|\1  |' | LC_ALL=C sort -k2 | shasum -a 256 | cut -c1-64
