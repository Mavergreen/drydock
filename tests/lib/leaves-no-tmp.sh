# platform: host-agnostic
# Run as `sh leaves-no-tmp.sh COMMAND...`: runs COMMAND with TMPDIR set to a fresh, empty directory, then fails (1),
# naming what is left, if COMMAND left anything there. Otherwise COMMAND's own exit stands, a skip (77) among them.
# A test that cleans up only on some paths leaks a directory every run, unseen until the disk fills.
d=$(mktemp -d "${TMPDIR:-/tmp}/leaves-no-tmp.XXXXXX") || exit 1
rc=0
TMPDIR=$d "$@" || rc=$?
# tests/lib/toolchain.sh writes its compiler wrappers to one per-user directory every test reuses: a cache, not a leak.
left=$(ls -A "$d" | while read -r e; do [ "$e" = "drydock-toolchain-$(id -u)" ] || printf '%s\n' "$e"; done)
rm -rf "$d"
[ -z "$left" ] || { printf 'FAIL: left behind in its TMPDIR: %s\n' $left; exit 1; }
exit $rc
