#!/bin/sh
# platform: host-agnostic -- tail, head, wc and shasum, as 10.9, current macOS and Linux have them.
#   usage: report-digest.sh FILE           its digest
#          report-digest.sh --blank FILE   the report itself, so blanked, on stdout
# Prints the SHA-256 of drydock-verdict's report FILE with its top-level "tool" value blanked, so a pinned report
# does not move with every release. JCS sorts keys, so "tool" is the last top-level key: the report ends
# ,"tool":"drydock-verdict VERSION"} with no newline. Only that final value becomes "", so a remedy's "tool" stays;
# a file that does not end that way is refused (exit 1).
set -u
LC_ALL=C; export LC_ALL
blank=
[ $# -eq 2 ] && [ "$1" = --blank ] && { blank=1; shift; }
[ $# -eq 1 ] || { echo 'usage: report-digest.sh [--blank] FILE' >&2; exit 2; }
f=$1
[ -f "$f" ] || { echo "report-digest: no file $f" >&2; exit 1; }
end=$(tail -c 2 "$f") || exit 1
last=$(tail -c 128 "$f") || exit 1
v=${last##*,\"tool\":\"}
case "$end:$v" in
  '"}:drydock-verdict '*) ;;
  *) echo "report-digest: $f does not end ,\"tool\":\"drydock-verdict VERSION\"}" >&2; exit 1 ;;
esac
case "$v" in
  *[!0-9A-Za-z.+\ -]*'"}') echo "report-digest: $f's tool value is not a version: ${v%\"\}}" >&2; exit 1 ;;
esac
size=$(wc -c <"$f" | tr -d ' ') || exit 1
keep=$((size - ${#v}))
[ -z "$blank" ] || { { head -c "$keep" "$f" && printf '"}'; } || exit 1; exit 0; }
d=$( { head -c "$keep" "$f" && printf '"}'; } | shasum -a 256 | cut -c1-64) || exit 1
[ ${#d} -eq 64 ] || { echo "report-digest: no digest of $f" >&2; exit 1; }
printf '%s\n' "$d"
