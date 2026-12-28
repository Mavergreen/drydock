#!/bin/sh
# platform: macOS-only -- 13F1911 guest, before deps/install.sh.
# Exercise the two delivered consumers on disposable copies of the guest's
# own files. Only the test harness uses stock system utilities.
set -eu
V=${1:?version}
installed=${2:?installed drydock-patch}
intel=${3:?Intel tool digest}
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH
fail() { echo "FAIL: $*" >&2; exit 1; }
[ "$(sw_vers -buildVersion)" = 13F1911 ] || fail 'expected Mavericks 13F1911'
[ "$(id -u)" != 0 ] || fail 'run the test as the ordinary guest user'
[ "$installed" = /usr/local/mavergreen/drydock/bin/drydock-patch ] || fail 'unexpected install location'
repo=$(pwd -P)
T=$(mktemp -d /private/tmp/drydock-guest.XXXXXX)
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
trap 'exit 1' HUP INT TERM
pkgutil --pkgs >"$T/receipts"
[ -s "$T/receipts" ] || fail 'no package receipts'
# A stale receipt also makes the image unsuitable as a clean baseline.
if grep -Ei '^com\.apple\.(pkg\.)?(CLTools|DeveloperTools|Xcode|CommandLineTools)' "$T/receipts"; then
  fail 'developer tool receipt found'
fi
for d in /Applications/Xcode*.app /Library/Developer/CommandLineTools /Developer /usr/local/mavergreen/clang22; do
  [ ! -d "$d" ] || fail "developer tools found at $d"
done
if selected=$(xcode-select -p 2>/dev/null) && [ -d "$selected" ]; then
  fail "selected developer directory $selected"
fi
echo '13F1911 before bootstrap: no Xcode or command line tools found'
shasum -a 256 "$T/receipts" "$installed" "dist/drydock-$V.pkg" "dist/drydock-$V-macos-universal.tar.gz"
tar -xzf "dist/drydock-$V-macos-universal.tar.gz" -C "$T"
archive="$T/drydock-$V/bin/drydock-patch"
# Shipyard's slim-host rule permits either the universal binary or its
# original x86_64 slice. No lipo or developer stub is needed in the guest.
if ! cmp -s "$archive" "$installed"; then
  got=$(shasum -a 256 "$installed")
  [ "${got%% *}" = "$intel" ] || fail 'installed tool matches neither the archive nor the Intel build'
  echo 'Installed executable matches the Intel build'
fi

# Keep the manifest list free of whitespace even if the checkout path has
# spaces. Equivalence checks the base digests before staging any originals.
cp -R tests/patch/manifests "$T/manifests"
cd "$T"
mkdir scratch home
for tool in "$archive" "$installed"; do
  echo "Checking $tool offline"
  /usr/bin/env -i PATH="$PATH" HOME="$T/home" TMPDIR="$T/scratch" LC_ALL=C \
    DRYDOCK_PATCH_CONSUMER="$tool" DRYDOCK_PATCH="$repo/tests/lib/patch-offline.sh" \
    DRYDOCK_PATCH_ORIGINALS=/ DRYDOCK_PATCH_REQUIRE_ORIGINALS=1 MANIFEST_DIR="$T/manifests" \
    /bin/sh "$repo/tests/patch_equivalence_test.sh" 3>&1 || fail "$tool did not complete"
done
passed=1
echo 'PASS: both delivered tools restored the staged originals before bootstrap'
