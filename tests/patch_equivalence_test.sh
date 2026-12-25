#!/bin/sh
# platform: host-agnostic -- drydock-patch on Apple's stock 10.9.5 originals, under a temp --root; no live /System is
#   touched. Skips (77) without DRYDOCK_PATCH_ORIGINALS, which holds the originals outside the repo (tests/patch/
#   fetch-originals.sh makes it). Must run on 10.9's /bin/sh: no GNU-only flags, no python3.
#   usage: DRYDOCK_PATCH=EXE DRYDOCK_PATCH_ORIGINALS=DIR patch_equivalence_test.sh   (DIR laid out as the targets'
#          paths; ctest passes the build's drydock-patch; MANIFEST_DIR defaults to tests/patch/manifests)
set -u
passed=
: "${DRYDOCK_PATCH_ORIGINALS:=}"
[ -n "$DRYDOCK_PATCH_ORIGINALS" ] || { echo "SKIP: DRYDOCK_PATCH_ORIGINALS is not set"; exit 77; }
HERE=$(cd "$(dirname "$0")" && pwd)
MANIFESTS=${MANIFEST_DIR:-$HERE/patch/manifests}
# Never guessed: another worktree's build could be the first one found.
P=${DRYDOCK_PATCH:-}
[ -n "$P" ] || { echo "usage: DRYDOCK_PATCH=EXE DRYDOCK_PATCH_ORIGINALS=DIR $0" >&2; exit 2; }
[ -x "$P" ] || { echo "FAIL: DRYDOCK_PATCH=$P is not executable"; exit 1; }
[ -d "$DRYDOCK_PATCH_ORIGINALS" ] || { echo "FAIL: DRYDOCK_PATCH_ORIGINALS is not a directory"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/patch-equiv.XXXXXX") || exit 1
trap 'rc=$?; chmod -R u+rwx "$T" 2>/dev/null; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM
R=$T/root
case "$R" in /|//|"") echo "FAIL: refusing to use / as the root"; exit 1 ;; esac

sha() { s=$(shasum -a 256 <"$1" 2>/dev/null || sha256sum <"$1"); echo "${s%% *}"; }
inode() { ls -i "$1" | awk '{print $1}'; }
die() { echo "FAIL: $*"; [ -s "$T/out" ] && sed 's/^/  out| /' "$T/out"; [ -s "$T/err" ] && sed 's/^/  err| /' "$T/err"; exit 1; }
# run WHAT CMD...: exits 0 or dies
run() { w=$1; shift; "$@" >"$T/out" 2>"$T/err" || die "$w: exit $?"; }
field() { sed -n "s/^$2 //p" "$1" | head -n 1; }
# platform: Apple's targets are HFS+-compressed (UF_COMPRESSED, decmpfs), and 10.9's cp -p writes the copy
#   uncompressed, so where ditto is, the staged copy is made with --hfsCompression, compressed like the real target.
#   Linux has no ditto, and no decmpfs.
stage() { if command -v ditto >/dev/null 2>&1; then ditto --hfsCompression "$1" "$2"; else cp -p "$1" "$2"; fi; }
compressed() { [ "$(uname)" = Darwin ] && ls -lO "$1" | awk '{ print $5 }' | grep -q compressed; }

list=
for m in "$MANIFESTS"/*.dpatch; do
  [ -f "$m" ] || die "no manifests in $MANIFESTS"
  list="$list $m"
done

n=0 nc=0
for m in $list; do
  b=$(basename "$m")
  tgt=$(field "$m" target)
  want=$(sed -n 's/^result sha256 //p' "$m" | head -n 1)
  [ -n "$tgt" ] && [ -n "$want" ] || die "$b: no target or result line"
  orig=$DRYDOCK_PATCH_ORIGINALS$tgt
  [ -f "$orig" ] || die "$b: no original at $orig"
  rm -rf "$R"; mkdir -p "$R$(dirname "$tgt")" || die "$b: mkdir"
  stage "$orig" "$R$tgt" || die "$b: staging"
  f=$R$tgt
  was_compressed=0; compressed "$f" && was_compressed=1
  run "$b: verify" "$P" --root "$R" verify "$m"
  run "$b: apply" "$P" --root "$R" apply "$m"
  run "$b: status" "$P" --root "$R" status "$m"
  grep -q " patched " "$T/out" || die "$b: status after apply is not patched"
  [ "$(sha "$f")" = "$want" ] || die "$b: patched file's sha256 is not the manifest's result"
  # The replacement holds plain bytes: no UF_COMPRESSED, and no decmpfs or resource fork carried over from the original.
  if [ "$was_compressed" = 1 ]; then
    compressed "$f" && die "$b: the patched file is still marked compressed"
    xattr -l "$f" 2>/dev/null | grep -Eq 'com\.apple\.(decmpfs|ResourceFork)' && die "$b: the patched file kept decmpfs or a resource fork"
    nc=$((nc + 1))
  fi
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
[ "$nc" -eq 0 ] || echo "PASS $nc of $n staged HFS+-compressed, each patched file plain, with no decmpfs or resource fork"

# All at once: one apply, one remove, over every manifest.
rm -rf "$R"; mkdir -p "$R"
for m in $list; do
  tgt=$(field "$m" target)
  mkdir -p "$R$(dirname "$tgt")" && stage "$DRYDOCK_PATCH_ORIGINALS$tgt" "$R$tgt" || die "all: staging $tgt"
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
passed=1
echo 'PASS: patch_equivalence_test.sh'
