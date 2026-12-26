#!/bin/sh
# platform: host-agnostic -- stubs hdiutil, mount and uname; mounts nothing
# spec: scripts/objc-reference-set.sh header -- overlay leaves nothing at or beside NEW_DIR when it fails, and in its own
#       temporary only a disk image that is still mounted.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
. "$ROOT/build/msc.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-overlay-cleanup-test.XXXXXX")
T=$(CDPATH= cd -P -- "$T" && pwd -P)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: $case: $*" >&2; [ ! -f "$T/err" ] || tail -5 "$T/err" >&2; exit 1; }
. "$HERE/lib/objc_staged_scripts.sh"
REFSET="$(stage_objc_scripts "$T/staged")/objc-reference-set.sh"
rm "$T/staged/components" "$T/staged/tests/data"
mkdir "$T/staged/components" "$T/staged/components/fixture" "$T/staged/tests/data" "$T/bin" "$T/cache" "$T/out"
: >"$T/staged/tests/data/verdict-inputs.tsv"
printf 'Fixture-{VERSION}.dmg\tfile:///nowhere/{VERSION}.dmg\tfixture\n' >"$T/staged/tests/data/component-inputs.tsv"
echo image >"$T/cache/Fixture-1.0.dmg"
printf 'VERSION=1.0\nSHA256=%s\n' "$(shasum -a 256 "$T/cache/Fixture-1.0.dmg" | cut -c1-64)" >"$T/staged/components/fixture/version"
cat >"$T/fixture.recipe" <<'EOF'
name fixture-1.0
input Fixture-1.0.dmg
package First.pkg
image /usr/lib/libfixture.dylib
headers System/Library/Frameworks/Fixture.framework
parse-sdk-arch arm64
parse-target x86_64-apple-macos10.9
EOF
stub() { { echo '#!/bin/sh'; cat; } >"$T/bin/$1"; chmod +x "$T/bin/$1"; }
echo 'echo Darwin' | stub uname
# As mount(8) says it on 10.9; $T/mounted holds the mount point of what is mounted.
stub mount <<EOF
echo '/dev/disk1 on / (hfs, local, journaled)'
[ ! -f "$T/mounted" ] || echo "/dev/disk9 on \$(cat "$T/mounted") (hfs, local, nodev, nosuid, read-only)"
EOF
# generate: rc, $T/err and $tmp, its TMPDIR, of an overlay made with the stubs.
generate() {
  rc=0 tmp="$T/tmp-$case"
  mkdir "$tmp"
  PATH="$T/bin:$PATH" TMPDIR="$tmp" DRYDOCK_INPUT_CACHE="$T/cache" DRYDOCK_OBJC=/bin/sh sh "$REFSET" overlay --recipe "$T/fixture.recipe" \
    --clang-prefix "$T" --references "$ROOT/reference/objc" --output "$T/out/fixture-1.0" 2>"$T/err" || rc=$?
  [ "$rc" = 4 ] || fail "exit $rc, want 4"
  [ -f "$T/attached" ] || fail 'it did not get to the disk image'
  rm "$T/attached"
  [ -z "$(ls -A "$T/out")" ] || fail "it left $(ls -A "$T/out") beside the overlay"
}

case=interrupted_attach
stub hdiutil <<EOF
[ "\$1" = attach ] || exit 1
: >"$T/attached"
kill -TERM \$PPID
exit 1
EOF
generate
[ -z "$(ls -A "$tmp")" ] || fail "it left $(ls -A "$tmp")"
! grep -F 'cannot detach' "$T/err" >/dev/null || fail 'it says that it cannot detach what is not mounted'
echo "PASS: $case"

case=detached
stub hdiutil <<EOF
if [ "\$1" = detach ]; then rm "$T/mounted"; exit; fi
: >"$T/attached"
while [ "\$1" != -mountpoint ]; do shift; done
echo "\$2" >"$T/mounted"
EOF
generate
grep -F 'does not hold one installer package' "$T/err" >/dev/null || fail 'it failed for another reason'
[ ! -f "$T/mounted" ] && [ -z "$(ls -A "$tmp")" ] || fail "it left $(ls -A "$tmp")"
echo "PASS: $case"

case=failed_detach
stub hdiutil <<EOF
[ "\$1" = attach ] || exit 1
: >"$T/attached"
while [ "\$1" != -mountpoint ]; do shift; done
echo "\$2" >"$T/mounted"
echo volume >"\$2/on-the-volume"
EOF
generate
grep -F "cannot detach $(cat "$T/mounted")" "$T/err" >/dev/null || fail 'it does not say what it cannot detach'
[ "$(ls -A "$tmp"/objc-overlay.*)" = mnt ] || fail "its temporary holds $(ls -A "$tmp"/objc-overlay.*)"
[ -f "$tmp"/objc-overlay.*/mnt/on-the-volume ] || fail 'it removed what is on the volume'
echo "PASS: $case"

passed=1
echo 'PASS: objc-overlay-cleanup-test.sh'
