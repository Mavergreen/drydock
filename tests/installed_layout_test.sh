#!/bin/sh
# platform: host-agnostic -- this build's own install rules and a farm of symlinks, as ctest runs it on Linux too
# tests/installed_layout_test.sh -- the tools as the .pkg lays them out: installed
# into a prefix by this build's own install rules, then reached through a farm
# of symlinks, the way /usr/local/mavergreen/bin reaches every family product.
# A wrapper looks for drydock-macho-rewrite and its two support files beside
# the name it was run by, so the farm must carry all of bin/; the pipeline run
# through it must give the digest recorded on 10.9, with no wrapper falling
# back to another drydock-macho-rewrite on PATH.
#
#   sh tests/installed_layout_test.sh <cmake> <builddir>
set -eu
CMAKE=${1:?usage: installed_layout_test.sh CMAKE BUILDDIR}
B=${2:?usage: installed_layout_test.sh CMAKE BUILDDIR}
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d "${TMPDIR:-/tmp}/installed-layout.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$t"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT

"$CMAKE" --install "$B" --prefix "$t/tree" >/dev/null
for page in drydock-codesign drydock-electron drydock-macho-rewrite drydock-objc drydock-patch drydock-resources drydock-verdict drydock-xcode; do
  [ -f "$t/tree/share/man/man1/$page.1" ] \
    || { echo "FAIL: the install has no share/man/man1/$page.1"; exit 1; }
done
[ -x "$t/tree/bin/drydock-codesign" ] \
  || { echo "FAIL: the install has no executable bin/drydock-codesign"; exit 1; }
[ -x "$t/tree/bin/drydock-electron" ] \
  || { echo "FAIL: the install has no executable bin/drydock-electron"; exit 1; }
[ -x "$t/tree/bin/drydock-objc" ] \
  || { echo "FAIL: the install has no executable bin/drydock-objc"; exit 1; }
[ -x "$t/tree/bin/drydock-resources" ] \
  || { echo "FAIL: the install has no executable bin/drydock-resources"; exit 1; }
[ -x "$t/tree/bin/drydock-xcode" ] \
  || { echo "FAIL: the install has no executable bin/drydock-xcode"; exit 1; }
[ -x "$t/tree/bin/drydock-verdict" ] \
  || { echo "FAIL: the install has no executable bin/drydock-verdict"; exit 1; }
[ -x "$t/tree/bin/drydock-patch" ] \
  || { echo "FAIL: the install has no executable bin/drydock-patch"; exit 1; }
[ -f "$t/tree/share/drydock/objc/reference/manifest.json" ] \
  || { echo "FAIL: the install has no share/drydock/objc/reference/manifest.json"; exit 1; }
# spec: drydock-objc finds its references at realpath(binary)/../../share/drydock/objc/reference.
diff -r "$here/../reference/objc" "$t/tree/share/drydock/objc/reference" >/dev/null \
  || { echo "FAIL: the installed reference set is not reference/objc/, byte for byte"; exit 1; }
# spec: analyze --overlay NAME finds an overlay at realpath(binary)/../../share/drydock/objc/overlays/NAME.
diff -r "$here/../reference/objc-overlays" "$t/tree/share/drydock/objc/overlays" >/dev/null \
  || { echo "FAIL: the installed overlays are not reference/objc-overlays/, byte for byte"; exit 1; }
# spec: drydock-resources finds its own at realpath(binary)/../../share/drydock/resources/reference.
diff -r "$here/../reference/resources" "$t/tree/share/drydock/resources/reference" >/dev/null \
  || { echo "FAIL: the installed resources reference is not reference/resources/, byte for byte"; exit 1; }
diff -r "$here/../reference/electron" "$t/tree/share/drydock/electron/reference" >/dev/null \
  || { echo "FAIL: the installed Electron content is not reference/electron/, byte for byte"; exit 1; }
# spec: drydock-macho-rewrite loads finds its floor table at realpath(binary)/../../share/drydock/loads/reference/floor.tsv.
diff -r "$here/../reference/loads" "$t/tree/share/drydock/loads/reference" >/dev/null \
  || { echo "FAIL: the installed floor table is not reference/loads/, byte for byte"; exit 1; }
mkdir "$t/farm"
for f in "$t/tree/bin/"*; do ln -s "$f" "$t/farm/${f##*/}"; done

# spec: reached through the farm, loads reads the installed floor table, unasked.
"$t/farm/drydock-macho-rewrite" loads "$here/fixture.macho" >"$t/out" 2>"$t/err" \
  || { cat "$t/out" "$t/err"; echo "FAIL: loads through the farm, with no --floor, does not find the installed floor table"; exit 1; }
awk -F'\t' '$3 == "load" && $4 == "/usr/lib/libSystem.B.dylib" && $6 == "floor"' "$t/out" | grep -q . \
  || { cat "$t/out"; echo "FAIL: loads through the farm did not read libSystem from the installed floor table"; exit 1; }

# spec: reached through the farm, symbols reads the installed exports table beside the floor table, unasked.
"$t/farm/drydock-macho-rewrite" symbols "$here/fixture.macho" >"$t/out" 2>"$t/err" \
  || { cat "$t/out" "$t/err"; echo "FAIL: symbols through the farm does not find the installed exports table"; exit 1; }
awk -F'\t' '$3 == "_printf" && $5 == "present"' "$t/out" | grep -q . \
  || { cat "$t/out"; echo "FAIL: symbols through the farm did not find _printf in the installed exports table"; exit 1; }

# spec: reached through the farm, analyze --overlay with a bare name reads that installed overlay, not a directory here of
#       the same name.
for o in "$here/../reference/objc-overlays"/*/; do
  o=${o%/}; name=${o##*/}
  mkdir -p "$t/cwd/$name"
  (cd "$t/cwd" && "$t/farm/drydock-objc" analyze --artifact "$here/objc/parity/root/bin/classify" --root "$here/objc/parity/root" \
    --overlay "$name" --mode inventory --report "$t/report") >"$t/out" 2>"$t/err" \
    || { cat "$t/out" "$t/err"; echo "FAIL: analyze --overlay $name through the farm does not read the installed overlay"; exit 1; }
  sha=$(shasum -a 256 "$o/manifest.json" | cut -c1-64)
  grep -F "\"manifest_sha256\": \"$sha\"" "$t/report" >/dev/null \
    || { echo "FAIL: analyze --overlay $name did not read reference/objc-overlays/$name"; exit 1; }
  echo "PASS: installed overlay $name"
done

# spec: reached through the farm, drydock-resources finds both reference sets beside its real binary, unasked.
"$t/farm/drydock-resources" check "$here/resources/fixtures/nib/int64.nib" >"$t/out" 2>"$t/err" \
  || { cat "$t/out" "$t/err"; echo "FAIL: drydock-resources through the farm does not check int64.nib with its own references"; exit 1; }
"$t/farm/drydock-resources" >/dev/null 2>&1 && rc=0 || rc=$?
[ "$rc" -eq 2 ] || { echo "FAIL: drydock-resources without arguments exited $rc, not 2"; exit 1; }

sh "$here/characterize.sh" "$t/farm" check >"$t/out" 2>"$t/err" \
  || { cat "$t/out" "$t/err"; echo "FAIL: the pipeline run through the farm does not give tests/EXPECTED"; exit 1; }

# Every wrapper characterize.sh does not run is run bare through the farm: its
# usage error comes after it has found what it sources.
for f in "$t/farm/"*; do
  case ${f##*/} in drydock-macho-rewrite|*.sh) continue ;; esac
  "$f" >/dev/null 2>>"$t/err" || :
done
if grep -E 'cannot find|not next to me' "$t/err"; then
  echo "FAIL: a wrapper run through the farm did not find what sits beside it"; exit 1
fi
echo "PASS: installed_layout_test ($(ls "$t/farm" | wc -l | tr -d ' ') names in the farm)"
passed=1
echo 'PASS: installed_layout_test.sh'
