#!/bin/sh
# platform: host-agnostic -- curl, shasum and wc, as 10.9, current macOS and Linux have them.
#   usage: pinned-input.sh fetch NAME   prints the path of NAME, a row of tests/data/verdict-inputs.tsv or component-inputs.tsv
#          pinned-input.sh row NAME     prints NAME, URL, SHA256 and BYTES (- for a component's), TAB-separated; fetches nothing
#          pinned-input.sh fetch-all    fetches every row of verdict-inputs.tsv, printing each path; never a component's
# A file is used only when its SHA-256 and size are the row's, or, for a component, whose pin states no size, its SHA-256
# is the pin's. deps/verdict-inputs, which CI stages for the 10.9 guest, is read first; then the cache, ${DRYDOCK_INPUT_CACHE:-$HOME/.cache/drydock-inputs}, which a fetch fills:
# curl to a temporary file there, checked, then renamed in. A digest or size that differs exits 1. A fetch that
# cannot connect (curl exit 6, 7 or 28) prints SKIP and exits 77, the one skip the proofs declare; under
# DRYDOCK_REQUIRE_INPUTS=1, as every CI job sets it, it exits 1 instead.
set -u
LC_ALL=C; export LC_ALL
ROOT=$(cd "$(dirname "$0")/../.." && pwd) || exit 1
TSV=$ROOT/tests/data/verdict-inputs.tsv
COMPONENTS=$ROOT/tests/data/component-inputs.tsv
CACHE=${DRYDOCK_INPUT_CACHE:-${HOME:?names the home of the cache}/.cache/drydock-inputs}
TAB=$(printf '\t')
usage() { echo 'usage: pinned-input.sh fetch NAME | row NAME | fetch-all' >&2; exit 2; }

sha256_of() { shasum -a 256 "$1" | cut -c1-64; }
# good FILE SHA BYTES: FILE is the pinned input; BYTES is - for a component's
good() { [ -f "$1" ] && { [ "$3" = - ] || [ "$(wc -c <"$1" | tr -d ' ')" = "$3" ]; } && [ "$(sha256_of "$1")" = "$2" ]; }

# component_row NAME: the row, NAME URL SHA256 -, of the component input whose name at its pinned version is NAME
component_row() {
  [ -f "$COMPONENTS" ] || return 0
  grep -v '^#' "$COMPONENTS" | while IFS="$TAB" read -r cn cu cc; do
    # an input's name starts with what comes before its {VERSION}: another component's bad pin is not this one's failure
    case "$1" in "${cn%%"{VERSION}"*}"*) ;; *) continue ;; esac
    pin=$ROOT/components/$cc/version
    v=$(sed -n 's/^VERSION=//p' "$pin" 2>/dev/null) s=$(sed -n 's/^SHA256=//p' "$pin" 2>/dev/null)
    printf '%s\n' "$v" | grep -Eqx '[A-Za-z0-9][A-Za-z0-9._-]*' && printf '%s\n' "$s" | grep -Eqx '[0-9a-f]{64}' ||
      { echo "pinned-input: $pin is not one VERSION= and one SHA256= line" >&2; exit 1; }
    printf '%s\t%s\t%s\t-\n' "$cn" "$cu" "$s" | sed "s/{VERSION}/$v/g" | awk -F'\t' -v n="$1" '$1 == n'
  done
}

find_row() {  # NAME; sets row
  row=$(awk -F'\t' -v n="$1" '!/^#/ && $1 == n { print; exit }' "$TSV") || exit 1
  [ -n "$row" ] || row=$(component_row "$1") || exit 1
  [ -n "$row" ] || { echo "pinned-input: no row $1 in $TSV or $COMPONENTS" >&2; exit 2; }
}

fetch() {  # NAME
  find_row "$1"
  url=$(printf '%s\n' "$row" | cut -f2) sha=$(printf '%s\n' "$row" | cut -f3) bytes=$(printf '%s\n' "$row" | cut -f4)
  for f in "$ROOT/deps/verdict-inputs/$1" "$CACHE/$1"; do
    [ -e "$f" ] || continue
    good "$f" "$sha" "$bytes" || { echo "pinned-input: $f is not $1: want sha256 $sha, $bytes bytes" >&2; exit 1; }
    printf '%s\n' "$f"
    return 0
  done
  mkdir -p "$CACHE" || exit 1
  tmp=$(mktemp "$CACHE/.$1.XXXXXX") || exit 1
  crc=0
  curl -fsSL --connect-timeout 60 --retry 2 -o "$tmp" "$url" || crc=$?
  if [ "$crc" -ne 0 ]; then
    rm -f "$tmp"
    case "$crc" in
      6|7|28)
        [ "${DRYDOCK_REQUIRE_INPUTS:-}" = 1 ] && { echo "FAIL: $1: offline (curl exit $crc), and DRYDOCK_REQUIRE_INPUTS=1" >&2; exit 1; }
        echo "SKIP: $1: offline" >&2
        exit 77 ;;
    esac
    echo "pinned-input: $1: curl exited $crc fetching $url" >&2
    exit 1
  fi
  good "$tmp" "$sha" "$bytes" || {
    echo "pinned-input: $url is not $1: sha256 $(sha256_of "$tmp"), $(wc -c <"$tmp" | tr -d ' ') bytes; want $sha, $bytes" >&2
    rm -f "$tmp"; exit 1; }
  # mktemp made it 0600; the 10.9 guest may read the prefetch as another user
  chmod 644 "$tmp" && mv -f "$tmp" "$CACHE/$1" || { rm -f "$tmp"; exit 1; }
  printf '%s\n' "$CACHE/$1"
}

[ $# -ge 1 ] || usage
case "$1" in
  fetch) [ $# -eq 2 ] || usage; fetch "$2" ;;
  row) [ $# -eq 2 ] || usage; find_row "$2"; printf '%s\n' "$row" ;;
  fetch-all)
    [ $# -eq 1 ] || usage
    for n in $(awk -F'\t' '!/^#/ && NF { print $1 }' "$TSV"); do
      p=$(fetch "$n") || exit $?
      printf '%s\n' "$p"
    done ;;
  *) usage ;;
esac
