#!/bin/sh
# platform: host-agnostic -- synthetic staged round trip, including installed tools.
# Only setup needs the host's patch_image. A clean environment alone cannot
# prove the absence of developer tools on the host.
set -eu
case ${DRYDOCK_PATCH:-} in
  /*) tool=$DRYDOCK_PATCH ;;
  *) echo 'DRYDOCK_PATCH must be an absolute path' >&2; exit 2 ;;
esac
[ -f "$tool" ] && [ -x "$tool" ] || { echo "Cannot execute $tool" >&2; exit 1; }
: "${DRYDOCK_PATCH_IMAGE:?names the host fixture writer}"

T=$(mktemp -d "/tmp/patch standalone.XXXXXX")
root=$T/staged
passed=
trap 'rc=$?; chmod u+w "$root" 2>/dev/null || :; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
trap 'exit 1' HUP INT TERM
mkdir "$root" "$T/home"
target=$root/subject
m=$T/fixture.dpatch

# patch_image's x86_64 __text starts with 01 08. Pin both whole-file hashes
# independently of the consumer and generate the expected bytes with dd.
"$DRYDOCK_PATCH_IMAGE" x86_64 "$T/base"
cd "$T"
cp base result
printf '\220\220' | dd of=result bs=1 seek=320 conv=notrunc 2>/dev/null
base=462353078a53189ccc4299cdddd4c745a44112445dfe45bba0e21158ec3ca874
result=253e043639be9749793465027ff33a3760c07ee32c1d0983dc48ee4d5ca46aaf
cat >"$m" <<EOF
format drydock-patch 1
target /subject
source tests synthetic
base sha256 $base 13F1911
result sha256 $result
signature unchanged
group
hunk x86_64 0x140 0108 9090
EOF
sed 's/0108 9090/ffff 9090/' "$m" >wrong.dpatch
sed 's|target /subject|target /sibling|' "$m" >second.dpatch
sed 's|target /subject|target /absent|' "$m" >absent.dpatch
printf 'foreign bytes\n' >foreign
cp foreign "$root/sibling"
cp base "$target"

fail() { echo "FAIL $*" >&2; cat out err >&2; exit 1; }
# Backdate to catch rewrites even on filesystems with whole-second mtimes.
case $(uname -s) in
  Darwin) stamp() { stat -f '%i %m' "$1"; } ;;
  *) stamp() { stat -c '%i %Y' "$1"; } ;;
esac
touch -t 200001010000 "$root/sibling"
sibling=$(stamp "$root/sibling")
run() { # exit, expected file after command, arguments...
  want=$1 expected=$2; shift 2
  rc=0
  env -i HOME="$T/home" LC_ALL=C PATH=/usr/bin:/bin "$tool" "$@" >out 2>err || rc=$?
  [ "$rc" = "$want" ] || fail "$* exited $rc, expected $want"
  if grep -E 'update_dyld_shared_cache|restart' out err; then fail "$* gave a live reminder"; fi
  cmp foreign "$root/sibling" && [ "$(stamp "$root/sibling")" = "$sibling" ] || fail "$* changed sibling"
  cmp "$expected" "$target" || fail "$* produced unexpected bytes"
}
unchanged() {
  touch -t 200001010000 "$target"
  before=$(stamp "$target")
  code=$1 bytes=$2; shift 2
  run "$code" "$bytes" --root "$root" "$@"
  [ "$(stamp "$target")" = "$before" ] || fail "$* replaced or touched target"
}

unchanged 1 base apply "$T/wrong.dpatch"
grep -Fq '0x140' err || fail 'wrong hunk not identified'
unchanged 2 base apply "$m" "$T/missing.dpatch"
unchanged 2 base apply "$m" "$T/absent.dpatch"
[ ! -e "$root/absent" ] || fail 'created missing original'
unchanged 1 base apply "$m" "$T/second.dpatch"
grep -Fq "$root/sibling" err || fail 'foreign target not identified'
if [ "$(id -u)" != 0 ]; then
  chmod 555 "$root"
  unchanged 1 base apply "$m"
  grep -Fq 'nothing was written' err || fail 'missing stage failure guidance'
  chmod 755 "$root"
else
  echo 'SKIP read-only directory check when running as root'
fi

run 0 base --version
grep -q '^drydock-patch ' out || fail 'version'
unchanged 0 base status "$m"
grep -Fxq "$target base $base" out || fail 'base status'
unchanged 0 base verify "$m"
grep -Fxq 'hunk 1 x86_64 0x140 2 __TEXT,__text' out || fail 'verify'
run 0 result --root "$root" apply "$m"
unchanged 0 result apply "$m"
grep -Fq 'already applied' out || fail 'repeat apply'
unchanged 0 result status "$m"
grep -Fxq "$target patched $result" out || fail 'patched status'
run 0 base --root "$root" remove "$m"
unchanged 0 base remove "$m"
grep -Fq 'already removed' out || fail 'repeat remove'
unchanged 0 base status "$m"
grep -Fxq "$target base $base" out || fail 'restored status'
passed=1
echo 'PASS: patch_standalone_test.sh'
