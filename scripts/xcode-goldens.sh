#!/bin/sh
# platform: macOS-only -- step A builds and runs shipyard's two Foundation host tools and plutil; --settings runs Xcode
# usage: scripts/xcode-goldens.sh [--retool] FIXTURE_DIR...
#        scripts/xcode-goldens.sh --from-source SRC.xcodeproj FIXTURE_DIR
#        scripts/xcode-goldens.sh --settings [--retool] FIXTURE_DIR...
#        scripts/xcode-goldens.sh --hmap-dump FILE.hmap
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
#
#        --settings records what Xcode itself says of each named fixture, which must hold a capture.txt:
#        `kind build|show|refuse`, `configurations C...` (the first is the one built) and, for kind build, one
#        `languages T LANG...` line per target of targets.txt naming the languages its x86_64 compiles are in.
#        The Xcode is DEVELOPER_DIR's, else xcode-select's. Each fixture is copied (or, holding a skeleton.txt,
#        laid out) to XCODE_GOLDENS_ROOT/settings/project/NAME, and every xcodebuild runs under `env -i` with
#        only HOME, PATH=/usr/bin:/bin:/usr/sbin:/sbin, TMPDIR and DEVELOPER_DIR, so no runner variable becomes
#        a setting. Its command-line overrides, the highest settings level and so part of every golden, are
#        exactly these, @BUILD@ being XCODE_GOLDENS_ROOT/settings/build/NAME:
#          SYMROOT=@BUILD@ OBJROOT=@BUILD@ CODE_SIGNING_ALLOWED=NO
#        For each target T and configuration C, `xcodebuild -project P -target T -configuration C
#        -showBuildSettings OVERRIDES`: its body (the lines under "Build settings for action build and target
#        T:") becomes golden.settings.T.C.txt, `NAME = value` lines (the value possibly empty), sorted bytewise.
#        Kind build then runs `xcodebuild -project P -target T -configuration C build -verbose OVERRIDES` for
#        the first configuration. Xcode's default ARCHS stand, so every arch compiles; for each language the
#        x86_64 CompileC command of T's one source in it becomes golden.flags.T.LANG.txt, one argument per line,
#        `@file` response files inlined, and these plumbing arguments removed (an output, dependency,
#        diagnostics-format, index-store or serialization argument; VALUE: the argument after it goes too;
#        a trailing *: any argument with that prefix):
#   drop: -o VALUE
#   drop: -MMD
#   drop: -MD
#   drop: -MT VALUE
#   drop: -MF VALUE
#   drop: -MQ VALUE
#   drop: -fmessage-length=*
#   drop: -fmacro-backtrace-limit=*
#   drop: -fdiagnostics-show-note-include-stack
#   drop: -fdiagnostics-show-option
#   drop: -fdiagnostics-format=*
#   drop: -fcolor-diagnostics
#   drop: -fno-color-diagnostics
#   drop: -index-store-path VALUE
#   drop: -index-unit-output-path VALUE
#   drop: --serialize-diagnostics VALUE
#        Every .hmap in T's TARGET_TEMP_DIR becomes golden.hmap.T.NAME.txt (NAME: the file's name less .hmap), as
#        --hmap-dump prints it. Kind refuse records only exit.settings, the -showBuildSettings status for its one
#        target and configuration; what Xcode printed is in the logs. Kinds build and show record exit.settings
#        0, and any xcodebuild failure there fails the run. A fixture's settings goldens are replaced only when
#        all of them were captured. In every golden the paths become tokens, longest first, each also in its
#        symlink-resolved form: @PROJECT@ (the copy), @BUILD@, @SDK@ (each SDKROOT Xcode printed, and xcrun's
#        macosx SDK path), @DEVELOPER@ (DEVELOPER_DIR). Nothing else is rewritten: HOME, USER and the like stay.
#        CATALOG.txt beside the fixtures is then rewritten from every settings golden there: each name
#        settings-empty's goldens print; each option name in the Xcode's .xcspec files under a specification
#        whose Identifier begins com.apple.compilers.llvm.clang; and each name any golden prints that some
#        .xcspec option names (so the fixtures' own variables stay out). Sorted bytewise, one name per line.
#        TOOLS' `Xcode VERSION=V BUILD=B` line names the Xcode the settings goldens came from; a capture with
#        another is refused unless --retool, which then requires every fixture holding a capture.txt to be
#        named. Each xcodebuild's output is kept in XCODE_GOLDENS_LOGS (default XCODE_GOLDENS_ROOT/settings/logs).
#        --hmap-dump prints a header map as `key<TAB>prefix<TAB>suffix` lines, sorted bytewise, reading clang's
#        documented layout: a 24-byte header (magic "pamh" little-endian or "hmap" big-endian, version 1,
#        reserved 0, string-table offset, entry count, bucket count a power of two, longest value) and that many
#        12-byte buckets of string-table offsets (key, prefix, suffix; key 0 an empty bucket), each string
#        NUL-terminated. Exit 1 on anything else, naming what.
set -eu
SELF=$(cd "$(dirname "$0")" && pwd)
. "$SELF/../tests/xcode/lib/skeleton.sh"
die() { echo "xcode-goldens: $*" >&2; exit 1; }
usage() {
  echo "usage: xcode-goldens.sh [--retool] FIXTURE_DIR... | --from-source SRC.xcodeproj FIXTURE_DIR" >&2
  echo "       xcode-goldens.sh --settings [--retool] FIXTURE_DIR... | --hmap-dump FILE.hmap" >&2
  exit 2
}
limit() {  # SECONDS CMD...: a hung tool fails the run, never a golden
  _l=$1; shift
  perl -e 'alarm shift; exec @ARGV or exit 127' "$_l" "$@"
}

hmap_dump() {  # FILE: prints its buckets, sorted
  python3 -I - "$1" <<'PY'
import struct, sys
path = sys.argv[1]
def fail(why):
    sys.stderr.write("xcode-goldens: %s: %s\n" % (path, why)); sys.exit(1)
try:
    data = open(path, "rb").read()
except OSError as e:
    fail("cannot read: %s" % e.strerror)
if len(data) < 24:
    fail("%d bytes, shorter than a header map's 24-byte header" % len(data))
if data[:4] == b"pamh": end = "<"
elif data[:4] == b"hmap": end = ">"
else: fail("magic %r is not a header map's" % data[:4])
version, reserved, strings, entries, buckets, maxlen = struct.unpack(end + "HHIIII", data[4:24])
if version != 1: fail("version %d, not 1" % version)
if reserved != 0: fail("reserved field %d, not 0" % reserved)
if buckets == 0 or buckets & (buckets - 1): fail("%d buckets, not a power of two" % buckets)
if 24 + 12 * buckets > len(data): fail("%d buckets run past the file's %d bytes" % (buckets, len(data)))
if strings > len(data): fail("string table at %d, past the file's %d bytes" % (strings, len(data)))
def string(off, what, b):
    start = strings + off
    if start >= len(data): fail("bucket %d's %s at string offset %d is past the file" % (b, what, off))
    nul = data.find(b"\0", start)
    if nul < 0: fail("bucket %d's %s at string offset %d is not NUL-terminated" % (b, what, off))
    try: s = data[start:nul].decode("utf-8")
    except UnicodeDecodeError: fail("bucket %d's %s is not UTF-8" % (b, what))
    if "\t" in s or "\n" in s: fail("bucket %d's %s holds a tab or newline" % (b, what))
    return s
rows = []
for b in range(buckets):
    key, prefix, suffix = struct.unpack(end + "III", data[24 + 12 * b:36 + 12 * b])
    if key == 0: continue
    rows.append("%s\t%s\t%s\n" % (string(key, "key", b), string(prefix, "prefix", b), string(suffix, "suffix", b)))
sys.stdout.buffer.write(b"".join(sorted(r.encode("utf-8") for r in rows)))
PY
}

case ${1:-} in
  --hmap-dump) [ $# -eq 2 ] || usage; hmap_dump "$2"; exit 0 ;;
  --settings) shift; MODE=settings ;;
  *) MODE=sources ;;
esac
RETOOL=0 SRC=
case ${1:-} in
  --retool) RETOOL=1; shift ;;
  --from-source) [ "$MODE" = sources ] && [ $# -eq 3 ] || usage; SRC=$(cd "$2" && pwd) || usage; shift 2 ;;
esac
[ $# -gt 0 ] || usage
ROOT=${XCODE_GOLDENS_ROOT:-${TMPDIR:-/tmp}/drydock-xcode-goldens}
mkdir -p "$ROOT"
ROOT=$(cd "$ROOT" && pwd -P)

FXROOT=
for f in "$@"; do
  [ -f "$f/project.xcodeproj/project.pbxproj" ] || [ -n "$SRC" ] || die "$f: no project.xcodeproj/project.pbxproj"
  [ -f "$f/targets.txt" ] || die "$f: no targets.txt"
  [ "$MODE" = sources ] || [ -f "$f/capture.txt" ] || die "$f: no capture.txt"
  p=$(cd "$f/.." && pwd)
  [ -z "$FXROOT" ] || [ "$FXROOT" = "$p" ] || die "the fixtures are not all in one directory ($FXROOT, $p)"
  FXROOT=$p
done
tools_others() {  # ERE: TOOLS' lines but those that ERE matches at their start
  [ ! -f "$FXROOT/TOOLS" ] || grep -Ev "^($1)" "$FXROOT/TOOLS" || :
}
tools_write() {  # ERE LINES: TOOLS with its lines that ERE matches at their start replaced by LINES, sorted bytewise
  { tools_others "$1"; printf '%s\n' "$2"; } | LC_ALL=C sort >"$FXROOT/TOOLS.new"
  mv "$FXROOT/TOOLS.new" "$FXROOT/TOOLS"
}
require_all_named() {  # TEST FIXTURE_DIR...: with --retool, each fixture TEST holds of must be named
  _test=$1; shift
  for d in "$FXROOT"/*/; do
    n=$(basename "$d") named=0
    $_test "$d" || continue
    for f in "$@"; do [ "$(basename "$f")" = "$n" ] && named=1; done
    [ "$named" = 1 ] || die "--retool regenerates every fixture, and $n is not named"
  done
}

if [ "$MODE" = settings ]; then
  command -v xcodebuild >/dev/null 2>&1 || die "no xcodebuild: --settings needs Xcode"
  DEV=${DEVELOPER_DIR:-$(xcode-select -p)} || die "no DEVELOPER_DIR and xcode-select names none"
  DEV=${DEV%/}
  [ -d "$DEV/Platforms/MacOSX.platform" ] || die "$DEV is not an Xcode's Developer directory (no MacOSX.platform)"
  xenv() { env -i HOME="$HOME" PATH=/usr/bin:/bin:/usr/sbin:/sbin TMPDIR="${TMPDIR:-/tmp}" DEVELOPER_DIR="$DEV" "$@"; }
  xenv xcodebuild -version >"$ROOT/xcode-version" 2>&1 || { cat "$ROOT/xcode-version" >&2; die "xcodebuild -version failed"; }
  xv=$(sed -n 's/^Xcode \([0-9][0-9.]*\)$/\1/p' "$ROOT/xcode-version")
  xb=$(sed -n 's/^Build version \([0-9A-Za-z]*\)$/\1/p' "$ROOT/xcode-version")
  [ -n "$xv" ] && [ -n "$xb" ] || { cat "$ROOT/xcode-version" >&2; die "cannot read the Xcode version and build"; }
  XCODE_NOW="Xcode VERSION=$xv BUILD=$xb"
  echo "xcode-goldens: $XCODE_NOW in $DEV"
  if [ -f "$FXROOT/TOOLS" ] && grep -q '^Xcode ' "$FXROOT/TOOLS" && ! grep -qxF "$XCODE_NOW" "$FXROOT/TOOLS"; then
    [ "$RETOOL" = 1 ] || die "$FXROOT/TOOLS names another Xcode than $XCODE_NOW; regenerate every settings golden with --retool"
  fi
  has_capture() { [ -f "$1/capture.txt" ]; }
  [ "$RETOOL" = 0 ] || require_all_named has_capture "$@"
  SDKX=$(xenv xcrun --sdk macosx --show-sdk-path) || die "xcrun finds no macosx SDK"
  LOGS=${XCODE_GOLDENS_LOGS:-$ROOT/settings/logs}
  mkdir -p "$LOGS" "$ROOT/settings/project" "$ROOT/settings/build" "$ROOT/settings/out"
  sed -n 's/^#   drop: //p' "$0" >"$ROOT/settings/drop.txt"
  [ -s "$ROOT/settings/drop.txt" ] || die "no drop: lines in $0's header"
  OVERRIDES='SYMROOT OBJROOT CODE_SIGNING_ALLOWED=NO'

  tokenise() {  # IN OUT: IN's paths as tokens, into OUT; PROJ, BLD, DEV and the lines of the file SDKS name them
    python3 -I - "$1" "$2" "$PROJ" "$BLD" "$DEV" "$SDKS" <<'PY'
import os, sys
src, dst, proj, bld, dev, sdks = sys.argv[1:7]
sdk = [l for l in open(sdks, encoding="utf-8").read().split("\n") if l]
pairs = []
for token, paths in (("@PROJECT@", [proj]), ("@BUILD@", [bld]), ("@SDK@", sdk), ("@DEVELOPER@", [dev])):
    for p in paths:
        if not p.startswith("/"): sys.exit("xcode-goldens: %s for %s is not an absolute path" % (p, token))
        for q in {p.rstrip("/"), os.path.realpath(p)}:
            if q != "": pairs.append((q, token))
pairs.sort(key=lambda pt: -len(pt[0]))
text = open(src, encoding="utf-8").read()
for path, token in pairs:
    text = text.replace(path, token)
open(dst, "w", encoding="utf-8").write(text)
PY
  }
  settings_body() {  # RAW TARGET OUT: the body of -showBuildSettings, NAME = value, sorted bytewise
    python3 -I - "$@" <<'PY'
import re, sys
raw, target, out = sys.argv[1:4]
def fail(why):
    sys.stderr.write("xcode-goldens: %s: %s\n" % (raw, why)); sys.exit(1)
lines = open(raw, encoding="utf-8").read().split("\n")
head = "Build settings for action build and target %s:" % target
at = [i for i, l in enumerate(lines) if l == head]
if len(at) != 1: fail("%d lines %r, not one" % (len(at), head))
if any(l.startswith("Build settings for action ") for i, l in enumerate(lines) if i != at[0]):
    fail("settings for more than one target or action")
rows, names = [], set()
for l in lines[at[0] + 1:]:
    if l == "": break
    m = re.match(r"^    ([A-Za-z_][A-Za-z0-9_]*) =(?: (.*))?$", l)
    if not m: fail("not a setting line: %r" % l)
    if m.group(1) in names: fail("%s printed twice" % m.group(1))
    names.add(m.group(1))
    rows.append(("%s = %s\n" % (m.group(1), m.group(2) or "")).encode("utf-8"))
if not rows: fail("no settings under %r" % head)
open(out, "wb").write(b"".join(sorted(rows)))
PY
  }
  setting_of() {  # BODY NAME: the value of NAME in a settings body
    sed -n "s/^$2 = //p" "$1"
  }
  compile_lines() {  # LOG TARGET DROP OUTDIR LANG...: OUTDIR/LANG.args per language, one argument per line
    python3 -I - "$@" <<'PY'
import os, re, shlex, sys
log, target, drop, outdir = sys.argv[1:5]
want = sys.argv[5:]
def fail(why):
    sys.stderr.write("xcode-goldens: %s: %s\n" % (log, why)); sys.exit(1)
LANGS = ("c", "objective-c", "c++", "objective-c++")
rules = []
for l in open(drop, encoding="utf-8").read().splitlines():
    f = l.split()
    if not f or len(f) > 2 or (len(f) == 2 and f[1] != "VALUE"): fail("bad drop: line %r" % l)
    rules.append((f[0], len(f) == 2))
lines = open(log, encoding="utf-8", errors="replace").read().split("\n")
found = {}
for i, l in enumerate(lines):
    if not l.startswith("CompileC "): continue
    m = re.match(r"^CompileC (.*) \(in target '(.*)' from project '(.*)'\)$", l)
    if not m: fail("a CompileC line without its target: %r" % l)
    if m.group(2) != target: fail("a CompileC for target %r in %r's build" % (m.group(2), target))
    try: words = shlex.split(m.group(1))
    except ValueError as e: fail("cannot split %r: %s" % (l, e))
    if len(words) < 5: fail("a CompileC line of %d words: %r" % (len(words), l))
    obj, src, variant, arch, lang = words[:5]
    if variant != "normal" or arch != "x86_64": continue
    if lang not in LANGS: fail("CompileC in language %r: %r" % (lang, l))
    if lang in found: fail("two x86_64 %s compiles in %s: %s and %s" % (lang, target, found[lang][0], src))
    cmds = []
    for b in lines[i + 1:]:
        if not b.startswith("    "): break
        try: argv = shlex.split(b.strip())
        except ValueError as e: fail("cannot split %r: %s" % (b, e))
        if argv and os.path.basename(argv[0]) in ("clang", "clang++"): cmds.append(argv)
    if len(cmds) != 1: fail("%d clang commands under %r, not one" % (len(cmds), l))
    found[lang] = (src, cmds[0])
if not found:
    fail("no x86_64 compile at all: does this Xcode's default ARCHS still hold x86_64? (see the build's settings)")
if sorted(found) != sorted(want):
    fail("x86_64 compiles in %s, but capture.txt names %s" % (" ".join(sorted(found)) or "no language", " ".join(sorted(want))))
for lang, (src, argv) in found.items():
    args, depth = [], 0
    pending = list(argv)
    while pending:
        a = pending.pop(0)
        if a.startswith("@") and len(a) > 1:
            if not os.path.isfile(a[1:]): fail("response file %s is not there" % a[1:])
            depth += 1
            if depth > 100: fail("response files nest past 100")
            try: pending = shlex.split(open(a[1:], encoding="utf-8").read()) + pending
            except ValueError as e: fail("cannot split response file %s: %s" % (a[1:], e))
            continue
        args.append(a)
    kept, skip = [], False
    for a in args:
        if skip: skip = False; continue
        hit = None
        for flag, value in rules:
            if (flag.endswith("*") and a.startswith(flag[:-1])) or a == flag: hit = (flag, value); break
        if hit:
            skip = hit[1]
            continue
        if "\n" in a: fail("an argument holds a newline: %r" % a)
        kept.append(a + "\n")
    if skip: fail("%s's command ends in an argument that takes a value" % lang)
    open(os.path.join(outdir, lang + ".args"), "w", encoding="utf-8").write("".join(kept))
PY
  }

  for fx in "$@"; do
    fx=$(cd "$fx" && pwd) n=$(basename "$fx")
    kind=$(sed -n 's/^kind //p' "$fx/capture.txt")
    configs=$(sed -n 's/^configurations //p' "$fx/capture.txt")
    case $kind in build | show | refuse) ;; *) die "$n: capture.txt's kind is '$kind', not build, show or refuse" ;; esac
    [ -n "$configs" ] || die "$n: capture.txt names no configurations"
    PROJ=$ROOT/settings/project/$n BLD=$ROOT/settings/build/$n O=$ROOT/settings/out/$n L=$LOGS/$n
    rm -rf "$PROJ" "$BLD" "$O" "$L"
    mkdir -p "$BLD" "$O" "$L"
    if [ -f "$fx/skeleton.txt" ]; then
      lay_skeleton "$fx" "$PROJ" || die "$n: could not lay out its skeleton"
    else
      mkdir -p "$PROJ" && cp -R "$fx/." "$PROJ/" || die "$n: could not copy it"
      rm -f "$PROJ"/golden.* "$PROJ"/exit.* "$PROJ/capture.txt" "$PROJ/targets.txt"
    fi
    PROJ=$(cd "$PROJ" && pwd -P) BLD=$(cd "$BLD" && pwd -P)
    set --  # the overrides; the loop over the fixtures has its list already
    for o in $OVERRIDES; do
      case $o in *=*) set -- "$@" "$o" ;; *) set -- "$@" "$o=$BLD" ;; esac
    done
    first=${configs%% *} status= SDKS=$O/sdks
    printf '%s\n' "$SDKX" >"$SDKS"
    while IFS= read -r t || [ -n "$t" ]; do
      case $t in '' | *[!A-Za-z0-9_-]*) die "$n: target name '$t' does not make a golden's file name" ;; esac
      for c in $configs; do
        rc=0
        (cd "$PROJ" && limit 300 env -i HOME="$HOME" PATH=/usr/bin:/bin:/usr/sbin:/sbin TMPDIR="${TMPDIR:-/tmp}" \
          DEVELOPER_DIR="$DEV" xcodebuild -project "$PROJ/project.xcodeproj" -target "$t" -configuration "$c" \
          -showBuildSettings "$@" </dev/null) >"$L/settings.$t.$c.out" 2>"$L/settings.$t.$c.err" || rc=$?
        [ "$rc" != 142 ] || die "$n: -showBuildSettings for $t $c ran past 300 seconds"
        if [ "$kind" = refuse ]; then
          [ -z "$status" ] || die "$n: a refusal fixture has one target and one configuration"
          status=$rc
          continue
        fi
        [ "$rc" = 0 ] || { cat "$L/settings.$t.$c.err" >&2; die "$n: -showBuildSettings for $t $c exited $rc"; }
        settings_body "$L/settings.$t.$c.out" "$t" "$O/settings.$t.$c.raw" || die "$n: no settings for $t $c"
        setting_of "$O/settings.$t.$c.raw" SDKROOT >>"$SDKS"
      done
      [ "$kind" = build ] || continue
      langs=$(sed -n "s/^languages $t //p" "$fx/capture.txt")
      [ -n "$langs" ] || die "$n: capture.txt names no languages for $t"
      rc=0
      (cd "$PROJ" && limit 900 env -i HOME="$HOME" PATH=/usr/bin:/bin:/usr/sbin:/sbin TMPDIR="${TMPDIR:-/tmp}" \
        DEVELOPER_DIR="$DEV" xcodebuild -project "$PROJ/project.xcodeproj" -target "$t" -configuration "$first" \
        build -verbose "$@" </dev/null) >"$L/build.$t.log" 2>&1 || rc=$?
      [ "$rc" = 0 ] || { tail -40 "$L/build.$t.log" >&2; die "$n: the build of $t $first exited $rc (log: $L/build.$t.log)"; }
      mkdir -p "$O/flags.$t"
      # shellcheck disable=SC2086 # langs is a list of words
      compile_lines "$L/build.$t.log" "$t" "$ROOT/settings/drop.txt" "$O/flags.$t" $langs || die "$n: $t's compile lines"
      ttd=$(setting_of "$O/settings.$t.$first.raw" TARGET_TEMP_DIR)
      [ -n "$ttd" ] && [ -d "$ttd" ] || die "$n: $t's TARGET_TEMP_DIR '$ttd' is not a directory after the build"
      nh=0
      for h in "$ttd"/*.hmap; do
        [ -f "$h" ] || continue
        hn=$(basename "$h" .hmap)
        case $hn in *[!A-Za-z0-9_+-]*) die "$n: header map name '$hn' does not make a golden's file name" ;; esac
        hmap_dump "$h" >"$O/hmap.$t.$hn.raw" || die "$n: $h is not a header map"
        nh=$((nh + 1))
      done
      [ "$nh" -gt 0 ] || die "$n: the build of $t wrote no .hmap in $ttd"
    done <"$fx/targets.txt"

    # Tokenise into the fixture: everything was captured, so its old settings goldens go.
    rm -f "$fx"/golden.settings.* "$fx"/golden.flags.* "$fx"/golden.hmap.* "$fx/exit.settings"
    for r in "$O"/settings.*.raw; do
      [ -f "$r" ] || continue
      b=$(basename "$r" .raw)
      tokenise "$r" "$fx/golden.$b.txt"
    done
    for d in "$O"/flags.*; do
      [ -d "$d" ] || continue
      t=${d##*/flags.}
      for a in "$d"/*.args; do tokenise "$a" "$fx/golden.flags.$t.$(basename "$a" .args).txt"; done
    done
    for r in "$O"/hmap.*.raw; do
      [ -f "$r" ] || continue
      tokenise "$r" "$fx/golden.$(basename "$r" .raw).txt"
    done
    if [ "$kind" = refuse ]; then [ -n "$status" ] || die "$n: no target"; echo "$status" >"$fx/exit.settings"; else echo 0 >"$fx/exit.settings"; fi
    echo "$n: $kind, exit.settings $(cat "$fx/exit.settings"), $(ls "$fx" | grep -c '^golden\.\(settings\|flags\|hmap\)\.') goldens"
  done

  # The catalog: every settings golden beside the fixtures, and the Xcode's .xcspec option names.
  ls "$FXROOT"/settings-empty/golden.settings.*.txt >/dev/null 2>&1 || die "no settings-empty goldens to seed CATALOG.txt"
  find "$(dirname "$DEV")" -name '*.xcspec' -type f >"$ROOT/settings/xcspecs" 2>/dev/null || :
  [ -s "$ROOT/settings/xcspecs" ] || die "no .xcspec files under $(dirname "$DEV")"
  : >"$ROOT/settings/specs.jsonl"
  while IFS= read -r f; do
    if xenv plutil -convert json -o "$ROOT/settings/spec.json" "$f" >"$ROOT/settings/plutil.log" 2>&1; then
      printf '%s\t' "$f" >>"$ROOT/settings/specs.jsonl"
      tr -d '\n' <"$ROOT/settings/spec.json" >>"$ROOT/settings/specs.jsonl"
      echo >>"$ROOT/settings/specs.jsonl"
    elif grep -q 'com\.apple\.compilers\.llvm\.clang' "$f"; then
      cat "$ROOT/settings/plutil.log" >&2; die "plutil cannot read $f, which names the clang compiler"
    else
      echo "xcode-goldens: skipped $f: plutil cannot read it" | tee -a "$LOGS/catalog.log" >&2
    fi
  done <"$ROOT/settings/xcspecs"
  python3 -I - "$ROOT/settings/specs.jsonl" "$FXROOT" >"$FXROOT/CATALOG.txt.new" <<'PY' || die "the catalog"
import glob, json, os, re, sys
specs, fxroot = sys.argv[1:3]
def fail(why):
    sys.stderr.write("xcode-goldens: catalog: %s\n" % why); sys.exit(1)
NAME = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
every, clang = set(), set()
def walk(node, path, inclang):
    if isinstance(node, list):
        for e in node: walk(e, path, inclang)
    elif isinstance(node, dict):
        ident = node.get("Identifier")
        here = inclang or (isinstance(ident, str) and ident.startswith("com.apple.compilers.llvm.clang"))
        for key in ("Options", "Properties"):
            opts = node.get(key)
            if not isinstance(opts, list): continue
            for o in opts:
                n = o.get("Name") if isinstance(o, dict) else None
                if not isinstance(n, str): continue
                if not NAME.match(n): fail("%s: option name %r is not a setting name" % (path, n))
                every.add(n)
                if here: clang.add(n)
        for k, v in node.items():
            if k not in ("Options", "Properties"): walk(v, path, here)
for line in open(specs, encoding="utf-8"):
    path, _, text = line.rstrip("\n").partition("\t")
    walk(json.loads(text), path, False)
if not clang: fail("no .xcspec names an option of com.apple.compilers.llvm.clang*")
def names(f):
    return {l.split(" = ", 1)[0] for l in open(f, encoding="utf-8").read().splitlines()}
empty, printed = set(), set()
for f in glob.glob(os.path.join(fxroot, "*", "golden.settings.*.txt")):
    ns = names(f)
    printed |= ns
    if os.path.basename(os.path.dirname(f)) == "settings-empty": empty |= ns
catalog = empty | clang | (printed & every)
sys.stdout.buffer.write(b"".join(sorted(n.encode() + b"\n" for n in catalog)))
PY
  mv "$FXROOT/CATALOG.txt.new" "$FXROOT/CATALOG.txt"
  tools_write 'Xcode ' "$XCODE_NOW"
  echo "xcode-goldens: CATALOG.txt holds $(wc -l <"$FXROOT/CATALOG.txt" | tr -d ' ') names; TOOLS names $XCODE_NOW"
  exit 0
fi

MOD=${SHIPYARD_MODULE_DIR:-/usr/local/mavergreen/shipyard/share/cmake/MavericksShipyard}
CC=${MAVERICKS_HOST_TOOLS_CC:-/usr/local/mavergreen/bin/clang-22}
CM=${CMAKE:-$(command -v shipyard-cmake || echo /usr/local/mavergreen/bin/shipyard-cmake)}
[ -f "$MOD/MavericksHostTools.cmake" ] || die "no MavericksHostTools.cmake in $MOD (set SHIPYARD_MODULE_DIR)"

digest=$(sed -n 's/^DIGEST=//p' "$MOD/components/mulle-xcode-to-cmake/version")
inputs_sha=$(shasum -a 256 "$MOD/tools/xcode-project-inputs.m" | cut -d' ' -f1)
[ ${#digest} = 40 ] && [ ${#inputs_sha} = 64 ] || die "cannot read the tools' identities from $MOD"
TOOLS_NOW=$(printf 'mulle-xcode-to-cmake DIGEST=%s\nxcode-project-inputs.m SHA256=%s' "$digest" "$inputs_sha")

if [ -f "$FXROOT/TOOLS" ] && [ "$(tools_others 'Xcode ')" != "$TOOLS_NOW" ]; then
  [ "$RETOOL" = 1 ] || die "$FXROOT/TOOLS names other tools than these; regenerate every golden with --retool"
fi
not_settings_only() { case $(basename "$1") in settings-*) return 1 ;; esac; }
[ "$RETOOL" = 0 ] || require_all_named not_settings_only "$@"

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

run_mulle() {  # PROJECT FIXTURE OUT: OUT gets stdout, OUT.rc the status
  _d=$1 _fx=$2 _out=$3
  set --
  while IFS= read -r t || [ -n "$t" ]; do set -- "$@" -t "$t"; done <"$_fx/targets.txt"
  _rc=0
  (cd "$(dirname "$_d")" && limit 300 "$MULLE" -r "$@" sexport "$_d") >"$_out" 2>"$_out.err" || _rc=$?
  echo "$_rc" >"$_out.rc"
}
run_inputs() {  # PROJECT FIXTURE OUT: OUT is the --output file, OUT.rc the status
  _p=$1 _fx=$2 _out=$3
  set --
  while IFS= read -r t || [ -n "$t" ]; do set -- "$@" --target "$t"; done <"$_fx/targets.txt"
  rm -f "$_out"
  _rc=0
  limit 300 "$INPUTS" --project "$_p" "$@" --output "$_out" >"$_out.log" 2>&1 || _rc=$?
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
tools_write 'mulle-xcode-to-cmake |xcode-project-inputs\.m ' "$TOOLS_NOW"
