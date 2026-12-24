#!/bin/sh
# platform: macOS-only -- capture reads a 10.9.5 host's /usr/lib and /System/Library and runs its codesign (it refuses any other host); verify is host-agnostic
#   usage: loads-floor.sh capture --output NEW_FILE [--tool DRYDOCK_MACHO_REWRITE]
#                                 [--override PATH=BINARY]... [--override-reason TEXT]
#                                 [--exclude PATH --exclude-reason TEXT]...
#          loads-floor.sh verify [--tool DRYDOCK_MACHO_REWRITE] FILE
#          loads-floor.sh capture-exports --output NEW_FILE.gz [--tool DRYDOCK_MACHO_REWRITE] [--floor FLOOR_TSV]
#          loads-floor.sh verify-exports [--tool DRYDOCK_MACHO_REWRITE] [--floor FLOOR_TSV] FILE.gz
#          The floor table `drydock-macho-rewrite loads` reads for system paths: 10.9.5's system
#          dylibs, their install names, loads, rpaths and symlinks (format: src/loads.h).
#          capture refuses unless the host is 10.9.5 13F1911 on x86_64 with no DYLD_* set. It walks
#          /usr/lib and /System/Library and takes every regular file whose x86_64 slice is MH_DYLIB
#          (`info` filetype=6): an image row (id from `info`'s id= line; machinery yes when a
#          non-reexport x86_64 export, less any .eh suffix, matches shipyard's
#          cxxabi-machinery.txt), a dep row per
#          LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB, LC_REEXPORT_DYLIB and LC_LOAD_UPWARD_DYLIB, an rpath
#          row per LC_RPATH, and an alias row per symlink under those trees whose target is a
#          captured image. Rows are grouped by PATH (LC_ALL=C), image, dep, rpath, alias, each
#          image's deps and rpaths in load-command order. Every image must pass
#          `codesign --verify -R='anchor apple'`: exit 0, or one diagnostic, "resource envelope is
#          obsolete" (10.9.5's verdict on a pristine framework's v1 resource seal); anything else
#          refuses the capture, naming the image.
#          --override PATH=BINARY reads BINARY in place of PATH, for a host whose system file was
#          replaced; it needs --override-reason. BINARY is checked from a private copy of PATH's
#          framework directory with BINARY in PATH's place, and is not itself captured. `#` lines
#          after the first record the host's sw_vers, the date, each override (PATH, BINARY's
#          SHA-256, the reason) and the signature check.
#          --exclude PATH, a file or a directory prefix ending in /, leaves out every image it covers
#          (they get no rows, so `loads` calls a load of one unresolved); each needs its own
#          --exclude-reason, and one that covers no Mach-O file is refused. A table with an override or an
#          exclusion records each, and says it is interim: a capture on a clean host replaces it.
#          The signature check trusts this host's codesign, and so its Security.framework: on the
#          interim capture host that framework was itself the replaced one.
#          LOADS_FLOOR_ONLY, a space-separated list of paths, replaces the walk (for tests).
#          verify: FILE parses (`loads --floor FILE` on tests/fixture.macho), and
#          /usr/lib/libc++.1.dylib loads (LC_LOAD_DYLIB) /usr/lib/libc++abi.dylib; libc++abi has
#          machinery and libc++ has none.
#          capture-exports: the exports table beside the floor's, reference/loads/exports.tsv.gz. It
#          refuses on the same hosts as capture, and then unless this host's images are FLOOR_TSV's: each
#          image row's file (or its override's BINARY) must exist, with the same install name, loads and
#          rpaths. It takes its images from FLOOR_TSV's image rows (default reference/loads/floor.tsv), so
#          the two tables cover exactly the same images, and reads each override's BINARY, named by
#          FLOOR_TSV's own "# override:" line, in its PATH's place (its SHA-256 must still match). It runs
#          `exports` on each image and keeps the rows of its x86_64 slice, or of a thin file (arch "-").
#          A gzip (-9n, one member) of: "drydock-exports TAB 1"; all of FLOOR_TSV's # lines; "# exports
#          captured: DATE", "# exports tool: sha256 SHA, capabilities ..." (the tool has no --version);
#          then, for each floor image in FLOOR_TSV's order, "image TAB PATH TAB COUNT" (COUNT may be 0)
#          and COUNT rows "export TAB PATH TAB SYMBOL TAB KIND TAB WEAK", SYMBOL, KIND and WEAK as
#          `exports` prints them, LC_ALL=C sorted. `exports` refuses a name with a tab or newline, so a row
#          is split by tabs alone. LOADS_FLOOR_ONLY, a space-separated list of paths, narrows the images
#          (for tests; the host check then covers those only).
#          verify-exports: FILE is one gzip member; its first line is the header; exactly one image row per
#          FLOOR_TSV image, in its order; each COUNT is the export rows that follow it, for that PATH,
#          five fields each, none empty, no row twice, SYMBOLs sorted; the thin Safari image exports
#          _SafariMain; libsystem_c exports _printf and not _clock_gettime (10.9 lacks it). The test
#          pins FILE's SHA-256.
#          Exit 0 done, 1 refused, 2 usage.
set -eu
SELF=$0
ROOT=$(cd "$(dirname "$0")/.." && pwd)
tab=$(printf '\t')
nl='
'
fail() { echo "loads-floor: $*" >&2; exit 1; }
usage() { [ -z "${1:-}" ] || echo "loads-floor: $1" >&2; sed -n "3,8s/^#//p" "$SELF" >&2; exit 2; }

find_tool() {
  if [ -n "$tool" ]; then :
  elif tool=$(command -v drydock-macho-rewrite); then :
  else fail "no drydock-macho-rewrite on PATH; name one with --tool"
  fi
  [ -f "$tool" ] && [ -x "$tool" ] || fail "the tool $tool is not an executable file"
  tool=$(cd "$(dirname "$tool")" && pwd -P)/$(basename "$tool")
}

# ---- one image: __image N PATH, run by xargs; rows to $WORK/r/N, a refusal to $WORK/e/N ----
image() {
  n=$1 path=$2
  read_path=$path sig_path=$path
  ov=$(awk -F'\t' -v p="$path" '$1 == p { print $2 "\t" $3; exit }' "$WORK/overrides")
  if [ -n "$ov" ]; then read_path=${ov%%"$tab"*} sig_path=${ov#*"$tab"}; fi
  bad() { printf '%s: %s\n' "$path" "$1" >"$WORK/e/$n"; exit 0; }
  info_rc=0
  "$TOOL" info "$read_path" >"$WORK/i/$n" 2>&1 || info_rc=$?
  if [ "$info_rc" -ne 0 ]; then
    [ "$(sed -n "${n}p" "$WORK/expect")" = 0 ] && exit 0
    bad "info failed on a file that looks like an x86_64 dylib: $(head -3 "$WORK/i/$n")"
  fi
  # The x86_64 slice's lines: a thin file's whole report, or a fat file's "slice x86_64:" section.
  awk 'NR == 1 { fat = / slices$/; on = !fat; if (on) print; next }
       fat && /^slice / { on = /^slice x86_64: / }
       /^resign / { on = 0 }
       on' "$WORK/i/$n" >"$WORK/i/$n.x"
  ft=$(sed -n '1s/.*, filetype=\([0-9]*\)$/\1/p' "$WORK/i/$n.x")
  [ "$ft" = 6 ] || { rm -f "$WORK/i/$n" "$WORK/i/$n.x"; exit 0; }
  case $path in *"$tab"*) bad "a tab in the path" ;; esac
  awk -v p="$path" -v OFS='\t' '
    /^LC\[[0-9]+\] / { lc = $2; next }
    lc == "LC_ID_DYLIB" && /^  id=/ { if (id != "") bad = "two LC_ID_DYLIB"; id = substr($0, 6); next }
    /^  ordinal=[0-9]+ path=/ {
      k = lc == "LC_LOAD_DYLIB" ? "load" : lc == "LC_LOAD_WEAK_DYLIB" ? "weak" : \
          lc == "LC_REEXPORT_DYLIB" ? "reexport" : lc == "LC_LOAD_UPWARD_DYLIB" ? "upward" : ""
      if (k == "") { bad = "an ordinal under " lc; next }
      sub(/^  ordinal=[0-9]+ path=/, ""); dep[++nd] = k OFS $0; next }
    lc == "LC_RPATH" && /^  rpath=/ { rp[++nr] = substr($0, 9); next }
    END {
      if (bad == "" && id == "") bad = "no LC_ID_DYLIB"
      if (bad != "") { print "BAD " bad; exit }
      print "image", p, id, "MACHINERY"
      for (i = 1; i <= nd; i++) print "dep", p, dep[i]
      for (i = 1; i <= nr; i++) print "rpath", p, rp[i]
    }' "$WORK/i/$n.x" >"$WORK/r/$n.rows"
  case $(head -1 "$WORK/r/$n.rows") in BAD*) bad "$(head -1 "$WORK/r/$n.rows" | cut -c5-)" ;; esac
  if awk -F'\t' 'NF != ($1 == "rpath" ? 3 : 4) { exit 1 }' "$WORK/r/$n.rows"; then :; else bad "a tab in a load command's name"; fi
  "$TOOL" exports "$read_path" >"$WORK/i/$n.exp" 2>"$WORK/i/$n.experr" || bad "exports failed: $(head -3 "$WORK/i/$n.experr")"
  mach=no
  if awk -F'\t' 'NR > 1 && $1 == "x86_64" && $3 != "reexport" { s = $2; sub(/\.eh$/, "", s); print s }' "$WORK/i/$n.exp" | grep -Eq -f "$ERE"; then mach=yes; fi
  # Signed by Apple: exit 0, or 10.9.5's one-line verdict on a pristine v1 resource seal.
  sig_rc=0
  codesign --verify -R='anchor apple' "$sig_path" 2>"$WORK/i/$n.cs" || sig_rc=$?
  if [ "$sig_rc" -ne 0 ] && [ "$(cat "$WORK/i/$n.cs")" != "$sig_path: resource envelope is obsolete" ]; then
    bad "fails the signature check (codesign --verify -R='anchor apple' $sig_path exited $sig_rc: $(tr '\n' ' ' <"$WORK/i/$n.cs"))"
  fi
  sed "1s/MACHINERY\$/$mach/" "$WORK/r/$n.rows" >"$WORK/r/$n"
  rm -f "$WORK/r/$n.rows" "$WORK/i/$n" "$WORK/i/$n".*
}

require_host() {
  dyld=$(env | sed -n 's/^\(DYLD_[A-Za-z0-9_]*\)=.*/\1/p' | tr '\n' ' ')
  [ -z "$dyld" ] || fail "refusing to capture with dyld variables set: $dyld"
  [ "$(uname -s)" = Darwin ] && [ "$(sw_vers -productVersion)" = 10.9.5 ] &&
    [ "$(sw_vers -buildVersion)" = 13F1911 ] && [ "$(uname -m)" = x86_64 ] ||
    fail "the floor table is 10.9.5 13F1911 x86_64's; this host is $(uname -s) $(sw_vers -productVersion 2>/dev/null || :) $(sw_vers -buildVersion 2>/dev/null || :) $(uname -m)"
}

capture() {
  out= tool= reason= overrides= excludes= pending=
  while [ "$#" -gt 0 ]; do
    case "$1" in
      --output) [ "$#" -ge 2 ] && [ -z "$out" ] && [ -n "$2" ] || usage; out=$2; shift 2 ;;
      --tool) [ "$#" -ge 2 ] && [ -z "$tool" ] && [ -n "$2" ] || usage; tool=$2; shift 2 ;;
      --override)
        [ "$#" -ge 2 ] || usage
        case "$2" in /usr/lib/*=/*|/System/Library/*=/*) ;; *) usage "--override takes /usr/lib/... or /System/Library/...=/ABSOLUTE/BINARY" ;; esac
        case "$2" in *"$tab"*) usage "a tab in --override" ;; esac
        ! printf '%s\n' "$overrides" | grep -qF "${2%%=*}=" || usage "${2%%=*} is overridden twice"
        overrides="${overrides:+$overrides
}$2"
        shift 2 ;;
      --override-reason) [ "$#" -ge 2 ] && [ -z "$reason" ] && [ -n "$2" ] || usage; reason=$2; shift 2 ;;
      --exclude)
        [ "$#" -ge 2 ] || usage
        [ -z "$pending" ] || usage "--exclude $pending needs its --exclude-reason"
        case "$2" in /*) ;; *) usage "--exclude takes an absolute path" ;; esac
        case "$2" in *"$tab"*) usage "a tab in --exclude" ;; esac
        ! printf "%s\n" "$excludes" | cut -f1 | grep -qxF "$2" || usage "$2 is excluded twice"
        pending=$2; shift 2 ;;
      --exclude-reason)
        [ "$#" -ge 2 ] && [ -n "$2" ] || usage
        [ -n "$pending" ] || usage "--exclude-reason without an --exclude before it"
        case "$2" in *"$tab"*|*"$nl"*) usage "--exclude-reason is one line" ;; esac
        excludes="${excludes:+$excludes
}$pending$tab$2"
        pending=; shift 2 ;;
      *) usage ;;
    esac
  done
  [ -z "$pending" ] || usage "--exclude $pending needs its --exclude-reason"
  [ -n "$out" ] || usage
  [ -z "$overrides" ] || [ -n "$reason" ] || usage "an --override needs --override-reason"
  [ -z "$reason" ] || [ -n "$overrides" ] || usage "--override-reason without an --override"
  case "$reason" in *"$tab"*|*'
'*) usage "--override-reason is one line" ;; esac
  require_host
  find_tool
  [ ! -e "$out" ] && [ ! -L "$out" ] || fail "refusing an existing destination: $out"
  parent=$(dirname -- "$out")
  [ -d "$parent" ] || fail "no such directory: $parent"
  . "$ROOT/build/msc.sh"
  ERE="$SHIPYARD_SCRIPTS/cxxabi-machinery.txt"
  [ -f "$ERE" ] && [ -s "$ERE" ] || fail "no $ERE"
  PATH=/usr/bin:/bin:/usr/sbin:/sbin
  export PATH

  WORK=$(mktemp -d "$parent/.loads-floor.XXXXXX") || fail "cannot create beside $out"
  WORK=$(cd "$WORK" && pwd -P)
  trap 'rm -rf "$WORK"' EXIT
  mkdir "$WORK/r" "$WORK/e" "$WORK/i" "$WORK/fw" "$WORK/f"
  : >"$WORK/overrides"
  provenance="# sw_vers: $(sw_vers -productName) $(sw_vers -productVersion) $(sw_vers -buildVersion)
# captured: $(date -u +%Y-%m-%d)"
  if [ -n "$overrides" ]; then
    k=0
    while IFS= read -r ov; do
      k=$((k + 1))
      p=${ov%%=*} bin=${ov#*=}
      [ -f "$bin" ] && [ -r "$bin" ] || fail "override binary $bin is not a readable file"
      # BINARY is checked in place of PATH inside a private copy of PATH's framework, Info.plist and all.
      case $p in
        *.framework/*) fwk=${p%%.framework/*}.framework rel=${p#"$fwk"/} ;;
        *) fwk= rel=${p##*/} ;;
      esac
      dest="$WORK/fw/$k"
      mkdir "$dest"
      if [ -n "$fwk" ]; then
        [ -d "$fwk" ] || fail "no framework directory $fwk for $p"
        cp -R "$fwk" "$dest/" || fail "cannot copy $fwk"
        sig="$dest/${fwk##*/}/$rel"
        rm -f "$sig"
      else
        sig="$dest/$rel"
      fi
      cp "$bin" "$sig" || fail "cannot copy $bin"
      printf '%s\t%s\t%s\n' "$p" "$bin" "$sig" >>"$WORK/overrides"
      provenance="$provenance
# override: $p read from $bin, sha256 $(shasum -a 256 <"$bin" | cut -d' ' -f1): $reason"
    done <<EOF_OVERRIDES
$overrides
EOF_OVERRIDES
  fi
  if [ -n "$excludes" ]; then
    provenance="$provenance
$(printf '%s\n' "$excludes" | sed "s/^\([^$tab]*\)$tab/# exclude: \1: /")"
  fi
  if [ -n "$overrides$excludes" ]; then
    provenance="# interim: captured on a non-pristine host, with the overrides and exclusions below; a capture on a clean 10.9.5 host replaces it
$provenance
# the signature check ran with this host's codesign and Security.framework, not an override's binary"
  fi
  provenance="$provenance
# every image verified: codesign anchor apple"

  # Candidates, one per line, and whether `file` thinks each an x86_64 dylib (1) or other Mach-O (0).
  if [ -n "${LOADS_FLOOR_ONLY:-}" ]; then
    for p in $LOADS_FLOOR_ONLY; do
      [ -f "$p" ] || fail "LOADS_FLOOR_ONLY names $p, not a regular file"
      printf '%s\t1\n' "$p"
    done >"$WORK/cand"
  else
    odd=$(find /usr/lib /System/Library \( -name "*$tab*" -o -name "*$nl*" \) -print 2>/dev/null | head -3)
    [ -z "$odd" ] || fail "a path with a tab or newline, which a TSV row cannot hold: $odd"
    find /usr/lib /System/Library -type f -print0 2>/dev/null |
      xargs -0 -n 500 -P "$JOBS" sh -c 'file -0 "$@" >"$(mktemp "$0/f.XXXXXX")" 2>/dev/null || :' "$WORK/f"
    cat "$WORK/f"/f.* |
      tr '\000' '\001' |
      awk -F'\001' -v OFS='\t' '
        function flush() { if (name != "" && desc ~ /Mach-O/) print name, (desc ~ /Mach-O 64-bit dynamically linked shared library x86_64/) }
        NF == 2 { flush(); name = $1; desc = $2; next }
        { desc = desc "\n" $0 }
        END { flush() }' >"$WORK/cand"
    [ -s "$WORK/cand" ] || fail "file found no Mach-O under /usr/lib or /System/Library"
  fi
  # Overridden paths are captured; their binaries are not; excluded paths are not, and each exclusion must cover one.
  awk -F'\t' -v OFS='\t' 'FILENAME == ARGV[1] { bin[$2] = 1; p[$1] = 1; next }
    !($1 in bin) && !($1 in p) { print }
    END { for (x in p) print x, 1 }' "$WORK/overrides" "$WORK/cand" >"$WORK/cand2"
  printf '%s\n' "$excludes" | sed '/^$/d' >"$WORK/excludes"
  awk -F'\t' -v OFS='\t' -v unused="$WORK/unused" '
    FILENAME == ARGV[1] { ex[++n] = $1; next }
    { for (i = 1; i <= n; i++)
        if ($1 == ex[i] || (ex[i] ~ /\/$/ && index($1, ex[i]) == 1)) { used[i] = 1; next }
      print }
    END { for (i = 1; i <= n; i++) if (!used[i]) print ex[i] >unused }' "$WORK/excludes" "$WORK/cand2" |
    LC_ALL=C sort -t "$tab" -k1,1 >"$WORK/list"
  [ ! -s "$WORK/unused" ] || fail "an --exclude that covers no Mach-O file: $(tr "\n" " " <"$WORK/unused")"
  lost=$(awk -F'\t' 'FILENAME == ARGV[1] { l[$1] = 1; next } !($1 in l) { print $1 }' "$WORK/list" "$WORK/overrides")
  [ -z "$lost" ] || fail "an --exclude covers an --override path: $lost"
  cut -f2 "$WORK/list" >"$WORK/expect"
  export WORK TOOL="$tool" ERE
  cut -f1 "$WORK/list" | awk '{ print NR; print }' | tr '\n' '\000' |
    xargs -0 -n 2 -P "$JOBS" sh "$SELF" __image
  if ls "$WORK/e" | grep -q .; then
    cat "$WORK/e"/* >&2
    fail "refusing the capture: $(ls "$WORK/e" | wc -l | tr -d ' ') image(s) above"
  fi
  nimg=$(ls "$WORK/r" | wc -l | tr -d ' ')
  [ "$nimg" -gt 0 ] || fail "no x86_64 dylib found"
  # Every image's rows in order, then aliases: symlinks whose final target is an image's file.
  n=0
  while IFS= read -r p; do
    n=$((n + 1))
    [ ! -f "$WORK/r/$n" ] || cat "$WORK/r/$n"
  done <<EOF_LIST >"$WORK/rows"
$(cut -f1 "$WORK/list")
EOF_LIST
  awk -F'\t' '$1 == "image" { print $2 }' "$WORK/rows" | tr '\n' '\000' |
    xargs -0 stat -f "%d:%i$tab%N" >"$WORK/inodes"
  find /usr/lib /System/Library -type l -print0 2>/dev/null |
    xargs -0 stat -L -f "%d:%i$tab%N" 2>/dev/null >"$WORK/links" || :
  awk -F'\t' -v OFS='\t' 'FILENAME == ARGV[1] { if (!($1 in img)) img[$1] = $2; next }
    ($1 in img) { print "alias", $2, img[$1] }' "$WORK/inodes" "$WORK/links" >>"$WORK/rows"
  # Grouped by PATH alone; within a PATH, image, dep, rpath, alias, each kind in its original order.
  {
    printf 'drydock-floor\t1\n%s\n' "$provenance"
    printf 'os\t10.9.5\t13F1911\tx86_64\n'
    awk -F'\t' -v OFS='\t' '{ r = $1 == "image" ? 0 : $1 == "dep" ? 1 : $1 == "rpath" ? 2 : 3; print $2, r, NR, $0 }' "$WORK/rows" |
      LC_ALL=C sort -t "$tab" -k1,1 -k2,2n -k3,3n | cut -f4-
  } >"$WORK/floor.tsv"
  "$tool" loads --floor "$WORK/floor.tsv" "$ROOT/tests/fixture.macho" >/dev/null ||
    fail "loads refuses the table just captured"
  mv "$WORK/floor.tsv" "$out" || fail "cannot move the table into $out"
  echo "loads-floor: $nimg images into $out"
}

verify() {
  tool=
  while [ "$#" -gt 1 ]; do
    case "$1" in
      --tool) [ "$#" -ge 3 ] && [ -z "$tool" ] && [ -n "$2" ] || usage; tool=$2; shift 2 ;;
      *) usage ;;
    esac
  done
  [ "$#" = 1 ] || usage
  file=$1
  find_tool
  "$tool" loads --floor "$file" "$ROOT/tests/fixture.macho" >/dev/null || fail "$file: loads refuses it"
  awk -F'\t' '
    $1 == "image" && $2 == "/usr/lib/libc++abi.dylib" { abi = $4 }
    $1 == "image" && $2 == "/usr/lib/libc++.1.dylib" { cxx = $4 }
    $1 == "dep" && $2 == "/usr/lib/libc++.1.dylib" && $3 == "load" && $4 == "/usr/lib/libc++abi.dylib" { edge = 1 }
    END {
      if (abi != "yes") { print "/usr/lib/libc++abi.dylib has no image row with machinery yes"; bad = 1 }
      if (cxx != "no") { print "/usr/lib/libc++.1.dylib has no image row with machinery no"; bad = 1 }
      if (!edge) { print "/usr/lib/libc++.1.dylib has no load dep row naming /usr/lib/libc++abi.dylib"; bad = 1 }
      exit bad
    }' "$file" >&2 || fail "$file: refused (above)"
}

capture_exports() {
  out= tool= floor="$ROOT/reference/loads/floor.tsv"
  while [ "$#" -gt 0 ]; do
    case "$1" in
      --output) [ "$#" -ge 2 ] && [ -z "$out" ] && [ -n "$2" ] || usage; out=$2; shift 2 ;;
      --tool) [ "$#" -ge 2 ] && [ -z "$tool" ] && [ -n "$2" ] || usage; tool=$2; shift 2 ;;
      --floor) [ "$#" -ge 2 ] && [ -n "$2" ] || usage; floor=$2; shift 2 ;;
      *) usage ;;
    esac
  done
  [ -n "$out" ] || usage
  require_host
  find_tool
  [ -f "$floor" ] || fail "no floor table $floor"
  [ "$(head -1 "$floor")" = "$(printf 'drydock-floor\t1')" ] || fail "$floor is not a drydock-floor 1 table"
  [ ! -e "$out" ] && [ ! -L "$out" ] || fail "refusing an existing destination: $out"
  parent=$(dirname -- "$out")
  [ -d "$parent" ] || fail "no such directory: $parent"
  toolsha=$(shasum -a 256 <"$tool" | cut -d' ' -f1)
  caps=$("$tool" --capabilities 2>/dev/null | tr '\n' ';' | sed 's/;$//; s/;/; /g')
  PATH=/usr/bin:/bin:/usr/sbin:/sbin
  export PATH
  WORK=$(mktemp -d "$parent/.loads-floor.XXXXXX") || fail "cannot create beside $out"
  WORK=$(cd "$WORK" && pwd -P)
  trap 'rm -rf "$WORK"' EXIT
  # The floor's images in its order, and each one's override binary: its own "# override:" line.
  awk -F'\t' '$1 == "image" { print $2 }' "$floor" >"$WORK/images"
  if [ -n "${LOADS_FLOOR_ONLY:-}" ]; then
    for p in $LOADS_FLOOR_ONLY; do
      grep -qxF -- "$p" "$WORK/images" || fail "LOADS_FLOOR_ONLY names $p, which is not an image of $floor"
    done
    for p in $LOADS_FLOOR_ONLY; do printf '%s\n' "$p"; done >"$WORK/only"
    grep -xF -f "$WORK/only" "$WORK/images" >"$WORK/images.n" || :
    mv "$WORK/images.n" "$WORK/images"
  fi
  [ -s "$WORK/images" ] || fail "no image row in $floor"
  sed -n "s/^# override: \\(.*\\) read from \\(.*\\), sha256 \\([0-9a-f]\\{64\\}\\): .*/\\1$tab\\2$tab\\3/p" "$floor" >"$WORK/overrides"
  grep -c '^# override: ' "$floor" >"$WORK/nov" || :
  [ "$(wc -l <"$WORK/overrides" | tr -d ' ')" = "$(cat "$WORK/nov")" ] || fail "an # override: line of $floor that this script cannot read"
  while IFS="$tab" read -r p bin sha; do
    [ -f "$bin" ] && [ -r "$bin" ] || fail "override binary $bin (for $p) is not a readable file"
    [ "$(shasum -a 256 <"$bin" | cut -d' ' -f1)" = "$sha" ] || fail "override binary $bin is not the one $floor recorded (sha256 $sha)"
  done <"$WORK/overrides"
  # This host's images must be the floor's: the same install name, loads and rpaths, or the exports
  # read here are not the ones the floor's loads describe.
  : >"$WORK/host" ; : >"$WORK/absent"
  while IFS= read -r p; do
    read_path=$(awk -F'\t' -v p="$p" '$1 == p { print $2; exit }' "$WORK/overrides")
    [ -n "$read_path" ] || read_path=$p
    if [ ! -f "$read_path" ] || ! "$tool" info "$read_path" >"$WORK/info" 2>&1; then
      printf '%s\n' "$p" >>"$WORK/absent"; continue
    fi
    awk -v p="$p" -v OFS='\t' '
      NR == 1 { fat = / slices$/; on = !fat; next }
      fat && /^slice / { on = /^slice x86_64: / }
      /^resign / { on = 0 }
      !on { next }
      /^LC\[[0-9]+\] / { lc = $2; next }
      lc == "LC_ID_DYLIB" && /^  id=/ { print p, "image", substr($0, 6); next }
      /^  ordinal=[0-9]+ path=/ { k = lc == "LC_LOAD_DYLIB" ? "load" : lc == "LC_LOAD_WEAK_DYLIB" ? "weak" : \
          lc == "LC_REEXPORT_DYLIB" ? "reexport" : lc == "LC_LOAD_UPWARD_DYLIB" ? "upward" : "?"
        sub(/^  ordinal=[0-9]+ path=/, ""); dep[++nd] = k OFS $0; next }
      lc == "LC_RPATH" && /^  rpath=/ { rp[++nr] = substr($0, 9); next }
      END { for (i = 1; i <= nd; i++) print p, "dep", dep[i]; for (i = 1; i <= nr; i++) print p, "rpath", rp[i] }' "$WORK/info" >>"$WORK/host"
  done <"$WORK/images"
  awk -F'\t' -v OFS='\t' 'FILENAME == ARGV[1] { want[$0] = 1; next }
    !($2 in want) { next }
    $1 == "image" { print $2, "image", $3 }
    $1 == "dep" { print $2, "dep", $3, $4 }
    $1 == "rpath" { print $2, "rpath", $3 }' "$WORK/images" "$floor" >"$WORK/expect"
  { cat "$WORK/absent"; diff "$WORK/expect" "$WORK/host" | sed -n 's/^[<>] //p' | cut -f1; } | LC_ALL=C sort -u >"$WORK/differ"
  if [ -s "$WORK/differ" ]; then
    echo "loads-floor: this host's images are not $floor's, in $(wc -l <"$WORK/differ" | tr -d ' ') image(s), first:" >&2
    head -40 "$WORK/differ" | sed 's/^/  /' >&2
    fail "refusing to capture exports from a host that differs from the floor table's"
  fi
  : >"$WORK/rows"
  n=0
  while IFS= read -r p; do
    n=$((n + 1))
    read_path=$(awk -F'\t' -v p="$p" '$1 == p { print $2; exit }' "$WORK/overrides")
    [ -n "$read_path" ] || read_path=$p
    "$tool" exports "$read_path" >"$WORK/exp" 2>"$WORK/err" || fail "exports failed on $p: $(head -3 "$WORK/err")"
    # x86_64 rows, or a thin file's ("-"); a column the header does not name refuses the capture.
    awk -F'\t' -v p="$p" -v OFS='\t' '
      NR == 1 { for (i = 1; i <= NF; i++) col[$i] = i
                if (!(("arch" in col) && ("symbol" in col) && ("kind" in col) && ("weak" in col))) bad = 1
                next }
      bad { next }
      $col["arch"] == "x86_64" || $col["arch"] == "-" { print "export", p, $col["symbol"], $col["kind"], $col["weak"] }
      END { exit bad }' "$WORK/exp" >"$WORK/exp.rows" ||
      fail "exports on $p did not print the arch, symbol, kind and weak columns"
    LC_ALL=C sort "$WORK/exp.rows" >"$WORK/exp.sorted"
    [ -z "$(LC_ALL=C uniq -d "$WORK/exp.sorted" | head -1)" ] || fail "exports on $p printed a row twice"
    printf 'image\t%s\t%s\n' "$p" "$(wc -l <"$WORK/exp.sorted" | tr -d ' ')" >>"$WORK/rows"
    cat "$WORK/exp.sorted" >>"$WORK/rows"
  done <"$WORK/images"
  {
    printf 'drydock-exports\t1\n'
    grep '^#' "$floor"
    printf '# exports captured: %s\n' "$(date -u +%Y-%m-%d)"
    printf '# exports tool: drydock-macho-rewrite sha256 %s, capabilities: %s\n' "$toolsha" "$caps"
    printf '# exports images: those of %s, with its overrides, checked against this host; its signature check was not rerun\n' "${floor##*/}"
    cat "$WORK/rows"
  } >"$WORK/exports.tsv"
  gzip -9n <"$WORK/exports.tsv" >"$WORK/exports.gz" || fail "gzip failed"
  mv "$WORK/exports.gz" "$out" || fail "cannot move the table into $out"
  echo "loads-floor: $n images, $(grep -c '^export	' "$WORK/rows" | tr -d ' ') exports into $out"
}

verify_exports() {
  tool= floor="$ROOT/reference/loads/floor.tsv"
  while [ "$#" -gt 1 ]; do
    case "$1" in
      --tool) [ "$#" -ge 3 ] && [ -z "$tool" ] && [ -n "$2" ] || usage; tool=$2; shift 2 ;;
      --floor) [ "$#" -ge 3 ] && [ -n "$2" ] || usage; floor=$2; shift 2 ;;
      *) usage ;;
    esac
  done
  [ "$#" = 1 ] || usage
  file=$1
  [ -f "$file" ] || fail "$file: no such file"
  [ -f "$floor" ] || fail "no floor table $floor"
  V=$(mktemp -d "${TMPDIR:-/tmp}/loads-floor.XXXXXX") || fail "cannot make a temporary directory"
  trap 'rm -rf "$V"' EXIT
  gzip -dc <"$file" >"$V/t" 2>"$V/err" || fail "$file: not gzip: $(head -1 "$V/err")"
  # One member: the trailing ISIZE is the whole payload's size (mod 2^32); a second member's would not be.
  isize=$(tail -c 4 "$file" | od -An -tu1 | awk 'NR == 1 { print $1 + 256 * $2 + 65536 * $3 + 16777216 * $4 }')
  size=$(wc -c <"$V/t" | tr -d ' ')
  [ "$isize" = "$((size % 4294967296))" ] && [ "$(head -c 2 "$file" | od -An -tx1 | tr -d ' \n')" = 1f8b ] ||
    fail "$file: not one gzip member"
  [ "$(head -1 "$V/t")" = "$(printf 'drydock-exports\t1')" ] || fail "$file: the first line is not 'drydock-exports 1'"
  awk -F'\t' '$1 == "image" { print $2 }' "$floor" >"$V/images"
  LC_ALL=C awk -F'\t' -v c=/usr/lib/system/libsystem_c.dylib -v t=/System/Library/PrivateFrameworks/Safari.framework/Versions/A/Safari '
    FILENAME == ARGV[1] { want[++nw] = $0; next }
    function end_image() {
      if (cur != "" && seen != cnt) { print cur ": its image row says " cnt " exports, " seen " rows follow"; bad = 1 }
    }
    FNR == 1 { next }
    /^#/ { next }
    $1 == "image" {
      end_image()
      if (NF != 3 || $2 == "" || $3 == "") { print "line " FNR ": an image row is not PATH COUNT"; bad = 1; cur = ""; next }
      if ($3 !~ /^[0-9]+$/) { print "line " FNR ": " $2 ": the count is not a number"; bad = 1; cur = ""; next }
      if (++ni > nw || want[ni] != $2) { print "line " FNR ": " $2 " is not the floor'"'"'s image " ni " (" want[ni] ")"; bad = 1 }
      if ($2 in done) { print "line " FNR ": " $2 " has two image rows"; bad = 1 }
      done[$2] = 1; cur = $2; cnt = $3; seen = 0; last = ""; lastrow = ""
      next }
    $1 == "export" {
      if (NF != 5) { print "line " FNR ": not an export row of five fields"; bad = 1; next }
      if ($2 == "" || $3 == "" || $4 == "" || $5 == "") { print "line " FNR ": an empty field"; bad = 1; next }
      if ($2 != cur) { print "line " FNR ": " $2 " does not follow its image row"; bad = 1; next }
      if ($0 == lastrow) { print "line " FNR ": a row twice"; bad = 1 }
      if (last != "" && ($3 "") < (last "")) { print "line " FNR ": " $3 " is out of order"; bad = 1 }
      last = $3; lastrow = $0; seen++
      if ($2 == c && $3 == "_printf") p = 1
      if ($2 == c && $3 == "_clock_gettime") { print c " exports _clock_gettime, which 10.9 lacks"; bad = 1 }
      if ($2 == t && $3 == "_SafariMain") sm = 1
      next }
    { print "line " FNR ": not an image or export row"; bad = 1 }
    END {
      end_image()
      if (ni != nw) { print "the table has " ni " image rows, the floor " nw; bad = 1 }
      if (!p) { print c " does not export _printf"; bad = 1 }
      if (!sm) { print t " (a thin image) does not export _SafariMain"; bad = 1 }
      exit bad
    }' "$V/images" "$V/t" 2>&1 | head -5 >"$V/why"
  [ ! -s "$V/why" ] || { cat "$V/why" >&2; fail "$file: refused (above)"; }
}

JOBS=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)
[ "$#" -ge 1 ] || usage
cmd=$1; shift
case "$cmd" in
  capture) capture "$@" ;;
  verify) verify "$@" ;;
  capture-exports) capture_exports "$@" ;;
  verify-exports) verify_exports "$@" ;;
  __image) [ "$#" = 2 ] || usage; image "$@" ;;
  *) usage ;;
esac
