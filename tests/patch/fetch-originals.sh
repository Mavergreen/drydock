#!/bin/sh
# platform: host-agnostic -- runs on Linux, a modern Mac and 10.9; POSIX sh, no python3
#   usage: fetch-originals.sh OUTDIR
#          Fetches the pinned Apple packages in apple-packages.txt, then unpacks each target in originals.txt
#          from its package's Payload into OUTDIR (OUTDIR/System/..., OUTDIR/usr/lib/...), and checks every
#          file's SHA-256 against originals.txt. Nothing is installed and nothing is written outside OUTDIR
#          and the cache, ${DRYDOCK_PATCH_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/drydock/patch-originals}/pkgs/SHA256/NAME.pkg.
#          Exit 0 done; 1 an extracted file's hash is not the one pinned; 2 a package could not be fetched or
#          read, or a usage error. A failed URL says "stop and ask" and tries no other source.
#          Apple's bytes are never committed. Reading is only ever pkg_read.sh payload: no pkgutil, xar or
#          bsdtar fallback, so one reader decides what these packages contain on every host.
#          A package inside a disk image (URL longboat-media:VERSION:DMG-SHA256:PATH) is not fetched: it is taken out
#          by hand, `longboat media fetch VERSION`, then hdiutil, into the cache path above, where its SHA-256 is
#          checked; without it there, the script stops (2) saying so.
#          These packages' Bom and PackageInfo are bzip2 xar entries and their Payloads bzip2 cpio, so reading
#          them takes shipyard v1.0.1269 or later, whose pkg_read.sh runs stevedore 20261225.1 or later
#          (`stevedore decompress`); an older pkg_read.sh fails, and the script stops (2) saying so.
set -eu
LC_ALL=C; export LC_ALL
HERE="$(cd "$(dirname "$0")" && pwd)"
[ $# -eq 1 ] && [ -n "$1" ] || { echo "usage: fetch-originals.sh OUTDIR" >&2; exit 2; }
OUT=$1
. "$HERE/../../build/msc.sh" || exit 2
. "$SHIPYARD_SCRIPTS/mavericks_fetch.sh"
CACHE="${DRYDOCK_PATCH_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/drydock/patch-originals}"
if command -v shasum >/dev/null 2>&1; then hash256() { shasum -a 256 "$1" | cut -c1-64; }
elif command -v sha256sum >/dev/null 2>&1; then hash256() { sha256sum "$1" | cut -c1-64; }
else echo "fetch-originals: no SHA-256 tool (shasum or sha256sum)" >&2; exit 2; fi
mkdir -p "$OUT" || exit 2
# A stale file from an earlier run could pass the hash check for a file this run failed to extract.
[ -z "$(ls -A "$OUT")" ] || { echo "fetch-originals: $OUT is not empty; give it a fresh directory" >&2; exit 2; }
OUT="$(cd "$OUT" && pwd)"

# Fetch and check every package that originals.txt names, once.
pkgs="$(grep -v '^#' "$HERE/originals.txt" | awk 'NF { print $2 }' | sort -u)"
for name in $pkgs; do
  set -- $(awk -v n="$name" '$1 == n { print $2, $3, $4 }' "$HERE/apple-packages.txt")
  [ $# -eq 3 ] || { echo "fetch-originals: $name is not (once) in apple-packages.txt" >&2; exit 2; }
  url=$1; sha=$2; signer=$3
  dir="$CACHE/pkgs/$sha"
  case "$url" in longboat-media:*)
    [ "$signer" = pinned-by-hand ] || { echo "fetch-originals: $name: a pkg from inside a disk image must be pinned-by-hand, not $signer" >&2; exit 2; }
    rest=${url#longboat-media:}; ver=${rest%%:*}; rest=${rest#*:}; dmg=${rest%%:*}; path=${rest#*:}
    if [ ! -f "$dir/$name.pkg" ] || [ "$(hash256 "$dir/$name.pkg")" != "$sha" ]; then
      echo "fetch-originals: $name.pkg is $path inside the disk image that \`longboat media fetch $ver\` downloads (sha256 $dmg); this script does not open images" >&2
      echo "fetch-originals: by hand: longboat media fetch $ver, then hdiutil attach -readonly the image, mkdir -p \"$dir\", and copy $path to $dir/$name.pkg (sha256 $sha)" >&2
      exit 2
    fi
    continue ;;
  esac
  if ! shipyard_fetch_verified "$url" "$sha" "$dir" "$name.pkg"; then
    echo "fetch-originals: could not fetch $name from $url: ${shipyard_fetch_why:-checksum mismatch}" >&2
    echo "fetch-originals: stop and ask; no other source is tried" >&2
    exit 2
  fi
  # platform: Apple signs these two pkgs as "Software Update", a chain verify-apple-pkg.sh refuses (it pins the
  #           Developer ID CA), so they are pinned by SHA-256 alone, with pkgutil --check-signature's transcript
  #           in the commit that added them. It retires when verify-apple-pkg.sh accepts the Apple Software
  #           Update Certification Authority.
  if [ "$signer" != pinned-by-hand ]; then
    sh "$SHIPYARD_SCRIPTS/verify-apple-pkg.sh" "$dir/$name.pkg" "$signer" >&2 || {
      echo "fetch-originals: $name.pkg is not signed by $signer" >&2; exit 2; }
  fi
done

# One Payload pass per component, for all of its targets.
combos="$(grep -v '^#' "$HERE/originals.txt" | awk 'NF { print $2, $3 }' | sort -u)"
echo "$combos" | while read -r name comp; do
  sha="$(awk -v n="$name" '$1 == n { print $3 }' "$HERE/apple-packages.txt")"
  set -- "$SHIPYARD_SCRIPTS/pkg_read.sh" payload "$CACHE/pkgs/$sha/$name.pkg" "$comp" "$OUT"
  for t in $(awk -v n="$name" -v c="$comp" '$2 == n && $3 == c { print $1 }' "$HERE/originals.txt"); do
    set -- "$@" ".$t"
  done
  sh "$@" || {
    echo "fetch-originals: pkg_read.sh could not read $CACHE/pkgs/$sha/$name.pkg (see above); Apple's bzip2 pkgs need shipyard v1.0.1269 or later (stevedore 20261225.1 or later)" >&2
    exit 2; }
done || exit 2

# Every extracted file must be the pinned one, a regular file, not a link.
grep -v '^#' "$HERE/originals.txt" | while read -r t name comp want; do
  f="$OUT$t"
  if [ -L "$f" ] || [ ! -f "$f" ]; then echo "fetch-originals: $t was not extracted as a regular file" >&2; exit 1; fi
  got="$(hash256 "$f")"
  [ "$got" = "$want" ] || { echo "fetch-originals: $t is sha256 $got, not the pinned $want" >&2; exit 1; }
done || exit 1
echo "fetch-originals: $(grep -vc '^#' "$HERE/originals.txt") originals verified in $OUT"
