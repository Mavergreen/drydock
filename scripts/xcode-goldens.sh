#!/bin/sh
# platform: macOS-only -- builds and runs shipyard's two Foundation host tools and plutil
# usage: scripts/xcode-goldens.sh [--retool] FIXTURE_DIR...
#        scripts/xcode-goldens.sh --from-source SRC.xcodeproj FIXTURE_DIR
#        Records what the real tools make of each fixture under tests/xcode/fixtures, for the Xcode project
#        reader's tests (tests/xcode_goldens_test.sh states the files). Builds mulle-xcode-to-cmake and
#        mavericks-xcode-inputs with shipyard's mavericks_build_host_tools under XCODE_GOLDENS_ROOT (default
#        $TMPDIR/drydock-xcode-goldens), lays out the fixture's skeleton there, and runs each tool as shipyard's
#        mavericks_export_xcode_sources does: mulle from the project's directory with the project's absolute
#        path, `-r -t T... sexport`; inputs with `--project --target T... --output`. Each tool's exit status is
#        recorded, and its output even on failure; golden.inputs.json is removed when inputs wrote no file.
#        plutil's reading goes through scripts/plist-canon.py; where plutil refuses, exit.plist holds its status.
#        Goldens are regenerated, never edited: the fixtures' TOOLS file names the mulle DIGEST and the SHA-256
#        of xcode-project-inputs.m, and a run whose tools differ is refused unless --retool is given, which
#        also requires every fixture to be named, so no golden is left from other tools.
#        --from-source copies SRC.xcodeproj/project.pbxproj into the fixture and writes its skeleton.txt from
#        the paths inputs resolves in SRC's tree (products aside), then records as above, and checks that both
#        tools say the same of SRC's tree as of the skeleton.
#        SHIPYARD_MODULE_DIR (default: the installed shipyard's), MAVERICKS_HOST_TOOLS_CC (default clang-22)
#        and CMAKE (default shipyard-cmake) choose the tools. Exit 1 on any failure, 2 on a usage error.
set -eu
SELF=$(cd "$(dirname "$0")" && pwd)
. "$SELF/../tests/xcode/lib/skeleton.sh"
die() { echo "xcode-goldens: $*" >&2; exit 1; }
usage() { echo "usage: xcode-goldens.sh [--retool] FIXTURE_DIR... | --from-source SRC.xcodeproj FIXTURE_DIR" >&2; exit 2; }
RETOOL=0 SRC=
case ${1:-} in
  --retool) RETOOL=1; shift ;;
  --from-source) [ $# -eq 3 ] || usage; SRC=$(cd "$2" && pwd) || usage; shift 2 ;;
esac
[ $# -gt 0 ] || usage

MOD=${SHIPYARD_MODULE_DIR:-/usr/local/mavergreen/shipyard/share/cmake/MavericksShipyard}
CC=${MAVERICKS_HOST_TOOLS_CC:-/usr/local/mavergreen/bin/clang-22}
CM=${CMAKE:-$(command -v shipyard-cmake || echo /usr/local/mavergreen/bin/shipyard-cmake)}
ROOT=${XCODE_GOLDENS_ROOT:-${TMPDIR:-/tmp}/drydock-xcode-goldens}
[ -f "$MOD/MavericksHostTools.cmake" ] || die "no MavericksHostTools.cmake in $MOD (set SHIPYARD_MODULE_DIR)"
mkdir -p "$ROOT"
ROOT=$(cd "$ROOT" && pwd -P)

digest=$(sed -n 's/^DIGEST=//p' "$MOD/components/mulle-xcode-to-cmake/version")
inputs_sha=$(shasum -a 256 "$MOD/tools/xcode-project-inputs.m" | cut -d' ' -f1)
[ ${#digest} = 40 ] && [ ${#inputs_sha} = 64 ] || die "cannot read the tools' identities from $MOD"
TOOLS_NOW=$(printf 'mulle-xcode-to-cmake DIGEST=%s\nxcode-project-inputs.m SHA256=%s' "$digest" "$inputs_sha")

FXROOT=
for f in "$@"; do
  [ -f "$f/project.xcodeproj/project.pbxproj" ] || [ -n "$SRC" ] || die "$f: no project.xcodeproj/project.pbxproj"
  [ -f "$f/targets.txt" ] || die "$f: no targets.txt"
  p=$(cd "$f/.." && pwd)
  [ -z "$FXROOT" ] || [ "$FXROOT" = "$p" ] || die "the fixtures are not all in one directory ($FXROOT, $p)"
  FXROOT=$p
done
if [ -f "$FXROOT/TOOLS" ] && [ "$(cat "$FXROOT/TOOLS")" != "$TOOLS_NOW" ]; then
  [ "$RETOOL" = 1 ] || die "$FXROOT/TOOLS names other tools than these; regenerate every golden with --retool"
fi
if [ "$RETOOL" = 1 ]; then
  for d in "$FXROOT"/*/; do
    n=$(basename "$d") named=0
    for f in "$@"; do [ "$(basename "$f")" = "$n" ] && named=1; done
    [ "$named" = 1 ] || die "--retool regenerates every fixture, and $n is not named"
  done
fi

cat >"$ROOT/tools.cmake" <<'EOF'
cmake_minimum_required(VERSION 3.19)
list(APPEND CMAKE_MODULE_PATH "${MODULE_DIR}")
include(MavericksHostTools)
mavericks_build_host_tools(dir OUTPUT_ROOT "${OUTPUT_ROOT}" COMPILER "${COMPILER}")
file(WRITE "${RESULT}" "${dir}")
EOF
"$CM" -DMODULE_DIR="$MOD" -DCOMPILER="$CC" -DOUTPUT_ROOT="$ROOT/host-tools" -DRESULT="$ROOT/bin" -P "$ROOT/tools.cmake" \
  >"$ROOT/tools.log" 2>&1 || { cat "$ROOT/tools.log" >&2; die "the host tools did not build"; }
BIN=$(cat "$ROOT/bin")
MULLE=$BIN/mulle-xcode-to-cmake INPUTS=$BIN/mavericks-xcode-inputs
[ -x "$MULLE" ] && [ -x "$INPUTS" ] || die "no tools in $BIN"
limit() { perl -e 'alarm shift; exec @ARGV or exit 127' 300 "$@"; }  # a hung tool fails the run, never a golden

run_mulle() {  # PROJECT FIXTURE OUT: OUT gets stdout, OUT.rc the status
  _d=$1 _fx=$2 _out=$3
  set --
  while IFS= read -r t || [ -n "$t" ]; do set -- "$@" -t "$t"; done <"$_fx/targets.txt"
  _rc=0
  (cd "$(dirname "$_d")" && limit "$MULLE" -r "$@" sexport "$_d") >"$_out" 2>"$_out.err" || _rc=$?
  echo "$_rc" >"$_out.rc"
}
run_inputs() {  # PROJECT FIXTURE OUT: OUT is the --output file, OUT.rc the status
  _p=$1 _fx=$2 _out=$3
  set --
  while IFS= read -r t || [ -n "$t" ]; do set -- "$@" --target "$t"; done <"$_fx/targets.txt"
  rm -f "$_out"
  _rc=0
  limit "$INPUTS" --project "$_p" "$@" --output "$_out" >"$_out.log" 2>&1 || _rc=$?
  echo "$_rc" >"$_out.rc"
}
fail_signal() {  # RC WHAT: the alarm's status is a hung tool, not a golden; a crash is the tool's answer, recorded
  [ "$1" != 142 ] || die "$2 ran past 300 seconds; not recording it"
}

if [ -n "$SRC" ]; then
  fx=$1
  mkdir -p "$fx/project.xcodeproj"
  cp "$SRC/project.pbxproj" "$fx/project.xcodeproj/project.pbxproj"
  run_inputs "$SRC" "$fx" "$ROOT/source.json"
  [ "$(cat "$ROOT/source.json.rc")" = 0 ] || die "inputs refused $SRC: $(cat "$ROOT/source.json.log")"
  sdir=$(dirname "$SRC")
  python3 -I -c '
import json, sys
seen = set()
for t in json.load(open(sys.argv[1]))["targets"].values():
    for phase in t.values():
        for e in phase:
            if e["kind"] != "product" and e["path"] not in seen:
                seen.add(e["path"]); print(e["path"])
' "$ROOT/source.json" | LC_ALL=C sort | while IFS= read -r p; do
    if [ -d "$sdir/$p" ]; then printf '%s/\n' "$p"; else printf '%s\n' "$p"; fi
  done >"$fx/skeleton.txt"
  [ -s "$fx/skeleton.txt" ] || die "inputs resolved no paths in $SRC"
fi

for fx in "$@"; do
  fx=$(cd "$fx" && pwd) n=$(basename "$fx")
  W=$ROOT/run/$n
  rm -rf "$W" "$ROOT/run/$n.json"*
  lay_skeleton "$fx" "$W" || die "$n: could not lay out its skeleton"
  P=$W/project.xcodeproj
  run_mulle "$P" "$fx" "$ROOT/run/$n.export"
  run_inputs "$P" "$fx" "$ROOT/run/$n.json"
  fail_signal "$(cat "$ROOT/run/$n.export.rc")" "$n: mulle-xcode-to-cmake"
  fail_signal "$(cat "$ROOT/run/$n.json.rc")" "$n: mavericks-xcode-inputs"
  prc=0
  plutil -convert xml1 -o "$ROOT/run/$n.xml" "$P/project.pbxproj" >"$ROOT/run/$n.plutil.log" 2>&1 || prc=$?
  if [ "$prc" = 0 ]; then
    python3 -I "$SELF/plist-canon.py" <"$ROOT/run/$n.xml" >"$ROOT/run/$n.plist.txt" || die "$n: plist-canon.py failed"
  fi
  if [ -n "$SRC" ]; then
    run_mulle "$SRC" "$fx" "$ROOT/source.export"
    cmp -s "$ROOT/source.export" "$ROOT/run/$n.export" && cmp -s "$ROOT/source.export.rc" "$ROOT/run/$n.export.rc" ||
      die "$n: mulle says otherwise of $SRC's tree than of the skeleton"
    cmp -s "$ROOT/source.json" "$ROOT/run/$n.json" && cmp -s "$ROOT/source.json.rc" "$ROOT/run/$n.json.rc" ||
      die "$n: inputs says otherwise of $SRC's tree than of the skeleton"
  fi
  # cat, not cp: Foundation tags its file with an xattr, which cp carries into a ._ file on a volume without them
  cat "$ROOT/run/$n.export" >"$fx/golden.export.txt"
  cat "$ROOT/run/$n.export.rc" >"$fx/exit.export"
  cat "$ROOT/run/$n.json.rc" >"$fx/exit.inputs"
  if [ -e "$ROOT/run/$n.json" ]; then cat "$ROOT/run/$n.json" >"$fx/golden.inputs.json"; else rm -f "$fx/golden.inputs.json"; fi
  if [ "$prc" = 0 ]; then
    cat "$ROOT/run/$n.plist.txt" >"$fx/golden.plist.txt"; rm -f "$fx/exit.plist"
  else
    echo "$prc" >"$fx/exit.plist"; rm -f "$fx/golden.plist.txt"
  fi
  echo "$n: export $(cat "$fx/exit.export"), inputs $(cat "$fx/exit.inputs"), plutil $prc"
done
printf '%s\n' "$TOOLS_NOW" >"$FXROOT/TOOLS"
