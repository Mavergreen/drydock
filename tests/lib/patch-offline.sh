#!/bin/sh
# platform: macOS-only -- called by patch-before-toolchain.sh. File descriptor
# 3 carries metadata separately from the equivalence test's captured output.
set -eu
tool=${DRYDOCK_PATCH_CONSUMER:?}
[ "$1" = --root ] || exit 2
case $2 in "$TMPDIR"/patch-equiv.*/root) ;; *) exit 2 ;; esac

# Inspect individual round trips, including flags, ACLs and attribute names.
# Replacements can lose compression. The parent checks the file hashes.
if [ "$#" -eq 4 ]; then
  target=$(sed -n 's/^target //p' "$4")
  file=$2$target
  before=$(stat -f '%u:%g:%p' "$file")
  echo "$3 $target before" >&3
  ls -ldneO@ "$file" >&3
fi
/usr/bin/env -i HOME="$HOME" PATH=/usr/bin:/bin LC_ALL=C /usr/bin/sandbox-exec \
  -p '(version 1)(allow default)(deny network*)(deny process-fork)' "$tool" "$@" || exit $?
if [ "$#" -eq 4 ]; then
  after=$(stat -f '%u:%g:%p' "$file")
  echo "$3 $target after" >&3
  ls -ldneO@ "$file" >&3
  [ "$before" = "$after" ] || { echo "owner, group or mode changed for $target" >&2; exit 1; }
fi
