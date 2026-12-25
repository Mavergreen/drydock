#!/bin/sh
# platform: host-agnostic -- drydock-patch on Apple's stock 10.9.5 originals, under a temp --root; no live /System is
#   touched. Skips (77) without DRYDOCK_PATCH_ORIGINALS, which holds the originals outside the repo (tests/patch/
#   fetch-originals.sh makes it). Must run on 10.9's /bin/sh: no GNU-only flags, no python3.
#   usage: patch_equivalence_test.sh   (DRYDOCK_PATCH_ORIGINALS=DIR, laid out as the targets' paths; DRYDOCK_PATCH names
#          the drydock-patch, default the build tree's; MANIFEST_DIR defaults to tests/patch/manifests)
set -u
: "${DRYDOCK_PATCH_ORIGINALS:=}"
[ -n "$DRYDOCK_PATCH_ORIGINALS" ] || { echo "SKIP: DRYDOCK_PATCH_ORIGINALS is not set"; exit 77; }
HERE=$(cd "$(dirname "$0")" && pwd)
MANIFESTS=${MANIFEST_DIR:-$HERE/patch/manifests}
P=${DRYDOCK_PATCH:-}
if [ -z "$P" ]; then
  for c in "${MAVERICKS_BUILD_ROOT:-${TMPDIR:-/tmp}/mm-build}"/*/drydock-patch "$HERE/../build/drydock-patch"; do
    [ -x "$c" ] && { P=$c; break; }
  done
fi
[ -n "$P" ] && [ -x "$P" ] || { echo "FAIL: no drydock-patch (set DRYDOCK_PATCH)"; exit 1; }
[ -d "$DRYDOCK_PATCH_ORIGINALS" ] || { echo "FAIL: DRYDOCK_PATCH_ORIGINALS is not a directory"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/patch-equiv.XXXXXX") || exit 1
trap 'rc=$?; chmod -R u+rwx "$T" 2>/dev/null; rm -rf "$T"; exit $rc' EXIT INT TERM
R=$T/root
case "$R" in /|//|"") echo "FAIL: refusing to use / as the root"; exit 1 ;; esac

sha() { s=$(shasum -a 256 <"$1" 2>/dev/null || sha256sum <"$1"); echo "${s%% *}"; }
inode() { ls -i "$1" | awk '{print $1}'; }
die() { echo "FAIL: $*"; [ -s "$T/out" ] && sed 's/^/  out| /' "$T/out"; [ -s "$T/err" ] && sed 's/^/  err| /' "$T/err"; exit 1; }
# run WHAT CMD...: exits 0 or dies
run() { w=$1; shift; "$@" >"$T/out" 2>"$T/err" || die "$w: exit $?"; }
field() { sed -n "s/^$2 //p" "$1" | head -n 1; }

list=
for m in "$MANIFESTS"/*.dpatch; do
  [ -f "$m" ] || die "no manifests in $MANIFESTS"
  list="$list $m"
done

n=0
for m in $list; do
  b=$(basename "$m")
  tgt=$(field "$m" target)
  want=$(sed -n 's/^result sha256 //p' "$m" | head -n 1)
  [ -n "$tgt" ] && [ -n "$want" ] || die "$b: no target or result line"
  orig=$DRYDOCK_PATCH_ORIGINALS$tgt
  [ -f "$orig" ] || die "$b: no original at $orig"
  rm -rf "$R"; mkdir -p "$R$(dirname "$tgt")" || die "$b: mkdir"
  cp -p "$orig" "$R$tgt" || die "$b: cp"
  f=$R$tgt
  run "$b: verify" "$P" --root "$R" verify "$m"
  run "$b: apply" "$P" --root "$R" apply "$m"
  run "$b: status" "$P" --root "$R" status "$m"
  grep -q " patched " "$T/out" || die "$b: status after apply is not patched"
  [ "$(sha "$f")" = "$want" ] || die "$b: patched file's sha256 is not the manifest's result"
  ino=$(inode "$f")
  run "$b: second apply" "$P" --root "$R" apply "$m"
  grep -q "already applied" "$T/out" || die "$b: second apply did not say already applied"
  [ "$(inode "$f")" = "$ino" ] || die "$b: second apply replaced the file"
  [ "$(sha "$f")" = "$want" ] || die "$b: second apply changed the file"
  run "$b: remove" "$P" --root "$R" remove "$m"
  cmp "$orig" "$f" >/dev/null 2>&1 || die "$b: after remove the file differs from the original"
  echo "PASS $b"
  n=$((n + 1))
done
[ "$n" -gt 0 ] || die "no manifests"

# All at once: one apply, one remove, over every manifest.
rm -rf "$R"; mkdir -p "$R"
for m in $list; do
  tgt=$(field "$m" target)
  mkdir -p "$R$(dirname "$tgt")" && cp -p "$DRYDOCK_PATCH_ORIGINALS$tgt" "$R$tgt" || die "all: staging $tgt"
done
# shellcheck disable=SC2086
run "all: apply" "$P" --root "$R" apply $list
for m in $list; do
  tgt=$(field "$m" target)
  want=$(sed -n 's/^result sha256 //p' "$m" | head -n 1)
  [ "$(sha "$R$tgt")" = "$want" ] || die "all: $(basename "$m") is not at result after the one apply"
done
# shellcheck disable=SC2086
run "all: remove" "$P" --root "$R" remove $list
for m in $list; do
  tgt=$(field "$m" target)
  cmp "$DRYDOCK_PATCH_ORIGINALS$tgt" "$R$tgt" >/dev/null 2>&1 || die "all: $(basename "$m") differs from the original after the one remove"
done
echo "PASS all $n manifests in one apply and one remove"
echo "PASS: patch_equivalence_test.sh"
