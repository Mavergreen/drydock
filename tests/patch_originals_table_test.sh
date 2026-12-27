#!/bin/sh
# platform: host-agnostic -- no network, no Apple bytes
#   usage: patch_originals_table_test.sh
#          tests/patch/apple-packages.txt and originals.txt are well formed, every manifest has exactly one
#          originals.txt row for its target, and that row's BASE-SHA256 is the manifest's `base`;
#          and no manifest leaves a stale signature
set -eu
passed=
trap 'rc=$?; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
P="$ROOT/tests/patch"
fail() { echo "FAIL: $1"; exit 1; }
# platform: bash (10.9's and macOS's sh) matches [a-f] by collation in a UTF-8 locale, so uppercase hex would pass.
LC_ALL=C; export LC_ALL
hex64() { case "$1" in *[!0-9a-f]*|'') return 1 ;; esac; [ "${#1}" -eq 64 ]; }

grep -v '^#' "$P/apple-packages.txt" | while read -r name url sha signer extra; do
  [ -n "$signer" ] && [ -z "$extra" ] || fail "apple-packages.txt: $name: want NAME URL SHA256 SIGNER"
  case "$url" in
    https://*"/$name.pkg") ;;
    # A pkg inside a disk image that `longboat media fetch VERSION` downloads: VERSION, the image's SHA-256, the path.
    longboat-media:*)
      rest=${url#longboat-media:}; ver=${rest%%:*}; rest=${rest#*:}; dmg=${rest%%:*}; path=${rest#*:}
      case "$ver" in ''|*[!0-9.]*) fail "apple-packages.txt: $name: longboat-media VERSION is not a version" ;; esac
      hex64 "$dmg" || fail "apple-packages.txt: $name: longboat-media image SHA-256 is not 64 lowercase hex"
      case "$path" in *:*|/*) fail "apple-packages.txt: $name: longboat-media PATH is not relative to the image" ;;
        "$name.pkg"|*"/$name.pkg") ;; *) fail "apple-packages.txt: $name: longboat-media PATH is not .../$name.pkg" ;; esac
      [ "$signer" = pinned-by-hand ] || fail "apple-packages.txt: $name: a pkg from inside an image is pinned-by-hand" ;;
    *) fail "apple-packages.txt: $name: URL is not an https .../$name.pkg or a longboat-media:VERSION:SHA256:.../$name.pkg" ;;
  esac
  hex64 "$sha" || fail "apple-packages.txt: $name: bad SHA-256"
done
[ $? -eq 0 ] || exit 1
[ "$(grep -v '^#' "$P/apple-packages.txt" | awk '{print $1}' | sort | uniq -d | wc -l)" -eq 0 ] || fail "apple-packages.txt: duplicate NAME"

grep -v '^#' "$P/originals.txt" | while read -r t name comp base extra; do
  [ -n "$base" ] && [ -z "$extra" ] || fail "originals.txt: $t: want TARGET PACKAGE COMPONENT-ID BASE-SHA256"
  case "$t" in /*) ;; *) fail "originals.txt: $t is not absolute" ;; esac
  hex64 "$base" || fail "originals.txt: $t: bad BASE-SHA256"
  [ "$(awk -v n="$name" '$1 == n' "$P/apple-packages.txt" | wc -l)" -eq 1 ] || fail "originals.txt: $t: package $name is not once in apple-packages.txt"
done
[ $? -eq 0 ] || exit 1
[ "$(grep -v '^#' "$P/originals.txt" | awk '{print $1}' | sort | uniq -d | wc -l)" -eq 0 ] || fail "originals.txt: duplicate TARGET"

n=0
for m in "$P"/manifests/*.dpatch; do
  t="$(awk '$1 == "target" { print $2 }' "$m")"
  b="$(awk '$1 == "base" { print $3 }' "$m")"
  rows="$(grep -v '^#' "$P/originals.txt" | awk -v t="$t" '$1 == t' | wc -l)"
  [ "$rows" -eq 1 ] || fail "$m: $rows originals.txt rows for $t"
  [ "$(grep -v '^#' "$P/originals.txt" | awk -v t="$t" '$1 == t { print $4 }')" = "$b" ] || fail "$m: originals.txt BASE differs from the manifest's base"
  # A system library whose signature is stale is killed on 10.9 in every process that asks for valid pages
  # (loginwindow, for one), and a Mac with one has no desktop: docs/codesign-order.md.
  sig="$(awk '$1 == "signature" { print $2 }' "$m")"
  case "$sig" in removed|unchanged) ;; *) fail "$m: signature '$sig': a shipped patch must not leave a stale signature" ;; esac
  n=$((n + 1))
done
[ "$(grep -vc '^#' "$P/originals.txt")" -eq "$n" ] || fail "originals.txt has rows no manifest names"
echo "PASS $n manifests, each with one originals.txt row at its base"
passed=1
echo 'PASS: patch_originals_table_test.sh'
