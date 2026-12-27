#!/bin/sh
# platform: host-agnostic -- "update" needs git; neither needs Recaulk or the network
#   usage: electron_content_pin_test.sh committed | update
#          committed: reference/electron/ is what content.json, components/electron-content/version and
#          src/electron/content_digests.h say, to the byte.
#          update: scripts/update-electron-content.sh against a fixture repository.
set -eu
LC_ALL=C; export LC_ALL
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
fail() { echo "FAIL: $1"; exit 1; }
passed=
t="$(mktemp -d "${TMPDIR:-/tmp}/drydock-electron-content-pin.XXXXXX")"; trap 'rc=$?; rm -rf "$t"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
sha_of() { s="$(shasum -a 256 "$1" 2>/dev/null || sha256sum "$1")"; echo "${s%% *}"; }

agrees() {  # TREE: its content, its pin and its header agree
  r=$1/reference/electron
  sed -n 's/^.*"files":{\([^}]*\)}.*$/\1/p' "$r/content/content.json" | tr ',' '\n' \
    | sed -n 's/^"\([^"]*\)":"\([0-9a-f]*\)"$/\1 \2/p' | sort > "$t/named"
  [ -s "$t/named" ] || fail "content.json names no files"
  for f in "$r"/content/*; do
    [ "${f##*/}" = content.json ] || echo "${f##*/} $(sha_of "$f")"
  done | sort > "$t/there"
  diff "$t/named" "$t/there" || fail "reference/electron/content isn't what content.json names"
  [ "$(sed -n 's/^SHA256=//p' "$1/components/electron-content/version")" = "$(sha_of "$r/content/content.json")" ] \
    || fail "components/electron-content/version's SHA256 isn't content.json's"
  sed -n 's/^COMMIT=//p' "$1/components/electron-content/version" | grep -E '^[0-9a-f]{40}$' >/dev/null \
    || fail "components/electron-content/version has no full commit id"
  sed -n 's/^    {"\(.*\)", "\(.*\)"},$/\1 \2/p' "$1/src/electron/content_digests.h" > "$t/table"
  (cd "$r" && find . -type f | sed 's|^\./||' | sort) | while IFS= read -r f; do echo "$f $(sha_of "$r/$f")"; done > "$t/files"
  diff "$t/table" "$t/files" || fail "src/electron/content_digests.h isn't reference/electron's digests"
}

committed() { agrees "$ROOT"; }

# HEAD is another commit than the tree's: the Nth mv fails, or a signal comes after it, or every one from it on fails.
interrupted() {
  mkdir "$t/bin"
  cat > "$t/bin/mv" <<'MV'
#!/bin/sh
n=$(($(cat "$MV_COUNT") + 1)); echo "$n" > "$MV_COUNT"
case $MV_HOW in
  fail) [ "$n" -ne "$MV_AT" ] || exit 1 ;;
  gone) [ "$n" -lt "$MV_AT" ] || exit 1 ;;
esac
/bin/mv "$@" || exit 1
[ "$MV_HOW" != signal ] || [ "$n" -ne "$MV_AT" ] || kill -TERM "$PPID"
MV
  chmod +x "$t/bin/mv"
  export MV_COUNT="$t/count" MV_HOW MV_AT
  for MV_HOW in fail signal; do
    for MV_AT in 1 2 3 4; do
      echo 0 > "$MV_COUNT"
      (PATH="$t/bin:$PATH"; run HEAD) && fail "$MV_HOW at mv $MV_AT, and the script says it succeeded"
      [ "$(cat "$MV_COUNT")" -ge "$MV_AT" ] || fail "the script has no mv $MV_AT"
      grep -F "nothing was changed" "$t/out" >/dev/null || { cat "$t/out"; fail "$MV_HOW at mv $MV_AT isn't said to change nothing"; }
      unchanged "$MV_HOW at mv $MV_AT"
    done
  done
  MV_HOW=gone MV_AT=2; echo 0 > "$MV_COUNT"
  (PATH="$t/bin:$PATH"; run HEAD) && fail "no mv works, and the script says it succeeded"
  grep -F "nothing was changed" "$t/out" >/dev/null && fail "the old tree isn't back, and the script says nothing was changed"
  old="$(sed -n 's/^.*the old files are in \(.*\)$/\1/p' "$t/out")"
  [ -n "$old" ] && diff -r "$t/before/reference/electron" "$old/electron" || { cat "$t/out"; fail "the old tree isn't where the script says"; }
  # a first run, with nothing to put back
  for MV_AT in 1 2 3; do
    rm -rf "$repo"; mkdir -p "$repo/scripts"; cp "$t/before/scripts/"* "$repo/scripts/"
    MV_HOW=signal; echo 0 > "$MV_COUNT"
    (PATH="$t/bin:$PATH"; run HEAD) && fail "a first run stopped at mv $MV_AT says it succeeded"
    [ -z "$(find "$repo/reference" "$repo/src" "$repo/components" ! -type d)" ] || fail "a first run stopped at mv $MV_AT leaves files"
  done
  rm -rf "$repo"; cp -R "$t/before" "$repo"
}

update() {
  git --version >/dev/null 2>&1 || { echo "SKIP electron_content_pin_test: no git that runs"; exit 77; }
  up="$t/up"; C="$up/electron/content"; repo="$t/repo"
  mkdir -p "$C/I1-C0" "$C/schemas" "$C/node-exports" "$repo/scripts"
  cp "$ROOT/scripts/update-electron-content.sh" "$repo/scripts/"
  u() { git -C "$up" -c user.name=t -c user.email=t@t "$@"; }
  u init -q
  manifest() {
    printf '{"content":0,"files":{"requirements.json":"%s"},"interface":1}' "$(sha_of "$C/I1-C0/requirements.json")" > "$C/I1-C0/content.json"
  }
  printf '%s' '{"capabilities":[],"node":[{"cxx_runtime":{"product":"x"},"floor":"24.1.0-mavericks.2","modules":1},{"cxx_runtime":{"product":"x"},"floor":"26.0.0-mavericks.1","modules":2}],"webkit":{"floor":"9.1"}}' > "$C/I1-C0/requirements.json"
  manifest
  printf '{"schema": 1}\n' > "$C/schemas/hfs-names.json"
  printf '{}\n' > "$C/schemas/other.json"
  for v in 24.1.0-mavericks.2 26.0.0-mavericks.1 22.0.0-mavericks.9; do printf '_a\n_%s\n' "$v" > "$C/node-exports/$v.txt"; done
  { printf '### Other\n\n| Fuse | From |\n|---|---|\n| `not_this` | 1.0.0 |\n\n### Fuses\n\n| Fuse | From |\n|---|---|\n'
    printf '| `one` | 12.0.0 |\n| `two_2` | 13.1.0 |\n\n- `text`\n\n### After\n\n| `nor_this` | 2.0.0 |\n'; } > "$C/grammar.md"
  u add electron; u commit -q -m one; one="$(u rev-parse HEAD)"
  printf 'changed' > "$C/I1-C0/requirements.json"
  printf '{}' > "$C/I1-C0/untracked.json"

  run() { sh "$repo/scripts/update-electron-content.sh" "$up" "$1" > "$t/out" 2>&1; }
  run "$(echo "$one" | cut -c1-9)" || { cat "$t/out"; fail "the script refuses a sound commit"; }
  agrees "$repo"
  [ "$(cat "$repo/components/electron-content/version")" = "COMMIT=$one
SHA256=$(sha_of "$repo/reference/electron/content/content.json")" ] || fail "the pin isn't the commit's full id and content.json's digest"
  [ "$(cat "$repo/reference/electron/fuses.tsv")" = "one	12.0.0
two_2	13.1.0" ] || { cat "$repo/reference/electron/fuses.tsv"; fail "fuses.tsv isn't the table under Fuses alone"; }
  got="$(cd "$repo/reference/electron" && find . -type f | sort | tr '\n' ' ')"
  [ "$got" = "./content/content.json ./content/requirements.json ./fuses.tsv ./hfs-names.json ./node-exports/24.1.0-mavericks.2.txt ./node-exports/26.0.0-mavericks.1.txt " ] \
    || fail "the files are $got"
  for f in content/content.json=I1-C0/content.json content/requirements.json=I1-C0/requirements.json \
           hfs-names.json=schemas/hfs-names.json node-exports/24.1.0-mavericks.2.txt=node-exports/24.1.0-mavericks.2.txt; do
    u show "$one:electron/content/${f#*=}" | cmp - "$repo/reference/electron/${f%%=*}" || fail "${f%%=*} isn't the commit's"
  done

  cp -R "$repo" "$t/before"
  unchanged() {
    diff -r "$t/before" "$repo" || fail "$1, and the script changed something"
    [ -z "$(ls -A "$repo/reference" | grep -v '^electron$')" ] || fail "$1, and the script left something behind"
  }
  rm "$C/I1-C0/untracked.json"
  rc=0; run "" || rc=$?
  [ "$rc" -eq 2 ] || fail "an empty COMMIT exits $rc, not 2"
  unchanged "COMMIT is empty"
  run 0000000000000000000000000000000000000000 && fail "a commit that isn't there is taken"
  unchanged "no such commit"
  u reset -q --hard "$one"; u rm -q electron/content/node-exports/26.0.0-mavericks.1.txt; u commit -q -m two
  run HEAD && fail "a node item without its exports is taken"
  grep -F 26.0.0-mavericks.1.txt "$t/out" >/dev/null || { cat "$t/out"; fail "the missing file isn't named"; }
  unchanged "a node item has no exports"
  u reset -q --hard "$one"; sed 's/13\.1\.0/soon/' "$C/grammar.md" > "$t/g"; cat "$t/g" > "$C/grammar.md"; u commit -q -a -m three
  run HEAD && fail "a fuse without a version is taken"
  unchanged "a fuse has no version"
  for row in '| three | 15.0.0 |' '| `three` | 15.0.0' '`three` | 15.0.0' ' | `three` | 15.0 |' '| `three` | 15.0.0 | x |'; do
    u reset -q --hard "$one"
    awk -v row="$row" '{ print } /^\| `one`/ { print row }' "$C/grammar.md" > "$t/g"; cat "$t/g" > "$C/grammar.md"; u commit -q -a -m row
    run HEAD && fail "the fuse row $row is taken"
    grep -F -- "$row" "$t/out" >/dev/null || { cat "$t/out"; fail "the fuse row $row isn't named"; }
    unchanged "a fuse row is $row"
  done
  u reset -q --hard "$one"; printf ' ' >> "$C/I1-C0/requirements.json"; u commit -q -a -m digest
  run HEAD && fail "a file that isn't content.json's is taken"
  grep -F requirements.json "$t/out" >/dev/null || { cat "$t/out"; fail "the file that isn't content.json's isn't named"; }
  unchanged "a file isn't content.json's"
  u reset -q --hard "$one"; printf '{}' > "$C/I1-C0/unnamed.json"; u add electron; u commit -q -m unnamed
  run HEAD && fail "a file that content.json doesn't name is taken"
  unchanged "content.json doesn't name a file"
  u reset -q --hard "$one"; mkdir "$C/I1-C0/dir.json"; : > "$C/I1-C0/dir.json/x"; u add electron; u commit -q -m dir
  run HEAD && fail "a directory is taken for a file"
  grep -F "dir.json isn't a regular file" "$t/out" >/dev/null || { cat "$t/out"; fail "the directory isn't named"; }
  unchanged "a directory is named like a file"
  u reset -q --hard "$one"; rm "$C/schemas/hfs-names.json"; ln -s other.json "$C/schemas/hfs-names.json"; u add electron; u commit -q -m link
  run HEAD && fail "a link is taken for a file"
  grep -F "hfs-names.json isn't a regular file" "$t/out" >/dev/null || { cat "$t/out"; fail "the link isn't named"; }
  unchanged "a file is a link"
  u reset -q --hard "$one"; sed 's/^### Fuses/### Gone/' "$C/grammar.md" > "$t/g"; cat "$t/g" > "$C/grammar.md"; u commit -q -a -m four
  run HEAD && fail "a grammar without the table is taken"
  unchanged "there is no fuse table"

  u reset -q --hard "$one"; printf '{"b":1}' > "$C/schemas/hfs-names.json"; u rm -q --cached electron/content/I1-C0/requirements.json
  printf '%s' '{"node":[{"floor":"24.1.0-mavericks.2"}]}' > "$C/I1-C0/requirements.json"; manifest
  u add electron; u commit -q -m five
  interrupted
  run HEAD || { cat "$t/out"; fail "the next commit is refused"; }
  [ "$(ls -A "$repo/reference")" = electron ] || fail "the script left something beside the new tree"
  agrees "$repo"
  [ ! -e "$repo/reference/electron/node-exports/26.0.0-mavericks.1.txt" ] || fail "a file of the last commit is still there"
}

case "${1:-}" in
  committed|update) "$1" ;;
  *) echo "usage: electron_content_pin_test.sh committed | update" >&2; exit 2 ;;
esac
passed=1
echo 'PASS: electron_content_pin_test.sh'
