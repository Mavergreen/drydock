#!/bin/sh
# platform: macOS-only -- native Apple compiler, the pinned SDKs and libclang for generation
#   usage: objc-reference-set.sh capture --output NEW_DIR [--recipe FILE] [--diagnostic] [--tool PATH]
#                                        [--floor-framework-override NAME=BINARY --override-reason TEXT]
#          objc-reference-set.sh capture-tool --output FILE
#          objc-reference-set.sh dyld-check   (environment lines on stdin)
#          objc-reference-set.sh build --clang-prefix PREFIX --output NEW_DIR [--recipe FILE] [--runtime CAPTURE_DIR]
#                                      [--floor-header FILE]... [--newer-header FILE]...
#                                      [--floor-sdk DIR] [--newer-sdk DIR]
#          objc-reference-set.sh verify [--recipe FILE] REF_DIR
#          objc-reference-set.sh lookup REF_DIR CLASS KIND SELECTOR
#          objc-reference-set.sh coverage [--recipe FILE] REF_DIR SDK_ROOT floor|newer
#          objc-reference-set.sh units [--recipe FILE] [--owners FILE] SDK_DIR floor|newer
#          objc-reference-set.sh diff OLD_DIR NEW_DIR
#          objc-reference-set.sh overlay --recipe FILE --clang-prefix PREFIX --references REF_DIR --output NEW_DIR
#          objc-reference-set.sh overlay-verify --recipe FILE --clang-prefix PREFIX --references REF_DIR OVERLAY_DIR
#          The versioned Objective-C reference set: SDK declaration facts from the pinned floor (10.9)
#          and newer (11.3) SDKs, and a runtime capture from a real clean floor host, bound together by
#          manifest.json. Apple bytes never enter it, only derived facts and the identities of what
#          they were derived from.
#          Every reviewed input comes from a recipe, --recipe FILE, by default the committed
#          reference/objc-recipes/mavericks-10.9.recipe. A recipe is data, read and never sourced: one
#          KEY VALUE per line (a single space between them, the value to the end of the line), a key
#          repeated for a list, a line starting with # a comment. The keys: name; floor-os, floor-build
#          and floor-arch, the floor host's identity; floor-image, each image of the reviewed closure;
#          floor-image-exclusion PATH REASON, a floor-image the capture does not load (REASON the rest of the
#          line), which must name a floor-image line;
#          floor-sdk-arch and newer-sdk-arch, the arch whose pinned SDK each side parses; floor-header and
#          newer-header, each header of the side's one translation unit, relative to its SDK (or absolute,
#          for fixtures);
#          initialize-change, root-selector, root-exception, behavior-class and behavior-selector, each a
#          member of that reviewed list; root-subset, one line per selector (SELECTOR KINDS CLASS...);
#          absent-target (CLASS KIND SELECTOR); and floor-framework-override (NAME=BINARY), as the
#          option. floor-parse-target and newer-parse-target name each side's clang target triple, by default
#          x86_64-apple-macos10.9. What
#          units reads, SIDE floor or newer and each path SDK-relative: unit-exclusion SIDE UNIT REASON and
#          header-exclusion SIDE HEADER REASON (REASON the rest of the line); unit-headers SIDE UNIT
#          HEADER..., a unit's header list in parse order in place of its default; unit-include SIDE UNIT
#          DIR, an SDK directory added (-I) to that unit's translation unit alone; unit-context SIDE UNIT
#          HEADER, a header of another parsed unit imported before the unit's own (in recipe order), which
#          stays its owner's (both may be given more than once for a unit); usr-include-unit SIDE
#          PREFIX DYLIB, the usr/include file or directory PREFIX whose headers belong to the unit DYLIB
#          (usr/lib/NAME.dylib); out-of-scope SIDE PREFIX REASON, an SDK-relative file or directory
#          whose .h files are outside the public set (System/iOSSupport, a non-current version). All but floor-header, newer-header, initialize-change, root-subset,
#          floor-framework-override, the parse targets and what units reads are required, and name, the floor
#          identity, the SDK arches, the parse targets and absent-target are given once. Each value has one form (a selector, a class, an absolute image
#          path, a path without .. and so on); a recipe with an unknown key, a missing or repeated one, a
#          line given twice, a second line for one SIDE and UNIT, HEADER or PREFIX (but unit-include and
#          unit-context), a control character
#          (a tab among them) in a value, or a value outside its key's form (a path outside it named) is
#          refused whole.
#          capture runs tools/objc-runtime-inventory.m on the recipe's floor host with its image
#          closure (each floor-image but the excluded, which the tool first loads in a fresh run of itself,
#          after the images it already loaded, and refuses by name if that child crashes, fails or hangs),
#          root selectors, behavior classes and
#          selectors and absent target, and writes
#          NEW_DIR/{floor-runtime.tsv,cluster-witnesses.json}. It refuses a DYLD_* environment before
#          building anything; the tool refuses everything else it documents. --diagnostic keeps an
#          unclean host's capture for inspection; build never accepts one.
#          --floor-framework-override is the one sanctioned exception, for a floor host whose system
#          framework NAME was replaced (on the reference host AquaTransport replaced Security): BINARY
#          (there, the preserved Security.original) goes into a private copy of the system
#          framework in the work directory, must verify there as Apple-signed code, and is loaded
#          through DYLD_FRAMEWORK_PATH set by this wrapper alone; the tool then proves it loaded
#          from that copy with the recorded SHA-256 and that no system copy or injected image did.
#          The override, its source, hash, signature and the reason go into the manifest. The
#          recipe's overrides join the option's; either needs --override-reason. capture-tool only builds the
#          tool (the tests drive it with fixtures), at FILE, and writes FILE.identity beside it: its
#          tool-source-sha256, tool-compiler and host-sdk-sha256, one KEY VALUE per line, as capture
#          records them. capture --tool PATH uses such a tool, built on another host, in place of
#          building one (a floor host without a compiler or network): PATH must be an executable file
#          with PATH.identity beside it naming exactly those three, its tool-source-sha256 this
#          checkout's tool source; the capture records that identity, as it records its own build's.
#          dyld-check applies capture's DYLD_* refusal
#          to NAME=VALUE lines on stdin: a SIP host strips DYLD_* from any protected exec, /bin/sh
#          included, so the tests show it an environment that way.
#          build writes NEW_DIR/{floor-sdk.tsv,floor-signatures.tsv,floor-functions.tsv,newer-sdk.tsv,
#          newer-signatures.tsv,manifest.json}, plus coverage.tsv when a side parses units (below), and
#          floor-runtime.tsv and cluster-witnesses.json when
#          --runtime names a capture that is production, clean, schema 2 (its image-dep rows: a schema-1 capture
#          has none and must be recaptured), from the recipe's floor identity and from the
#          current tool source, whose classes changed by +initialize are exactly the recipe's initialize-change,
#          and whose R1 witness exceptions are exactly its root-exception for every root selector and kind,
#          but for the selectors and kinds of a root-subset, each held exactly to its own recorded set
#          (the manifest records them as root_exceptions and root_subset_exceptions), and whose framework
#          overrides (NAME=SOURCE) are exactly the recipe's floor-framework-override list, and whose required
#          images are exactly the recipe's floor-images but the excluded. When the floor side parses units,
#          each parsed floor unit's image must be a floor-image: a framework unit's is its binary
#          /UNIT/Versions/Current/NAME (NAME the bundle name without .framework) resolved on this host, a
#          dylib unit's /DYLIB. One this host lacks (a headers-only framework) needs a floor-image-exclusion,
#          as does one the capture cannot load; each unit without either, and each floor-image no parsed unit
#          has, is refused by name. A floor-framework-override NAME stands in for the image of the unit
#          System/Library/Frameworks/NAME.framework. The manifest's runtime block lists image_exclusions, {path, reason}
#          sorted by path, when the floor side parses units or the recipe has one.
#          The manifest names the recipe as recipe {name, sha256}, and each SDK side with a header list
#          lists as reached_headers every header below its SDK the parse entered (the producer reports
#          them), resolved and SDK-relative, sorted: what the facts can speak for.
#          Without --runtime the manifest says runtime "not-captured": the runtime facts, the R1 root
#          witness among them, are then absent, and absent evidence cannot close anything. A side with a
#          header list, the recipe's floor-header or newer-header lines or the --*-header options that
#          replace them (fixtures), parses it as one translation unit. A side without one parses each unit
#          units lists with STATUS parse on its own, in units order, its unit-context headers and then its
#          header list in order, with its unit-include directories: any parse
#          error refuses the build, naming the unit, the header and the first diagnostic, and so does a
#          unit including a file outside the SDK and the compiler resource directory; what units says on
#          stderr (each framework with no headers) is passed on. The units' facts, signatures and
#          functions merge as sets; a row identity (diff's KEY) that two units declare with different
#          rows is refused, naming the file, the KEY and both units, but for function rows that differ
#          only in source, which merge to the least source in byte order (as one translation unit's
#          redeclarations do). Its coverage goes into
#          coverage.tsv, "# objc-coverage 1" then SIDE, UNIT, HEADER, STATUS, REASON, TAB-separated and
#          sorted: UNIT, HEADER, reached, - for each SDK header a parse entered, UNIT the one holding it
#          (units --owners); UNIT, HEADER, excluded, REASON for each header-exclusion (UNIT - for a
#          usr/include header no prefix maps); UNIT, -, unit-excluded, REASON for each excluded unit;
#          -, PREFIX, out-of-scope, REASON for each out-of-scope prefix.
#          Coverage is a proof: a header a parsed unit holds that is neither reached nor excluded, a
#          reached header no unit holds, and a header-exclusion a parse reaches (an exclusion that does
#          nothing) each refuse the build, every one named. In place of headers and reached_headers such
#          a side's manifest block counts its units (all units lists), headers_reached, headers_excluded,
#          out_of_scope_headers (the .h files its out-of-scope prefixes match) and non_h_headers, the files not named .h physically below a unit's Headers/ or usr/include,
#          outside what this map proves. When both sides parse units the manifest counts the covered set,
#          the units either side parses, a framework known across sides by its bundle name
#          (NAME.framework, wherever it sits) and a dylib by its path: covered_units, floor_only_units,
#          newer_only_units and both_units. Each side parses for its parse target, recorded as its parsed_target.
#          --floor-sdk and --newer-sdk replace a side's pinned SDK with a tree (fixtures), recorded as
#          archive fixture with archive_sha256 -. The signature companions are schema 2; the floor
#          side alone also writes the C prototype catalog (floor-functions.tsv, "# objc-functions 1"):
#          every function its parse declares, outside the compiler's own resource headers. Beside it goes
#          floor-functions-builtin.tsv, the same five columns, copied verbatim from the committed
#          reference/objc and never generated: the reviewed runtime calls the compiler emits, which no
#          header declares. A name in both catalogs is refused (verify, and the analyzer's loader).
#          Each SDK is identified by its pinned archive's SHA-256 (recomputed from the cached archive) and a digest
#          of its extracted header tree, so a cache edited after extraction does not keep the pin's name. The digest
#          is drydock-objc's (evidence --sdk-digest-only), the one analyze checks sdk: citations against; build
#          runs the drydock-objc that DRYDOCK_OBJC names.
#          The extractor identity names, and digests, only the compiler resource headers the parse
#          consumed (the producer reports them): host packages that ship different extra headers
#          (clang22-cross adds arm_*.h) are the same input, and an edit to a consumed one is not.
#          verify recomputes every hash and row count the manifest lists and refuses an unlisted file,
#          a schema-2 floor-runtime.tsv without image-dep rows or with one that names an image the capture lacks
#          or a kind other than load, weak, reexport or upward (each perhaps -absent), a schema-2 witness row whose
#          class and image (column 7) are no class definition, image-dep rows in a schema-1 one,
#          a coverage.tsv row outside its form (a reached row's REASON is -, an excluded one's is not),
#          unsorted rows, a side whose rows disagree with its headers_reached or headers_excluded, and a
#          manifest with a units-mode side (one counting headers_reached) that does not list coverage.tsv,
#          or one listing it with none;
#          given --recipe, it also refuses a manifest that names another recipe's SHA-256.
#          lookup prints what the reference says about CLASS KIND SELECTOR: one floor-sdk, one
#          floor-runtime and one newer-sdk line. It is a reading aid for reviewers and tests, not the
#          classifier: it walks declared superclasses only and treats protocol members as declarations.
#          coverage prints, for the side's SDK tree under SDK_ROOT (the directory its archive name
#          names, without .tar.xz; SDK_ROOT itself for a fixture side), one row per unit: UNIT, its .h
#          files, how many of them the side reached, and the first in byte order it did not (or -),
#          TAB-separated and sorted by UNIT. A unit is the innermost NAME.framework holding the file,
#          else the file's directory. A reached header missing from that tree is refused: the tree is
#          not the one parsed. For a side with coverage.tsv rows it reads them, and runs units over the
#          tree under --recipe FILE (by default the committed recipe), which must be the one the
#          manifest names. Every row must be what that run gives: a reached row's UNIT the header's
#          owner, the unit-excluded, excluded and out-of-scope rows exactly units' excluded units and
#          the recipe's exclusions with their reasons, and every header a parsed unit holds a row; each
#          difference is refused, named. That a reached header was reached only a rebuild can show.
#          units prints, for the side's SDK tree at SDK_DIR, one row per public unit, sorted (LC_ALL=C):
#          UNIT, KIND (framework or dylib), STATUS (parse, or excluded by a unit-exclusion) and DETAIL (its
#          header list, space-separated, or the reason), TAB-separated. A framework unit is a NAME.framework
#          under System/Library/Frameworks, or reached through a unit's Frameworks/, whose current version
#          has Headers/ (through Headers or Versions/Current/Headers); one that is a symlink is the unit it
#          resolves to, and one with no headers either way is named on stderr as "no headers". Its default
#          list is Headers/NAME.h (in any case), if present, then the other .h files physically below its
#          current Headers/, sorted. A dylib unit's default
#          list is every .h physically in usr/include whose longest matching usr-include-unit prefix maps
#          to it, sorted. Headers are named resolved; a header-exclusion removes one from a default list,
#          and must name a header a unit holds (an unmapped usr/include header among them), never a
#          symlink and never a header only an excluded unit holds: every exclusion changes something.
#          Every regular .h file in the tree is a unit's or under an out-of-scope prefix; one that is
#          neither, a prefix that matches no .h file and one holding a unit's header are refused.
#          A symlinked header counts where it resolves, so it must reach a header some unit holds. A
#          usr/include header no prefix or exclusion names, a prefix that matches nothing, an exclusion
#          naming nothing in the tree, a unit-headers header that is not the unit's own, a header two units
#          hold (an excluded unit yields), two units of one side with one bundle name (NAME.framework) and
#          a unit left with no header, a unit-include naming no unit, an excluded one or no directory of
#          the SDK, a unit-context naming no unit or an excluded one, or naming the unit's own header, a
#          header no unit holds (a symlink among them), one an excluded unit holds or one a
#          header-exclusion removes, and a header a unit holds whose path is outside the recipe path form
#          (a space or a glob character among them, which a header list cannot carry), are refused, every
#          refusal listed, and nothing is printed.
#          --owners FILE also writes, unsorted, HEADER TAB UNIT for every header a unit holds (an
#          excluded unit's too), UNIT - for a usr/include header no prefix maps, and HEADER - PREFIX for
#          each .h file an out-of-scope prefix matches. --recipe and --owners
#          come in either order.
#          diff reports what changed between two reference sets (OLD_DIR, NEW_DIR) in manifest.json and
#          every file either manifest lists, each file read as a set, so a reordering alone reports
#          nothing; a file one set lacks reads as empty, so its rows are all ADDED or all REMOVED. One line per change, TAB-separated:
#          ADDED|REMOVED|CHANGED, FILE, KEY, DETAIL, sorted by FILE then KEY (LC_ALL=C). KEY is the
#          row's identity, its key columns joined by spaces. floor-sdk.tsv and newer-sdk.tsv: kind, unit,
#          class, method kind, selector and container. The signature files: record, owner, method kind,
#          selector and container (its result kind is a column, so a change shows as CHANGED). The
#          function files: the name. coverage.tsv: side, unit and header. floor-runtime.tsv by row kind: class, image, override and identity
#          rows, the kind and the name; method rows, the first four columns and the image; behavior rows,
#          the first four and column 7; check and witness rows, the first four.
#          A row's other columns are its DETAIL: CHANGED shows each differing one as NAME old -> new (an
#          availability change among them), ADDED and REMOVED show them all.
#          Rows sharing a KEY compare as a group: equal groups print nothing, otherwise one CHANGED
#          line lists the old rows -> the new, joined by ' | ', never saying which one changed.
#          The JSON files compare by top-level key (a block's entries named by name or id): manifest.json
#          reports each changed identity (recipe, SDK pins, clang, runtime) as KEY old -> new, a block
#          such as reached_headers as one line of counts. A summary line per changed FILE follows, FILE,
#          +ADDED, -REMOVED, ~CHANGED. Exit 0 whatever it found: a diff is a report, not a failure.
#          overlay writes an overlay, what drydock-objc analyze --overlay reads beside a reference set: the facts of a
#          replacement for system frameworks, from its installer's own bytes. It makes NEW_DIR/{runtime.tsv,public.tsv,
#          overlay-signatures.tsv,manifest.json}, NEW_DIR named as the recipe's name, for the reference set at REF_DIR.
#          Its recipe has the same line rules and these keys: name; input, the NAME tests/lib/pinned-input.sh fetches, a
#          disk image holding one installer package; package, each component package whose payload is
#          unpacked, in order; image, the install name of each payload image measured; floor-added PATH SHA256, a library
#          of the 10.9 system the capture lacks, read from this host, whose bytes must have that SHA-256; weak-absent PATH,
#          a library 10.9 lacks that the images load weakly; root-exception CLASS, a class that is its own root; headers,
#          each framework, relative to the payload, whose Headers replace the parse SDK's and whose umbrella header is
#          parsed, in order; parse-sdk-arch and parse-target, the arch whose pinned SDK is parsed and the target it is
#          parsed for; prelude FILE, a header beside the recipe parsed first; unavailable-macro HEADER MACRO, a macro that
#          <HEADER> of one of those frameworks defines and that is given the SDK's API_UNAVAILABLE instead. name,
#          input, parse-sdk-arch and parse-target are given once, prelude and unavailable-macro at most once, package,
#          image and headers at least once.
#          A prelude holds imports of <headers> and declarations: any other directive, and anything that could spell one,
#          is refused. MACRO is refused if HEADER does not define it, or if it is defined before HEADER.
#          public.tsv and overlay-signatures.tsv keep only the rows declared under the replaced Headers, and any parse
#          error refuses. Everything drydock-objc overlay-facts refuses is refused.
#          The disk image is mounted read-only at a private directory and detached on exit; nothing in it is run.
#          overlay needs DRYDOCK_OBJC, as build does.
#          overlay-verify makes the overlay again and compares it with OVERLAY_DIR: 0 when they are the same bytes, 1 with
#          the differences when not.
#          Exit 0 done, 2 usage, 4 cannot measure (nothing is left at NEW_DIR).
set -eu
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH OBJC_INCLUDE_PATH SDKROOT CCC_OVERRIDE_OPTIONS
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TAB=$(printf '\t')
ROOT=$(CDPATH= cd -- "$HERE/.." && pwd)
. "$HERE/sdk-pins.sh"

RECIPE="$ROOT/reference/objc-recipes/mavericks-10.9.recipe"
TOOL_SRC="$ROOT/tools/objc-runtime-inventory.m"

usage() { echo "usage: objc-reference-set.sh capture|capture-tool|dyld-check|build|verify|lookup|coverage|units|diff|overlay|overlay-verify ... (see the header)" >&2; exit 2; }
fail() { echo "objc-reference-set: $*" >&2; exit 4; }
sha() { shasum -a 256 "$1" | cut -c1-64; }
# spec: scripts/objc-reference-set.sh header -- a manifest value must be plain: no quote,
#       backslash or control byte to escape.
plain() { printf '%s' "$1" | LC_ALL=C grep -Eq '^[A-Za-z0-9 ._:;/()+,=-]*$' || fail "unexpected byte in manifest value: $1"; }

# spec: scripts/objc-reference-set.sh header -- a recipe is data: every key has one form, and a line
#       outside it, an unknown key, a missing key or a repeated single key refuses the whole recipe.
recipe_check() {  # $1 the recipe's kind, reference or overlay
  [ -f "$RECIPE" ] && [ -r "$RECIPE" ] || fail "unreadable recipe $RECIPE"
  LC_ALL=C awk -v file="$RECIPE" -v kind="$1" '
    function bad(m) { print "objc-reference-set: " file ": " m > "/dev/stderr"; failed = 1 }
    function keys(set, words,   s, n, i) { split("", set); n = split(words, s, " "); for (i = 1; i <= n; i++) set[s[i]] = 1 }
    BEGIN {
      id = "[A-Za-z_][A-Za-z0-9_]*"; sel = "[A-Za-z_][A-Za-z0-9_:]*"; path = "[A-Za-z0-9._+-]+(/[A-Za-z0-9._+-]+)*"
      form["name"] = "[A-Za-z0-9._-]+"
      form["floor-os"] = "[0-9]+(\\.[0-9]+)*"
      form["floor-build"] = "[A-Za-z0-9]+"
      form["floor-arch"] = form["floor-sdk-arch"] = form["newer-sdk-arch"] = "[a-z0-9_]+"
      form["floor-image"] = "/" path
      form["floor-image-exclusion"] = "/[^ ]+ [ -~]+"
      form["floor-header"] = form["newer-header"] = "/?" path
      form["initialize-change"] = form["root-exception"] = form["behavior-class"] = id
      form["root-selector"] = form["behavior-selector"] = sel
      form["root-subset"] = sel " (\\+-|\\+|-)( " id ")+"
      form["absent-target"] = id " [+-] " sel
      form["floor-framework-override"] = "[A-Za-z0-9]+=/" path
      form["floor-parse-target"] = form["newer-parse-target"] = "[a-z0-9_]+-apple-macos[0-9]+(\\.[0-9]+)*"
      form["unit-exclusion"] = form["header-exclusion"] = form["out-of-scope"] = "(floor|newer) [^ ]+ [ -~]+"
      form["unit-headers"] = "(floor|newer) [^ ]+( [^ ]+)+"
      form["usr-include-unit"] = "(floor|newer) [^ ]+ usr/lib/[^ ]+"
      form["unit-include"] = form["unit-context"] = "(floor|newer) [^ ]+ [^ ]+"
      last["unit-exclusion"] = last["header-exclusion"] = last["out-of-scope"] = 3; last["usr-include-unit"] = 4; last["unit-headers"] = 1000000
      last["unit-include"] = last["unit-context"] = 4; several["unit-include"] = several["unit-context"] = 1
      keys(single, "name floor-os floor-build floor-arch floor-sdk-arch newer-sdk-arch absent-target floor-parse-target newer-parse-target")
      keys(optional, "floor-parse-target newer-parse-target")
      keys(listed, "floor-image root-selector root-exception behavior-class behavior-selector")
      form["parse-sdk-arch"] = form["floor-sdk-arch"]; form["parse-target"] = form["floor-parse-target"]
      form["input"] = "[A-Za-z0-9][A-Za-z0-9._-]*"
      form["package"] = form["input"] "\\.pkg"
      form["image"] = form["weak-absent"] = form["floor-image"]
      form["floor-added"] = "/" path " [0-9a-f]+"
      form["headers"] = path "\\.framework"
      form["prelude"] = form["input"] "\\.h"
      form["unavailable-macro"] = "[A-Za-z0-9_]+/" path "\\.h " id
      if (kind == "overlay") {
        keys(single, "name input parse-sdk-arch parse-target prelude unavailable-macro")
        keys(optional, "prelude unavailable-macro")
        keys(listed, "package image headers")
        keys(known, "name input package image floor-added weak-absent root-exception headers parse-sdk-arch parse-target prelude unavailable-macro")
      } else keys(other, "input package image floor-added weak-absent headers parse-sdk-arch parse-target prelude unavailable-macro")
    }
    /^#/ || /^$/ { next }
    {
      k = $0; sub(/ .*/, "", k); v = substr($0, length(k) + 2)
      if (!(k in form) || (kind == "overlay" ? !(k in known) : k in other)) { bad("unknown key " k); next }
      if ($0 ~ /[\001-\037\177]/) { bad("a control character in a " k " value"); next }
      if (v !~ ("^(" form[k] ")$") || (k ~ /(image|header|override)$/ && ("/" v "/") ~ /\/\.\.?\//) ||
          (kind == "overlay" && (" " v " ") ~ /[ \/]\.\.?[ \/]/) || (k == "floor-added" && length($3) != 64)) { bad("unexpected value: " $0); next }
      seen[k]++
      if (!(k in single) && (k SUBSEP v) in lines) { bad("repeated " $0); next }
      lines[k SUBSEP v] = 1
      if (k == "floor-image-exclusion") {
        if ($2 !~ ("^/" path "$") || ("/" $2 "/") ~ /\/\.\.?\//) bad("unexpected path " $2 ": " $0)
        if ($2 in excluded) bad("repeated floor-image-exclusion " $2 ": " $0)
        excluded[$2] = 1
      }
      if (k in last) {
        for (i = 3; i <= NF && i <= last[k]; i++)
          if ($i !~ ("^" path "$") || ("/" $i "/") ~ /\/\.\.?\//) bad("unexpected path " $i ": " $0)
        if (!(k in several) && (k SUBSEP $2 SUBSEP $3) in keyed) bad("repeated " k " " $2 " " $3 ": " $0)
        keyed[k SUBSEP $2 SUBSEP $3] = 1
      }
    }
    END {
      for (k in single) if (seen[k] > 1) bad("repeated " k)
      for (k in single) if (!seen[k] && !(k in optional)) bad("missing " k)
      for (k in listed) if (!seen[k]) bad("missing " k)
      for (x in excluded) if (!(("floor-image" SUBSEP x) in lines)) bad("floor-image-exclusion " x " names no floor-image")
      exit failed
    }' "$RECIPE" || fail "refusing recipe $RECIPE"
}
recipe_list() {  # $1 key: each value, one per line, possibly none
  awk -v k="$1" '/^#/ || /^$/ { next } substr($0, 1, length(k) + 1) == k " " { print substr($0, length(k) + 2) }' "$RECIPE"
}
recipe_get() {  # $1 key: its one value
  rg_v=$(recipe_list "$1")
  [ -n "$rg_v" ] && [ "$(printf '%s\n' "$rg_v" | wc -l | tr -d ' ')" = 1 ] || fail "$RECIPE: $1 must be given once"
  printf '%s\n' "$rg_v"
}
recipe_words() { recipe_list "$1" | tr '\n' ' ' | sed 's/ $//'; }
recipe_load() {
  recipe_check reference
  FLOOR_OS=$(recipe_get floor-os)
  FLOOR_BUILD=$(recipe_get floor-build)
  FLOOR_ARCH=$(recipe_get floor-arch)
  FLOOR_IMAGES=$(recipe_list floor-image)
  IMAGE_EXCLUSIONS=$(recipe_list floor-image-exclusion)
  EXCLUDED_IMAGES=$(printf '%s\n' "$IMAGE_EXCLUSIONS" | cut -d' ' -f1)
  REQUIRED_IMAGES=$(printf '%s\n' "$FLOOR_IMAGES" | awk -v x="$(printf '%s\n' "$EXCLUDED_IMAGES" | tr '\n' ' ')" '
    BEGIN { n = split(x, e, " "); for (i = 1; i <= n; i++) ex[e[i]] = 1 } $0 != "" && !($0 in ex)')
  FLOOR_SDK_ARCH=$(recipe_get floor-sdk-arch)
  NEWER_SDK_ARCH=$(recipe_get newer-sdk-arch)
  INITIALIZE_CHANGES=$(recipe_words initialize-change)
  ROOT_SELECTORS=$(recipe_words root-selector)
  ROOT_SUBSETS=$(recipe_list root-subset)
  ROOT_EXCEPTIONS=$(recipe_words root-exception)
  BEHAVIOR_CLASSES=$(recipe_words behavior-class)
  BEHAVIOR_SELECTORS=$(recipe_words behavior-selector)
  ABSENT_TARGETS=$(recipe_get absent-target)
}

host_build() {  # $1 output; builds the capture tool for this host's arch against its pinned SDK
  case "$(uname -m)" in
    x86_64) a=x86_64; f=10.9 ;;
    arm64) a=arm64; f=11.0 ;;
    *) fail 'unsupported host architecture' ;;
  esac
  [ -x /usr/bin/clang ] || fail '/usr/bin/clang is required'
  host_sdk=$(sh "$HERE/fetch_sdk.sh" --arch "$a") || fail 'cannot fetch the pinned host SDK'
  # platform: env -i keeps CPATH, SDKROOT and every DYLD_* variable away from the compiler.
  env -i PATH=/usr/bin:/bin /usr/bin/clang -std=gnu99 -Wall -Wextra -Werror -arch "$a" \
    -mmacosx-version-min="$f" -isysroot "$host_sdk" "$TOOL_SRC" \
    -framework Foundation -framework Security -lobjc -o "$1" || fail 'capture tool build failed'
}

tool_identity() {  # sets compiler and host_sdk: what the tool host_build builds is built with
  # platform: the first line of `clang --version`, every byte outside the plain set made `_`; a
  #           `sed -n s///p` would print nothing for Apple's clang-600 line, which needs no change.
  compiler=$(/usr/bin/clang --version 2>/dev/null | sed -n '1{s/[^A-Za-z0-9._()+-]/_/g;p;}')
  [ -n "$compiler" ] || fail 'cannot identify /usr/bin/clang'
  host_sdk=$(shipyard_sdk_pin "$FLOOR_ARCH" | cut -d' ' -f2)
}

capture_tool() {  # $1 output: the tool, and beside it the identity capture records for it
  recipe_load
  host_build "$1"
  tool_identity
  printf 'tool-source-sha256 %s\ntool-compiler %s\nhost-sdk-sha256 %s\n' "$(sha "$TOOL_SRC")" "$compiler" "$host_sdk" >"$1.identity" ||
    fail "cannot write $1.identity"
}

new_dir() {  # $1 destination; prints a fresh sibling to fill and rename into place
  [ -n "$1" ] || usage
  [ ! -e "$1" ] && [ ! -L "$1" ] || fail "refusing an existing destination: $1"
  parent=$(dirname -- "$1")
  [ -d "$parent" ] || fail "no such directory: $parent"
  mktemp -d "$parent/.objc-reference.XXXXXX" || fail "cannot create beside $1"
}

# spec: scripts/objc-reference-set.sh header -- dyld-check: NAME=VALUE lines on stdin, any DYLD_* refused.
dyld_check() {
  dyld=$(sed -n 's/^\(DYLD_[A-Za-z0-9_]*\)=.*/\1/p' | tr '\n' ' ')
  [ -z "$dyld" ] || fail "refusing to capture with dyld variables set: $dyld"
}

capture() {
  out= diagnostic= overrides= reason= recipe_opt= tool=
  while [ "$#" -gt 0 ]; do
    case "$1" in
      --output) [ "$#" -ge 2 ] && [ -z "$out" ] || usage; out=$2; shift 2 ;;
      --tool) [ "$#" -ge 2 ] && [ -z "$tool" ] && [ -n "$2" ] || usage; tool=$2; shift 2 ;;
      --recipe) [ "$#" -ge 2 ] && [ -z "$recipe_opt" ] || usage; recipe_opt=1 RECIPE=$2; shift 2 ;;
      --diagnostic) diagnostic=--diagnostic; shift ;;
      --floor-framework-override)
        [ "$#" -ge 2 ] || usage
        ov_name=${2%%=*} ov_src=${2#*=}
        printf '%s' "$ov_name" | LC_ALL=C grep -Eq '^[A-Za-z0-9]+$' || usage
        case "$ov_src" in /*) ;; *) usage ;; esac
        case "$2" in *=*) ;; *) usage ;; esac
        case " $overrides " in *" $ov_name="*) usage ;; esac
        overrides="${overrides:+$overrides
}$ov_name=$ov_src"
        shift 2 ;;
      --override-reason) [ "$#" -ge 2 ] && [ -z "$reason" ] && [ -n "$2" ] || usage; reason=$2; shift 2 ;;
      *) usage ;;
    esac
  done
  [ -n "$out" ] || usage
  recipe_load
  recipe_overrides=$(recipe_list floor-framework-override)
  if [ -n "$recipe_overrides" ]; then
    while IFS= read -r ov; do
      ! printf '%s\n' "$overrides" | grep -q "^${ov%%=*}=" || fail "$RECIPE: ${ov%%=*} is overridden twice"
      overrides="${overrides:+$overrides
}$ov"
    done <<EOF_RECIPE_OVERRIDES
$recipe_overrides
EOF_RECIPE_OVERRIDES
  fi
  [ -z "$overrides" ] && [ -z "$reason" ] || { [ -n "$overrides" ] && [ -n "$reason" ]; } || usage
  [ -z "$reason" ] || plain "$reason"
  env | dyld_check || exit 4
  if [ -n "$tool" ]; then
    [ -f "$tool" ] && [ -x "$tool" ] || fail "the capture tool $tool is missing or not executable"
    [ -f "$tool.identity" ] && [ -r "$tool.identity" ] || fail "the capture tool $tool has no $tool.identity"
    tool_ids=$(awk '$1 ~ /^(tool-source-sha256|tool-compiler|host-sdk-sha256)$/ && NF == 2 && !seen[$1]++ {n++; next}
      {bad = 1} END {exit bad || n != 3}' "$tool.identity" && cat "$tool.identity") ||
      fail "$tool.identity does not name exactly tool-source-sha256, tool-compiler and host-sdk-sha256"
    ids_source=$(printf '%s\n' "$tool_ids" | sed -n 's/^tool-source-sha256 //p')
    compiler=$(printf '%s\n' "$tool_ids" | sed -n 's/^tool-compiler //p')
    host_sdk=$(printf '%s\n' "$tool_ids" | sed -n 's/^host-sdk-sha256 //p')
    plain "$compiler"; plain "$host_sdk"
    [ "$ids_source" = "$(sha "$TOOL_SRC")" ] || fail "the capture tool $tool was built from another tool source ($ids_source)"
  fi
  work=$(new_dir "$out")
  trap 'rm -rf "$work"' EXIT
  if [ -n "$tool" ]; then cp "$tool" "$work/objc-runtime-inventory" || fail "cannot copy $tool"
  else
    host_build "$work/objc-runtime-inventory"
    tool_identity
  fi
  set -- --os "$FLOOR_OS" --build "$FLOOR_BUILD" --arch "$FLOOR_ARCH" --require-signed $diagnostic \
    --identity tool-source-sha256 "$(sha "$TOOL_SRC")" \
    --identity tool-compiler "$compiler" \
    --identity host-sdk-sha256 "$host_sdk"
  for i in $REQUIRED_IMAGES; do set -- "$@" --require "$i"; done
  for s in $ROOT_SELECTORS; do set -- "$@" --root-selector "$s"; done
  for c in $BEHAVIOR_CLASSES; do set -- "$@" --behavior-class "$c"; done
  for s in $BEHAVIOR_SELECTORS; do set -- "$@" --behavior-selector "$s"; done
  # shellcheck disable=SC2086  # three words: CLASS KIND SELECTOR
  set -- "$@" --absent $ABSENT_TARGETS
  fwdir=
  if [ -n "$overrides" ]; then
    fwdir="$(cd "$work" && pwd -P)/frameworks"
    while IFS= read -r ov; do
      ov_name=${ov%%=*} ov_src=${ov#*=}
      [ -f "$ov_src" ] && [ -r "$ov_src" ] || fail "override source $ov_src is not a readable file"
      plain "$ov_src"
      # spec: scripts/objc-reference-set.sh header -- the private bundle is the system framework's
      #       Versions/A (resources, Info.plist and all) with the override binary in place of the
      #       system one; nothing is written outside the work directory.
      sys="/System/Library/Frameworks/$ov_name.framework/Versions/A"
      dest="$fwdir/$ov_name.framework/Versions/A"
      mkdir -p "$fwdir/$ov_name.framework/Versions" || fail 'cannot create the private framework'
      if [ -d "$sys" ]; then cp -R "$sys" "$dest" || fail "cannot copy $sys"
      else mkdir "$dest" || fail 'cannot create the private framework'
      fi
      rm -f "$dest/$ov_name" "$dest/$ov_name.original"
      cp "$ov_src" "$dest/$ov_name" || fail "cannot copy $ov_src"
      ln -s A "$fwdir/$ov_name.framework/Versions/Current"
      # platform: Security compiles requirement text through its PlugIns/csparser.bundle, found via the
      #           bundle's top-level PlugIns link; without that link SecRequirementCreateWithString
      #           fails with paramErr (-50). So every top-level link and file is mirrored.
      for e in "/System/Library/Frameworks/$ov_name.framework"/*; do
        [ -e "$e" ] || [ -L "$e" ] || continue
        b=${e##*/}
        [ "$b" != Versions ] || continue
        if [ -L "$e" ]; then ln -s "$(readlink "$e")" "$fwdir/$ov_name.framework/$b"
        elif [ -f "$e" ]; then cp "$e" "$fwdir/$ov_name.framework/$b"
        fi || fail "cannot mirror $e"
      done
      [ -e "$fwdir/$ov_name.framework/$ov_name" ] || ln -s "Versions/Current/$ov_name" "$fwdir/$ov_name.framework/$ov_name"
      # platform: 10.9.5's codesign rejects its own system frameworks' bundle resources ("resource
      #           envelope is obsolete"), and a framework binary verified under any other file name
      #           cannot bind its Info.plist. So the code is checked in the private bundle, under its
      #           own name, with the Info.plist binding and every code page, resources aside. codesign
      #           links the very framework being replaced, so the check runs under the system copy and
      #           again under the private one; both must pass.
      codesign -v --ignore-resources -R='anchor apple' "$dest/$ov_name" 2>"$work/codesign.log" &&
        env DYLD_FRAMEWORK_PATH="$fwdir" codesign -v --ignore-resources -R='anchor apple' "$dest/$ov_name" 2>>"$work/codesign.log" ||
        { cat "$work/codesign.log" >&2; fail "override source $ov_src is not Apple-signed code"; }
      ov_sha=$(sha "$ov_src")
      [ "$(sha "$dest/$ov_name")" = "$ov_sha" ] || fail "the private copy of $ov_src differs from it"
      set -- "$@" --override "$ov_name" "$fwdir" "$ov_sha" "$ov_src" "$reason"
    done <<EOF_OVERRIDES
$overrides
EOF_OVERRIDES
  fi
  # platform: DYLD_FRAMEWORK_PATH is set here, by the wrapper, only for a declared and verified
  #           override; the tool accepts exactly that directory and refuses any other dyld variable.
  env -i PATH=/usr/bin:/bin ${fwdir:+"DYLD_FRAMEWORK_PATH=$fwdir"} "$work/objc-runtime-inventory" "$@" \
    --runtime-output "$work/floor-runtime.tsv" --cluster-output "$work/cluster-witnesses.json" ||
    fail 'the runtime capture was refused (reasons above)'
  rm -rf "$work/objc-runtime-inventory" "$work/frameworks" "$work/codesign.log"
  mv "$work" "$out" || fail "cannot move the capture into $out"
  trap - EXIT
  echo "objc-reference-set: captured $(($(wc -l <"$out/floor-runtime.tsv") - 1)) runtime rows into $out" >&2
}

# spec: scripts/objc-reference-set.sh header -- build accepts a capture only when it is production,
#       has no refusal, the floor identity and the current tool source, every reviewed input, and
#       only signed system images, and whose witness exceptions are the reviewed ROOT_EXCEPTIONS for
#       every root selector and kind, or for a ROOT_SUBSETS selector's listed kinds its own set.
# spec: tools/objc-runtime-inventory.m header -- image-dep rows: each names a captured image, a known kind, and an
#       image the capture loaded (an override by its system path, never another) unless its kind says dyld loaded none;
#       each witness row names a class definition by its class and image.
schema2_check() {  # $1 floor-runtime.tsv
  awk -F '\t' -v file="$1" '
    function bad(m) { print "objc-reference-set: " file ": " m > "/dev/stderr"; failed = 1 }
    NR == 1 { schema = $0; next }
    $1 == "image" { img[$2] = 1; if ($4 != "-") path[$4] = 1; if ($6 == "override") ov[$2] = 1 }
    $1 == "image-dep" { dep[++n] = $0 }
    $1 == "class" { def[$2 SUBSEP $6] = 1 }
    $1 == "witness" && !(($2 SUBSEP $7) in def) { nodef[$2 " in " $7] = 1 }
    END {
      if (schema == "# objc-runtime 1") { if (n) bad("image-dep rows in a schema-1 capture"); exit failed }
      for (w in nodef) bad("a witness row for " w ", which is no class definition of the capture")
      if (!n) bad("a schema-2 capture without image-dep rows; recapture")
      for (i = 1; i <= n; i++) {
        split(dep[i], f, "\t")
        if (!(f[2] in img)) bad("image-dep of " f[2] ", which is not an image of the capture")
        if (f[3] != "-" || f[6] != "-" || f[7] != "-" || f[5] !~ /^(load|weak|reexport|upward)(-absent)?$/) bad("not an image-dep row: " dep[i])
        else if (f[5] !~ /-absent$/) {
          b = f[4]; sub(/.*\//, "", b)
          if (!(f[4] in path) && !((b in ov) && f[4] ~ /^\/System\/Library\// && index(f[4], "/" b ".framework/"))) bad("image-dep " f[4] " of " f[2] " is no image of the capture")
        }
      }
      exit failed
    }' "$1"
}

check_runtime() {  # $1 capture dir
  rt="$1/floor-runtime.tsv" cw="$1/cluster-witnesses.json"
  [ -r "$rt" ] && [ -r "$cw" ] || fail "unreadable runtime capture in $1"
  [ "$(head -1 "$rt")" = '# objc-runtime 2' ] || fail "$rt: not an objc-runtime 2 capture, which records image-dep rows; recapture"
  tail -n +2 "$rt" | awk -F '\t' 'NF != 7 {exit 1}' || fail "$rt: a row without exactly seven columns"
  body=$(mktemp "${TMPDIR:-/tmp}/objc-runtime-body.XXXXXX") || fail "cannot create a temporary"
  tail -n +2 "$rt" >"$body"
  LC_ALL=C sort -u "$body" | cmp -s - "$body" || { rm -f "$body"; fail "$rt: rows are not sorted and unique"; }
  rm -f "$body"
  head -c 64 "$cw" | grep -q '^{' && grep -q '^  "schema": 1,$' "$cw" || fail "$cw: not a schema-1 cluster witness"
  want_images=$(printf '%s\n' "$REQUIRED_IMAGES" | tr '\n' ' ')
  awk -F '\t' -v os="$FLOOR_OS" -v build="$FLOOR_BUILD" -v arch="$FLOOR_ARCH" -v tool="$(sha "$TOOL_SRC")" \
      -v roots="$ROOT_SELECTORS" -v behave="$BEHAVIOR_CLASSES" -v probes="$BEHAVIOR_SELECTORS" -v absent="$ABSENT_TARGETS" -v images="$want_images" \
      -v excluded="$(printf '%s\n' "$EXCLUDED_IMAGES" | tr '\n' ' ')" '
    function bad(m) { print m > "/dev/stderr"; failed = 1 }
    NR == 1 { next }
    $1 == "identity" { id[$2] = $5 }
    $1 == "check" && $2 == "refusal" { bad("capture records a refusal: " $5) }
    $1 == "check" && $2 != "refusal" && $2 != "root-selector" && $2 != "absent" { chk[$2] = $5 }
    $1 == "check" && $2 == "root-selector" { gotroot[$4] = 1; nroot++ }
    $1 == "check" && $2 == "absent" { gotabsent[substr($7, 2) " " substr($7, 1, 1) " " $4] = $5 }
    $1 == "image" && $6 == "required" { req[$4] = 1 }
    $1 == "image" && $6 == "fixture" { bad("capture loaded fixture image " $2) }
    $1 == "image" && $6 != "self" && $7 != "anchor-apple" { bad("image " $2 " is " $7 ", not anchor-apple") }
    $1 == "image" && $6 == "override" { ovimage[$2] = 1 }
    $1 == "image" && $6 != "override" { sysimage[$2] = $4 }
    $1 == "override" { ov[$2] = $7; ovsha[$2] = $5; nov++ }
    $1 == "check" && $2 == "override-reason" { ovreason[$4] = $5 }
    $1 == "behavior" { gotbehave[$2 " " $4]++ }
    $1 == "witness" { witnesses++ }
    END {
      if (id["os"] != os || id["build"] != build || id["arch"] != arch)
        bad("capture identity " id["os"] " " id["build"] " " id["arch"] ", floor is " os " " build " " arch)
      if (id["tool-source-sha256"] != tool) bad("capture came from another tool source (" id["tool-source-sha256"] "); recapture")
      if (chk["mode"] != "production") bad("capture mode is " chk["mode"] ", not production")
      if (chk["dyld-environment"] == "framework-override") { if (!nov) bad("capture has a framework-override environment without a recorded override") }
      else if (chk["dyld-environment"] != "none") bad("capture saw a dyld environment")
      for (o in ov) {
        if (ov[o] != "anchor-apple") bad("override " o " is " ov[o] ", not anchor-apple")
        if (length(ovsha[o]) != 64 || ovsha[o] ~ /[^0-9a-f]/) bad("override " o " has no SHA-256")
        if (ovreason[o] == "") bad("override " o " has no reason")
        if (!ovimage[o]) bad("override " o " did not load")
        if (sysimage[o] ~ ("/" o "\\.framework/")) bad(o " is also loaded from the system")
      }
      for (o in ovimage) if (!(o in ov)) bad("image " o " is an unrecorded override")
      if (chk["nonsystem-images"] != "none" || chk["fixture-images"] != "none") bad("capture loaded non-system images")
      if (chk["recaulk"] != "absent") bad("capture saw Recaulk")
      if (chk["signatures"] != "required") bad("capture did not require signatures")
      n = split(roots, r, " "); for (i = 1; i <= n; i++) if (!gotroot[r[i]]) bad("root selector " r[i] " not captured")
      if (nroot != n) bad("capture has a different root selector list")
      n = split(behave, b, " "); k = split(probes, p, " ")
      for (i = 1; i <= n; i++) for (j = 1; j <= k; j++) if (!gotbehave[b[i] " " p[j]]) bad("behavior of " b[i] " not captured for " p[j])
      if (gotabsent[absent] != "absent") bad("absent target not checked absent: " absent)
      n = split(images, m, " "); for (i = 1; i <= n; i++) { want[m[i]] = 1; if (!req[m[i]]) bad("required image " m[i] " not loaded") }
      n = split(excluded, m, " "); for (i = 1; i <= n; i++) ex[m[i]] = 1
      for (q in req) if (!(q in want)) bad((q in ex) ? "the capture required the excluded image " q : "the capture required " q ", which is not a floor-image")
      if (!witnesses) bad("capture has no root witness")
      exit failed
    }' "$rt" || fail "refusing runtime capture $1"
  schema2_check "$rt" || fail "refusing runtime capture $1"
  got_ov=$(awk -F '\t' '$1 == "override" {print $2 "=" $4}' "$rt" | LC_ALL=C sort | tr '\n' ' ' | sed 's/ $//')
  want_ov=$(recipe_list floor-framework-override | LC_ALL=C sort | tr '\n' ' ' | sed 's/ $//')
  [ "$got_ov" = "$want_ov" ] ||
    fail "refusing runtime capture $1: its framework overrides ${got_ov:-none} are not the recipe's ${want_ov:-none}"
  changes=$(awk -F '\t' '$1 == "check" && $2 == "initialize" {print $4}' "$rt" | LC_ALL=C sort -u | tr '\n' ' ' | sed 's/ $//')
  [ "$changes" = "$INITIALIZE_CHANGES" ] ||
    fail "refusing runtime capture $1: its classes changed by +initialize $changes are not the reviewed $INITIALIZE_CHANGES"
  exceptions=$(awk -F '\t' '$1 == "witness" && $5 == "-" {print $2}' "$rt" | LC_ALL=C sort -u | tr '\n' ' ' | sed 's/ $//')
  [ "$exceptions" = "$ROOT_EXCEPTIONS" ] ||
    fail "refusing runtime capture $1: its witness exceptions $exceptions are not the reviewed $ROOT_EXCEPTIONS"
  # platform: the same set for every selector and kind, not only in union: a selector whose own exception
  #           set is another one, smaller or larger, is not the reviewed residual risk for that selector.
  #           A ROOT_SUBSETS selector's listed kinds are held to its recorded set instead; a kind it does
  #           not list is held to the six.
  [ -z "$ROOT_SUBSETS" ] || printf '%s\n' "$ROOT_SUBSETS" | awk -v six="$ROOT_EXCEPTIONS" -v roots="$ROOT_SELECTORS" '
    BEGIN { n = split(six, x, " "); for (i = 1; i <= n; i++) reviewed[x[i]] = 1
            m = split(roots, r, " "); for (i = 1; i <= m; i++) root[r[i]] = 1 }
    { if (!root[$1] || ($2 != "+-" && $2 != "+" && $2 != "-") || NF - 2 >= n || seen[$1]++) bad = 1
      for (i = 3; i <= NF; i++) if (!reviewed[$i]) bad = 1 }
    END { exit bad }' || fail 'ROOT_SUBSETS must give root selectors strict subsets of ROOT_EXCEPTIONS'
  for s in $ROOT_SELECTORS; do for k in + -; do
    want=$ROOT_EXCEPTIONS
    sub=$(printf '%s\n' "$ROOT_SUBSETS" | awk -v s="$s" '$1 == s')
    if [ -n "$sub" ]; then
      case "$(printf '%s\n' "$sub" | cut -d' ' -f2)" in *"$k"*) want=$(printf '%s\n' "$sub" | cut -d' ' -f3-) ;; esac
    fi
    got=$(awk -F '\t' -v s="$s" -v k="$k" '$1 == "witness" && $3 == k && $4 == s && $5 == "-" {print $2}' "$rt" |
      LC_ALL=C sort -u | tr '\n' ' ' | sed 's/ $//')
    awk -F '\t' -v s="$s" -v k="$k" '$1 == "witness" && $3 == k && $4 == s {f = 1} END {exit !f}' "$rt" || continue
    [ "$got" = "$want" ] ||
      fail "refusing runtime capture $1: its $k$s witness exceptions $got are not the reviewed $want"
  done; done
}

pinned_sdk() {  # $1 arch: sets sf_sdk, its extracted tree, and sf_tarball and sf_sha, its archive's name and pin, attested
  sf_pin=$(shipyard_sdk_pin "$1") || fail "no SDK pin for $1"
  sf_sha=$(printf '%s\n' "$sf_pin" | cut -d' ' -f2)
  sf_tarball=$(printf '%s\n' "$sf_pin" | cut -d' ' -f3)
  sf_sdk=$(sh "$HERE/fetch_sdk.sh" --arch "$1") || fail "cannot fetch the pinned $1 SDK"
  sf_archive="$(dirname -- "$sf_sdk")/$sf_tarball"
  [ -r "$sf_archive" ] || fail "the pinned archive $sf_tarball is not beside $sf_sdk; it cannot be attested"
  [ "$(sha "$sf_archive")" = "$sf_sha" ] || fail "$sf_archive does not match its pin"
}

sdk_facts() {  # $1 arch  $2 floor|newer  $3 work  $4 header list file (empty: the recipe's SIDE-header list)  $5 SDK tree (empty: the pinned one)
  sf_arch=$1 sf_side=$2 sf_work=$3 sf_list=$4
  sf_target=$(recipe_list "$sf_side-parse-target")
  [ -n "$sf_target" ] || sf_target=x86_64-apple-macos10.9
  printf '%s\n' "$sf_target" >"$sf_work/$sf_side.target"
  if [ -n "$5" ]; then
    sf_sdk=$(CDPATH= cd -P -- "$5" 2>/dev/null && pwd -P) || fail "no $sf_side SDK tree at $5"
    sf_tarball=fixture sf_sha=-
  else
    pinned_sdk "$sf_arch"
  fi
  if [ -s "$sf_list" ]; then cp "$sf_list" "$sf_work/$sf_side.args"
  else
    recipe_list "$sf_side-header" | while IFS= read -r sf_h; do
      case "$sf_h" in /*) printf '%s\n' "$sf_h" ;; *) printf '%s/%s\n' "$sf_sdk" "$sf_h" ;; esac
    done >"$sf_work/$sf_side.args"
  fi
  : >"$sf_work/$sf_side.headers"
  if [ -s "$sf_work/$sf_side.args" ]; then
    sf_n=0
    set -- --clang-prefix "$prefix" --sdk "$sf_sdk" --target "$sf_target" --signature-output "$sf_work/$sf_side-signatures.tsv"
    [ "$sf_side" != floor ] || set -- "$@" --function-output "$sf_work/floor-functions.tsv"
    while IFS= read -r sf_h; do
      sf_n=$((sf_n + 1))
      [ -r "$sf_h" ] && [ -f "$sf_h" ] || fail "unreadable header $sf_h"
      case "$sf_h" in
        "$sf_sdk"/*) printf '%s\n' "${sf_h#"$sf_sdk"/}" >>"$sf_work/$sf_side.headers" ;;
        *) printf 'input/%s sha256:%s\n' "$sf_n" "$(sha "$sf_h")" >>"$sf_work/$sf_side.headers" ;;
      esac
      set -- "$@" --header "$sf_h"
    done <"$sf_work/$sf_side.args"
    sh "$HERE/objc-sdk-inventory.sh" "$@" >"$sf_work/$sf_side-sdk.tsv" 2>"$sf_work/$sf_side.log" ||
      { tail -5 "$sf_work/$sf_side.log" >&2; fail "the $sf_side SDK producer failed"; }
  else
    sdk_units
  fi
  sed -n 's/^objc-sdk-inventory: resource-header //p' "$sf_work/$sf_side.log" | LC_ALL=C sort -u >"$sf_work/$sf_side.resources"
  sed -n 's/^objc-sdk-inventory: sdk-header //p' "$sf_work/$sf_side.log" | LC_ALL=C sort -u >"$sf_work/$sf_side.reached"
  [ ! -d "$sf_work/$sf_side.units.d" ] || sdk_coverage
  sf_tree=$("$DRYDOCK_OBJC" evidence --sdk-digest-only --sdk-root "$sf_sdk") || fail "cannot digest the $sf_side SDK's header tree"
  printf '%s %s %s\n' "$sf_tarball" "$sf_sha" "$sf_tree" >"$sf_work/$sf_side.identity"
}

# spec: scripts/objc-reference-set.sh header -- units mode: one translation unit per unit, in units order; a
#       parse error or an inclusion from outside refuses the build naming the unit.
sdk_units() {
  su_d="$sf_work/$sf_side.units.d"
  mkdir "$su_d" || fail "cannot create $su_d"
  su_rc=0
  sh "$0" units --recipe "$RECIPE" --owners "$su_d/owners" "$sf_sdk" "$sf_side" >"$su_d/units" 2>"$su_d/units.log" || su_rc=$?
  cat "$su_d/units.log" >&2
  [ "$su_rc" = 0 ] || fail "cannot list the $sf_side units of $sf_sdk"
  while IFS="$TAB" read -r su_u su_kind su_status su_detail; do
    [ "$su_kind" = framework ] || continue
    if [ -d "$sf_sdk/$su_u/Headers" ]; then physical "$sf_sdk/$su_u/Headers"; else physical "$sf_sdk/$su_u/Versions/Current/Headers"; fi ||
      fail "the headers of $su_u do not resolve"
  done <"$su_d/units" >"$su_d/hdirs"
  if [ -d "$sf_sdk/usr/include" ]; then physical "$sf_sdk/usr/include" >>"$su_d/hdirs" || fail "$sf_sdk/usr/include does not resolve"; fi
  while IFS= read -r su_h; do find "$su_h" -type f ! -name '*.h'; done <"$su_d/hdirs" | LC_ALL=C sort -u | wc -l | tr -d ' ' >"$sf_work/$sf_side.nonh"
  : >"$su_d/parsed"; : >"$sf_work/$sf_side.log"
  su_n=0
  while IFS="$TAB" read -r su_u su_kind su_status su_detail; do
    [ "$su_status" = parse ] || continue
    su_n=$((su_n + 1))
    printf '%s\t%s\n' "$su_n" "$su_u" >>"$su_d/parsed"
    set -- --clang-prefix "$prefix" --sdk "$sf_sdk" --target "$sf_target" --signature-output "$su_d/$su_n.sig"
    [ "$sf_side" != floor ] || set -- "$@" --function-output "$su_d/$su_n.fn"
    while read -r su_k su_s su_cu su_v; do
      [ "$su_s" = "$sf_side" ] && [ "$su_cu" = "$su_u" ] || continue
      case "$su_k" in
        unit-include) set -- "$@" --include-dir "$sf_sdk/$su_v" ;;
        unit-context) set -- "$@" --header "$sf_sdk/$su_v" ;;
      esac
    done <"$RECIPE"
    for su_h in $su_detail; do
      printf '%s\n' "$su_h" >>"$sf_work/$sf_side.headers"
      set -- "$@" --header "$sf_sdk/$su_h"
    done
    sh "$HERE/objc-sdk-inventory.sh" "$@" >"$su_d/$su_n.facts" 2>"$su_d/$su_n.log" ||
      fail "the $sf_side unit $su_u does not parse: $(sed -n 's/^objc-sdk-inventory: //p' "$su_d/$su_n.log" | tail -1)"
    cat "$su_d/$su_n.log" >>"$sf_work/$sf_side.log"
  done <"$su_d/units"
  [ "$su_n" -gt 0 ] || fail "the $sf_side SDK has no unit to parse"
  su_bad=0
  merge_units facts '1 2 3 4 5 11' '' "$sf_side-sdk.tsv" || su_bad=1
  merge_units sig '1 2 3 4 8' '# objc-signatures 2' "$sf_side-signatures.tsv" || su_bad=1
  if [ "$sf_side" = floor ]; then merge_units fn 1 '# objc-functions 1' floor-functions.tsv 5 || su_bad=1; fi
  [ "$su_bad" = 0 ] || fail "refusing the $sf_side units' conflicting declarations"
}

# spec: scripts/objc-reference-set.sh header -- the units' rows merge as sets; rows sharing diff's KEY compare as
#       a group per unit, and a KEY whose group differs between two units is refused, never kept from either.
merge_units() {  # $1 suffix  $2 key columns  $3 schema line or empty  $4 output name in the work directory  $5 a column whose least value wins
  while IFS="$TAB" read -r mu_n mu_u; do
    LC_ALL=C awk -F '\t' -v OFS='\t' -v n="$mu_n" -v cols="$2" '
      BEGIN { nk = split(cols, c, " ") }
      /^#/ { next }
      { k = $c[1]; for (i = 2; i <= nk; i++) k = k " " $c[i]; print k, n, $0 }' "$su_d/$mu_n.$1"
  done <"$su_d/parsed" | LC_ALL=C sort -t "$TAB" -k1,1 -k2,2n -s >"$su_d/$1.tagged"
  : >"$su_d/$1.merged"
  LC_ALL=C awk -F '\t' -v units="$su_d/parsed" -v side="$sf_side" -v file="$4" -v merged="$su_d/$1.merged" -v least="${5:-0}" '
    BEGIN { while ((getline l < units) > 0) { split(l, p, "\t"); name[p[1]] = p[2] } }
    function shown(g) { gsub(/\t/, " ", g); gsub(/\n/, " | ", g); return g }
    function col(g, i,   f) { split(g, f, "\t"); return f[i] }
    function but(g, i,   f, n, j, v) { n = split(g, f, "\t"); v = ""; for (j = 1; j <= n; j++) if (j != i) v = v "\t" f[j]; return v }
    function unit_done() {
      if (cu == "") return
      if (fu == "") { fu = cu; fg = g }
      else if (least && g !~ /\n/ && fg !~ /\n/ && but(g, least) == but(fg, least)) { if (col(g, least) < col(fg, least)) fg = g }
      else if (g != fg) {
        print "objc-reference-set: the " side " units " name[fu] " and " name[cu] " declare " file " key " ck " differently: " shown(fg) " -> " shown(g) > "/dev/stderr"
        bad = 1
      }
      cu = ""; g = ""
    }
    function key_done() { unit_done(); if (fu != "") print fg > merged; fu = ""; fg = "" }
    {
      k = $1; u = $2; r = substr($0, length($1) + length($2) + 3)
      if (k != ck) { key_done(); ck = k }
      if (u != cu) { unit_done(); cu = u }
      g = (g == "" ? r : g "\n" r)
    }
    END { key_done(); exit bad }' "$su_d/$1.tagged" || return 1
  { [ -z "$3" ] || printf '%s\n' "$3"; LC_ALL=C sort -u "$su_d/$1.merged"; } >"$sf_work/$4"
}

# spec: scripts/objc-reference-set.sh header -- coverage is a proof: every header a parsed unit holds is reached or
#       excluded, every reached header has a unit, and every exclusion changes something; else the build is refused.
sdk_coverage() {
  sc_d="$sf_work/$sf_side.units.d"
  : >"$sc_d/refusals"
  LC_ALL=C awk -F '\t' -v OFS='\t' -v side="$sf_side" -v recipe="$RECIPE" -v units="$sc_d/units" -v refs="$sc_d/refusals" '
    function refuse(m) { print "objc-reference-set: " m > refs }
    FILENAME == ARGV[1] { if (NF == 2) owner[$1] = $2; next }
    { reached[$0] = 1 }
    END {
      while ((getline l < units) > 0) { split(l, f, "\t"); status[f[1]] = f[3]; if (f[3] == "excluded") print side, f[1], "-", "unit-excluded", f[4] }
      p = "header-exclusion " side " "; o = "out-of-scope " side " "
      while ((getline l < recipe) > 0) {
        if (substr(l, 1, length(o)) == o) {
          h = substr(l, length(o) + 1); r = h; sub(/ .*/, "", h); print side, "-", h, "out-of-scope", substr(r, length(h) + 2)
          continue
        }
        if (substr(l, 1, length(p)) != p) continue
        h = substr(l, length(p) + 1); r = h; sub(/ .*/, "", h); r = substr(r, length(h) + 2)
        hex[h] = 1
        if (h in reached) refuse("the " side " header-exclusion " h " does nothing: a parse reaches it")
        else print side, owner[h], h, "excluded", r
      }
      for (h in reached)
        if (!(h in owner) || owner[h] == "-") { if (!(h in hex)) refuse("the " side " parse reached " h ", a header no unit holds") }
        else if (!(h in hex)) print side, owner[h], h, "reached", "-"
      for (h in owner)
        if (status[owner[h]] == "parse" && !(h in reached) && !(h in hex)) refuse("the " side " header " h " of " owner[h] " is neither reached nor excluded")
    }' "$sc_d/owners" "$sf_work/$sf_side.reached" | LC_ALL=C sort >"$sf_work/$sf_side.coverage"
  if [ -s "$sc_d/refusals" ]; then
    LC_ALL=C sort -u "$sc_d/refusals" >&2
    fail "refusing the $sf_side coverage: it does not account for every public header"
  fi
}

# spec: scripts/objc-reference-set.sh header -- a unit's image: a framework's Versions/Current binary resolved on this
#       host, a dylib's own path; returns 1, printing the unresolved path, when this host has no such binary.
unit_image() {  # $1 unit  $2 kind
  if [ "$2" = framework ]; then
    ui_n=${1##*/}; ui_p="/$1/Versions/Current/${ui_n%.framework}"
    if ui_r=$(physical "$ui_p") && [ -f "$ui_r" ]; then printf '%s\n' "$ui_r"; return 0; fi
  else
    ui_p="/$1"
    [ ! -f "$ui_p" ] || { printf '%s\n' "$ui_p"; return 0; }
  fi
  printf '%s\n' "$ui_p"; return 1
}

# spec: scripts/objc-reference-set.sh header -- build --runtime over a units-mode floor: every parsed unit's image is a
#       required image or excluded, a binary this host lacks needs an exclusion, and every floor-image is a parsed unit's.
floor_images() {
  fi_d="$work/floor.units.d"
  : >"$fi_d/images"; : >"$fi_d/image-refusals"
  while IFS="$TAB" read -r fi_u fi_kind fi_status fi_detail; do
    [ "$fi_status" = parse ] || continue
    fi_have=1; fi_img=$(unit_image "$fi_u" "$fi_kind") || fi_have=
    printf '%s\n' "$fi_img" >>"$fi_d/images"
    ! printf '%s\n' "$EXCLUDED_IMAGES" | grep -Fx -- "$fi_img" >/dev/null || continue
    case "$fi_kind $fi_u" in "framework System/Library/Frameworks/"*.framework)
      fi_n=${fi_u#System/Library/Frameworks/}
      ! recipe_list floor-framework-override | grep "^${fi_n%.framework}=" >/dev/null || continue ;;
    esac
    if [ -z "$fi_have" ]; then echo "objc-reference-set: the floor unit $fi_u has no binary on this host: $fi_img"
    elif ! printf '%s\n' "$FLOOR_IMAGES" | grep -Fx -- "$fi_img" >/dev/null; then
      echo "objc-reference-set: the floor unit $fi_u has no required image or floor-image-exclusion: $fi_img"
    fi
  done <"$fi_d/units" >>"$fi_d/image-refusals"
  printf '%s\n' "$FLOOR_IMAGES" | while IFS= read -r fi_img; do
    grep -Fx -- "$fi_img" "$fi_d/images" >/dev/null || echo "objc-reference-set: the floor-image $fi_img belongs to no parsed floor unit"
  done >>"$fi_d/image-refusals"
  if [ -s "$fi_d/image-refusals" ]; then
    cat "$fi_d/image-refusals" >&2
    fail 'refusing the runtime capture: its images do not account for every parsed floor unit'
  fi
}

json_list() {  # lines on stdin -> "a", "b"
  first=1
  while IFS= read -r v; do
    plain "$v"
    [ "$first" = 1 ] || printf ', '
    printf '"%s"' "$v"
    first=0
  done
}

rows() { if [ "$(head -c 1 "$1")" = '#' ]; then echo $(($(wc -l <"$1") - 1)); else wc -l <"$1" | tr -d ' '; fi; }

build() {
  prefix= out= runtime= recipe_opt=
  floor_sdk= newer_sdk=
  tmpl=$(mktemp -d "${TMPDIR:-/tmp}/objc-reference-args.XXXXXX") || fail 'cannot create a temporary'
  trap 'rm -rf "$tmpl"' EXIT
  : >"$tmpl/floor"; : >"$tmpl/newer"
  while [ "$#" -gt 0 ]; do
    [ "$#" -ge 2 ] || usage
    case "$1" in
      --clang-prefix) [ -z "$prefix" ] || usage; prefix=$2 ;;
      --output) [ -z "$out" ] || usage; out=$2 ;;
      --runtime) [ -z "$runtime" ] || usage; runtime=$2 ;;
      --recipe) [ -z "$recipe_opt" ] || usage; recipe_opt=1 RECIPE=$2 ;;
      --floor-header) printf '%s\n' "$2" >>"$tmpl/floor" ;;
      --newer-header) printf '%s\n' "$2" >>"$tmpl/newer" ;;
      --floor-sdk) [ -z "$floor_sdk" ] || usage; floor_sdk=$2 ;;
      --newer-sdk) [ -z "$newer_sdk" ] || usage; newer_sdk=$2 ;;
      *) usage ;;
    esac
    shift 2
  done
  [ -n "$prefix" ] && [ -n "$out" ] || usage
  recipe_load
  [ -n "${DRYDOCK_OBJC:-}" ] && [ -x "$DRYDOCK_OBJC" ] || fail 'build needs DRYDOCK_OBJC, the built drydock-objc, to digest each SDK header tree'
  [ -z "$runtime" ] || check_runtime "$runtime"
  work=$(new_dir "$out")
  trap 'rm -rf "$tmpl" "$work"' EXIT
  sdk_facts "$FLOOR_SDK_ARCH" floor "$work" "$tmpl/floor" "$floor_sdk"
  sdk_facts "$NEWER_SDK_ARCH" newer "$work" "$tmpl/newer" "$newer_sdk"
  [ -z "$runtime" ] || [ ! -d "$work/floor.units.d" ] || floor_images
  if [ -f "$work/floor.coverage" ] || [ -f "$work/newer.coverage" ]; then
    { printf '# objc-coverage 1\n'; cat "$work"/*.coverage | LC_ALL=C sort; } >"$work/coverage.tsv"
  fi
  # spec: the compiled-reader design's "Argument registers at a C call" -- no SDK header declares the
  #       runtime calls the compiler itself emits (__stack_chk_fail), so they are reviewed by hand in
  #       floor-functions-builtin.tsv and copied, never generated.
  cp "$ROOT/reference/objc/floor-functions-builtin.tsv" "$work/" || fail 'cannot copy the builtin function catalog'
  resource=$("$prefix/bin/clang" -print-resource-dir) || fail 'cannot query the compiler resource directory'
  clang_version=$("$prefix/bin/clang" --version | head -1)
  package=$(tr -d '[:space:]' <"$ROOT/components/objc-reference-clang/version")
  if [ -n "$runtime" ]; then
    cp "$runtime/floor-runtime.tsv" "$runtime/cluster-witnesses.json" "$work/" || fail 'cannot copy the runtime capture'
  fi
  m="$work/manifest.json.new"
  {
    printf '{\n  "schema": 1,\n'
    printf '  "recipe": {"name": "%s", "sha256": "%s"},\n' "$(recipe_get name)" "$(sha "$RECIPE")"
    for side in floor newer; do
      read -r archive archive_sha tree <"$work/$side.identity"
      target=$(cat "$work/$side.target")
      plain "$archive"; plain "$target"
      printf '  "%s_sdk": {\n' "$side"
      printf '    "archive": "%s",\n    "archive_sha256": "%s",\n    "header_tree_sha256": "%s",\n' "$archive" "$archive_sha" "$tree"
      if [ -d "$work/$side.units.d" ]; then
        printf '    "units": %s,\n    "headers_reached": %s,\n    "headers_excluded": %s,\n    "out_of_scope_headers": %s,\n    "non_h_headers": %s,\n' \
          "$(wc -l <"$work/$side.units.d/units" | tr -d ' ')" \
          "$(awk -F '\t' '$4 == "reached"' "$work/$side.coverage" | wc -l | tr -d ' ')" \
          "$(awk -F '\t' '$4 == "excluded"' "$work/$side.coverage" | wc -l | tr -d ' ')" \
          "$(awk -F '\t' 'NF == 3' "$work/$side.units.d/owners" | wc -l | tr -d ' ')" "$(cat "$work/$side.nonh")"
      else
        printf '    "headers": [%s],\n' "$(json_list <"$work/$side.headers")"
        if [ -s "$work/$side.reached" ]; then
          printf '    "reached_headers": [\n'
          while IFS= read -r v; do plain "$v"; done <"$work/$side.reached"
          sed 's/.*/      "&"/;$!s/$/,/' "$work/$side.reached"
          printf '    ],\n'
        else printf '    "reached_headers": [],\n'
        fi
      fi
      printf '    "parsed_target": "%s",\n    "facts": "%s-sdk.tsv",\n    "signatures": "%s-signatures.tsv"' "$target" "$side" "$side"
      [ "$side" != floor ] || printf ',\n    "functions": "floor-functions.tsv",\n    "builtin_functions": "floor-functions-builtin.tsv"'
      printf '\n  },\n'
    done
    if [ -d "$work/floor.units.d" ] && [ -d "$work/newer.units.d" ]; then
      # spec: scripts/objc-reference-set.sh header -- across sides a framework is its bundle name, a dylib its path.
      LC_ALL=C awk -F '\t' '
        FNR == 1 { bit = bit ? 2 : 1 }
        $3 == "parse" { id = $1; if ($2 == "framework") sub(/.*\//, "", id); seen[id] += bit }
        END { for (i in seen) { n[seen[i]]++; c++ }
              printf "  \"covered_units\": %d,\n  \"floor_only_units\": %d,\n  \"newer_only_units\": %d,\n  \"both_units\": %d,\n", c, n[1], n[2], n[3] }' \
        "$work/floor.units.d/units" "$work/newer.units.d/units"
    fi
    plain "$clang_version"; plain "$package"
    printf '  "extractor": {\n'
    printf '    "producer_sha256": "%s",\n' "$(sha "$ROOT/tools/objc-sdk-inventory.c")"
    printf '    "wrapper_sha256": "%s",\n' "$(sha "$HERE/objc-sdk-inventory.sh")"
    printf '    "clang_package": "%s",\n    "clang_version": "%s",\n' "$package" "$clang_version"
    LC_ALL=C sort -u "$work/floor.resources" "$work/newer.resources" >"$work/consumed.resources"
    printf '    "consumed_resource_headers": [%s],\n' "$(json_list <"$work/consumed.resources")"
    printf '    "consumed_resource_headers_sha256": "%s"\n  },\n' "$(while IFS= read -r f; do (cd "$resource" && shasum -a 256 "./$f"); done <"$work/consumed.resources" | shasum -a 256 | cut -c1-64)"
    if [ -n "$runtime" ]; then
      rt="$work/floor-runtime.tsv"
      ident() { awk -F '\t' -v k="$1" '$1 == "identity" && $2 == k {print $5}' "$rt"; }
      printf '  "runtime_status": "captured",\n  "runtime": {\n'
      for k in os build arch tool-source-sha256 tool-compiler host-sdk-sha256; do
        v=$(ident "$k"); plain "$v"
        printf '    "%s": "%s",\n' "$(printf '%s' "$k" | tr '-' '_')" "$v"
      done
      printf '    "root_selectors": [%s],\n' "$(printf '%s\n' $ROOT_SELECTORS | json_list)"
      printf '    "root_exceptions": [%s],\n' "$(printf '%s\n' $ROOT_EXCEPTIONS | json_list)"
      subjson=$([ -z "$ROOT_SUBSETS" ] || printf '%s\n' "$ROOT_SUBSETS" | while read -r s k e; do
        printf '{"selector": "%s", "kinds": [%s], "exceptions": [%s]}\n' "$s" \
          "$(printf '%s\n' "$k" | fold -w1 | json_list)" "$(printf '%s\n' $e | json_list)"
      done | awk '{printf "%s%s", (NR > 1 ? ", " : ""), $0}')
      printf '    "root_subset_exceptions": [%s],\n' "$subjson"
      printf '    "behavior_classes": [%s],\n' "$(printf '%s\n' $BEHAVIOR_CLASSES | json_list)"
      printf '    "absent_targets": [%s],\n' "$(printf '%s\n' "$ABSENT_TARGETS" | json_list)"
      awk -F '\t' '$1 == "override" || ($1 == "check" && $2 == "override-reason")' "$rt" | cut -f2,4,5,7 | tr '\t' '\n' |
        while IFS= read -r v; do plain "$v"; done || exit 4
      # platform: bash 3.2 splits a "$(...)" whose awk program holds \" into several words, so the
      #           quote is made from its code (34) and the result taken by plain assignment.
      ovjson=$(awk -F '\t' '
        BEGIN { q = sprintf("%c", 34) }
        $1 == "check" && $2 == "override-reason" { r[$4] = $5 }
        $1 == "override" {
          printf "%s{%sframework%s: %s%s%s, %ssource%s: %s%s%s, %ssha256%s: %s%s%s, %ssignature%s: %s%s%s, %sreason%s: %s%s%s}",
            (n++ ? ", " : ""), q, q, q, $2, q, q, q, q, $4, q, q, q, q, $5, q, q, q, q, $7, q, q, q, q, r[$2], q }' "$rt")
      printf '    "framework_overrides": [%s],\n' "$ovjson"
      printf '    "required_images": [\n'
      awk -F '\t' '$1 == "image" && $6 == "required" {print $4 " " $5}' "$rt" | LC_ALL=C sort | {
        first=1
        while read -r p u; do
          plain "$p"; plain "$u"
          [ "$first" = 1 ] || printf ',\n'
          printf '      {"path": "%s", "uuid": "%s"}' "$p" "$u"
          first=0
        done
        printf '\n'
      }
      [ $? -eq 0 ] || return 1
      printf '    ],\n'
      if [ -d "$work/floor.units.d" ] || [ -n "$IMAGE_EXCLUSIONS" ]; then
        if [ -z "$IMAGE_EXCLUSIONS" ]; then printf '    "image_exclusions": [],\n'
        else
          printf '%s\n' "$IMAGE_EXCLUSIONS" | LC_ALL=C sort >"$work/exclusions"
          while IFS= read -r v; do plain "${v%% *}"; plain "${v#* }"; done <"$work/exclusions"
          printf '    "image_exclusions": [\n'
          awk '{ p = $0; sub(/ .*/, "", p); printf "%s      {\"path\": \"%s\", \"reason\": \"%s\"}", (NR > 1 ? ",\n" : ""), p, substr($0, length(p) + 2) }
               END { printf "\n" }' "$work/exclusions"
          printf '    ],\n'
          rm -f "$work/exclusions"
        fi
      fi
      printf '    "loaded_images": %s,\n' "$(awk -F '\t' '$1 == "image"' "$rt" | wc -l | tr -d ' ')"
      printf '    "loaded_images_sha256": "%s",\n' "$(awk -F '\t' '$1 == "image"' "$rt" | shasum -a 256 | cut -c1-64)"
      printf '    "facts": "floor-runtime.tsv",\n    "cluster_witnesses": "cluster-witnesses.json"\n  },\n'
    else
      printf '  "runtime_status": "not-captured",\n  "runtime": null,\n'
    fi
    printf '  "files": [\n'
    first=1
    for f in cluster-witnesses.json coverage.tsv floor-functions-builtin.tsv floor-functions.tsv floor-runtime.tsv floor-sdk.tsv floor-signatures.tsv newer-sdk.tsv newer-signatures.tsv; do
      [ -f "$work/$f" ] || continue
      [ "$first" = 1 ] || printf ',\n'
      case "$f" in
        *.json) n=$(grep -c '"id": ' "$work/$f" || :) ;;
        *) n=$(rows "$work/$f") ;;
      esac
      printf '    {"name": "%s", "sha256": "%s", "rows": %s}' "$f" "$(sha "$work/$f")" "$n"
      first=0
    done
    printf '\n  ]\n}\n'
  } >"$m"
  rm -f "$work"/*.identity "$work"/*.args "$work"/*.headers "$work"/*.log "$work"/*.resources "$work"/*.reached \
    "$work"/*.target "$work"/*.coverage "$work"/*.nonh
  rm -rf "$work"/*.units.d
  mv "$m" "$work/manifest.json"
  verify "$work" >/dev/null
  mv "$work" "$out" || fail "cannot move the reference set into $out"
  trap - EXIT
  rm -rf "$tmpl"
  echo "objc-reference-set: built $out" >&2
}

manifest_block() {  # $1 reference dir  $2 side: the lines of the side's SDK block
  awk -v side="$2" '$0 == "  \"" side "_sdk\": {" {b = 1; next} b && $0 ~ /^  }/ {exit} b' "$1/manifest.json"
}

verify() {
  [ "$#" = 1 ] || usage
  d=$1
  [ -r "$d/manifest.json" ] || fail "no readable manifest in $d"
  grep -q '^  "schema": 1,$' "$d/manifest.json" || fail "$d/manifest.json is not schema 1"
  listed=$(sed -n 's/^    {"name": "\([^"]*\)", "sha256": "\([0-9a-f]\{64\}\)", "rows": \([0-9]*\)},\{0,1\}$/\1 \2 \3/p' "$d/manifest.json")
  [ -n "$listed" ] || fail "$d/manifest.json lists no files"
  printf '%s\n' "$listed" | while read -r f h n; do
    [ -f "$d/$f" ] && [ ! -L "$d/$f" ] || fail "$d/$f is missing"
    [ "$(sha "$d/$f")" = "$h" ] || fail "$d/$f does not match the manifest"
    case "$f" in
      *.json) got=$(grep -c '"id": ' "$d/$f" || :) ;;
      *) got=$(rows "$d/$f") ;;
    esac
    [ "$got" = "$n" ] || fail "$d/$f has $got rows, the manifest says $n"
    case "$f" in
      *-signatures.tsv) [ "$(head -1 "$d/$f")" = '# objc-signatures 2' ] || fail "$d/$f lacks its schema line" ;;
      *-functions.tsv)
        [ "$(head -1 "$d/$f")" = '# objc-functions 1' ] || fail "$d/$f lacks its schema line"
        awk -F '\t' 'NR > 1 && NF != 5 {exit 1}' "$d/$f" || fail "$d/$f is not five-column functions" ;;
      *-sdk.tsv) awk -F '\t' 'NF != 11 {exit 1}' "$d/$f" || fail "$d/$f is not eleven-column facts" ;;
      floor-runtime.tsv)
        case "$(head -1 "$d/$f")" in '# objc-runtime 1' | '# objc-runtime 2') ;; *) fail "$d/$f lacks its schema line" ;; esac
        schema2_check "$d/$f" || exit 4 ;;
      coverage.tsv)
        [ "$(head -1 "$d/$f")" = '# objc-coverage 1' ] || fail "$d/$f lacks its schema line"
        awk -F '\t' -v file="$d/$f" 'NR > 1 {
            ok = NF == 5 && ($1 == "floor" || $1 == "newer") && $2 != ""
            if ($4 == "reached") ok = ok && $2 != "-" && $3 != "-" && $5 == "-"
            else if ($4 == "excluded") ok = ok && $3 != "-" && $5 != "-"
            else if ($4 == "unit-excluded") ok = ok && $2 != "-" && $3 == "-" && $5 != "-"
            else if ($4 == "out-of-scope") ok = ok && $2 == "-" && $3 != "-" && $5 != "-"
            else ok = 0
            if (!ok) { print "objc-reference-set: " file " line " NR " is not a coverage row: " $0 > "/dev/stderr"; exit 1 } }' "$d/$f" || exit 4
        tail -n +2 "$d/$f" | LC_ALL=C sort -c -u 2>/dev/null || fail "$d/$f: rows are not sorted and unique"
        for side in floor newer; do
          for k in reached excluded; do
            want=$(manifest_block "$d" "$side" | sed -n "s/^    \"headers_$k\": \([0-9]*\),\$/\1/p")
            got=$(awk -F '\t' -v s="$side" -v k="$k" '$1 == s && $4 == k' "$d/$f" | wc -l | tr -d ' ')
            [ -n "$want" ] || [ "$got" = 0 ] || fail "$d/$f has $side rows, but the manifest counts no $side headers_$k"
            [ -z "$want" ] || [ "$got" = "$want" ] || fail "$d/$f has $got $side $k headers, the manifest says $want"
          done
        done ;;
    esac
  done || exit 4
  # spec: scripts/objc-reference-set.sh header -- a side that parsed units (it counts headers_reached) has its coverage.tsv.
  units_sides=$(for side in floor newer; do manifest_block "$d" "$side" | grep -q '^    "headers_reached": ' && echo "$side"; done | tr '\n' ' ')
  if printf '%s\n' "$listed" | grep -q '^coverage.tsv '; then
    [ -n "$units_sides" ] || fail "$d/manifest.json lists coverage.tsv, but no side parsed units"
  else
    [ -z "$units_sides" ] || fail "$d/manifest.json does not list coverage.tsv for its units-mode sides: $units_sides"
  fi
  if [ -f "$d/floor-functions-builtin.tsv" ] && [ -f "$d/floor-functions.tsv" ]; then
    dup=$(awk -F '\t' 'FNR == 1 { f++; next } f == 1 { a[$1] = 1 } f == 2 && ($1 in a) { print $1; exit }' \
      "$d/floor-functions.tsv" "$d/floor-functions-builtin.tsv")
    [ -z "$dup" ] || fail "$d: $dup is in both floor-functions.tsv and floor-functions-builtin.tsv"
  fi
  for f in "$d"/* "$d"/.[!.]*; do
    [ -e "$f" ] || continue
    b=$(basename -- "$f")
    [ "$b" = manifest.json ] && continue
    printf '%s\n' "$listed" | cut -d' ' -f1 | grep -qxF "$b" || fail "$d/$b is not in the manifest"
  done
  case "$(sed -n 's/^  "runtime_status": "\(.*\)",$/\1/p' "$d/manifest.json")" in
    captured) printf '%s\n' "$listed" | grep -q '^floor-runtime.tsv ' || fail 'runtime captured but not listed' ;;
    not-captured) ! printf '%s\n' "$listed" | grep -q '^floor-runtime.tsv ' || fail 'runtime listed but not captured' ;;
    *) fail "$d/manifest.json has no runtime_status" ;;
  esac
  if [ -n "${verify_recipe:-}" ]; then
    named=$(sed -n 's/^  "recipe": {"name": "\([^"]*\)", "sha256": "\([0-9a-f]\{64\}\)"},$/\1 \2/p' "$d/manifest.json")
    [ -n "$named" ] || fail "$d/manifest.json names no recipe"
    [ "${named#* }" = "$(sha "$RECIPE")" ] || fail "$d/manifest.json was built from recipe $named, not $RECIPE ($(sha "$RECIPE"))"
  fi
  echo "objc-reference-set: $d verified"
}

lookup() {
  [ "$#" = 4 ] || usage
  d=$1 cls=$2 kind=$3 sel=$4
  case "$kind" in +|-) ;; *) usage ;; esac
  verify "$d" 2>/dev/null || fail "$d does not verify"
  for side in floor newer; do
    awk -F '\t' -v side="$side" -v c="$cls" -v k="$kind" -v s="$sel" '
      $1 == "class" { sup[$3] = $5; intro[$3] = $7; known[$3] = 1 }
      ($1 == "method" || $1 == "property-get" || $1 == "property-set") && $4 == k && $5 == s {
        hit[$3] = $7 "\t" $8 "\t" $9 "\t" $10 "\t" $11 }
      END {
        if (!known[c]) { print side "-sdk\tno-class\t" c; exit }
        for (o = c; o != "-" && o != ""; o = sup[o])
          if (o in hit) { print side "-sdk\tdeclared\t" o "\t" hit[o] "\tclass-introduced\t" intro[c]; exit }
        print side "-sdk\tabsent\t-\tclass-introduced\t" intro[c]
      }' "$d/$side-sdk.tsv"
    if [ "$side" = floor ]; then
      if [ ! -f "$d/floor-runtime.tsv" ]; then
        printf 'floor-runtime\tnot-captured\n'
      else
        awk -F '\t' -v c="$cls" -v k="$kind" -v s="$sel" '
          NR == 1 { schema2 = $0 == "# objc-runtime 2" }
          $1 == "class" { sup[$2] = $4; root[$2] = $5; known[$2] = 1; droot[$2 SUBSEP $6] = $5 }
          $1 == "method" { measured[$2] = 1; if ($4 == s && $7 == "active") impl[$2 SUBSEP $3] = $6 }
          $1 == "witness" && $2 == c && $3 == k && $4 == s { w = $5 "\t" $6 "\troot\t" (schema2 ? droot[$2 SUBSEP $7] : $7) }
          END {
            if (w != "") { split(w, p, "\t"); print "floor-runtime\t" (p[1] == "-" ? "absent" : "resolves") "\t" w "\twitness"; exit }
            if (!known[c]) { print "floor-runtime\tno-class\t" c; exit }
            for (o = c; o != "-"; o = sup[o]) {
              if (!measured[o]) { print "floor-runtime\tunmeasured\t" o; exit }
              if ((o SUBSEP k) in impl) { print "floor-runtime\tresolves\t" k o "\t" impl[o SUBSEP k]; exit }
              if (k == "+" && sup[o] == "-" && ((o SUBSEP "-") in impl)) { print "floor-runtime\tresolves\t-" o "\t" impl[o SUBSEP "-"]; exit }
            }
            print "floor-runtime\tabsent\t-"
          }' "$d/floor-runtime.tsv"
      fi
    fi
  done
}

coverage() {
  if [ "${1:-}" = --recipe ]; then [ "$#" -ge 2 ] || usage; RECIPE=$2; shift 2; fi
  [ "$#" = 3 ] || usage
  d=$1 root=$2 side=$3
  case "$side" in floor|newer) ;; *) usage ;; esac
  verify "$d" >/dev/null || exit 4
  block() { manifest_block "$d" "$side"; }
  archive=$(block | sed -n 's/^    "archive": "\(.*\)",$/\1/p')
  case "$archive" in
    fixture) tree=$root ;;
    *.tar.xz) tree="$root/${archive%.tar.xz}" ;;
    *) fail "$d/manifest.json names no $side SDK archive" ;;
  esac
  [ -d "$tree" ] || fail "no $side SDK tree at $tree"
  cv=$(mktemp -d "${TMPDIR:-/tmp}/objc-reference-coverage.XXXXXX") || fail 'cannot create a temporary'
  trap 'rm -rf "$cv"' EXIT
  (cd "$tree" && find . -type f -name '*.h') | sed 's|^\./||' | LC_ALL=C sort >"$cv/all"
  if block | grep -q '^    "headers_reached": '; then
    # spec: scripts/objc-reference-set.sh header -- coverage.tsv is what a fresh units run under the same recipe gives: each
#       row's UNIT its owner, its unit-, header- and out-of-scope exclusions exactly, every header a parsed unit holds a row.
    named=$(sed -n 's/^  "recipe": {"name": "\([^"]*\)", "sha256": "\([0-9a-f]\{64\}\)"},$/\1 \2/p' "$d/manifest.json")
    [ "${named#* }" = "$(sha "$RECIPE")" ] || fail "$d/manifest.json was built from recipe $named, not $RECIPE ($(sha "$RECIPE"))"
    awk -F '\t' -v s="$side" '$1 == s' "$d/coverage.tsv" >"$cv/rows"
    awk -F '\t' '$4 == "reached" {print $3}' "$cv/rows" | LC_ALL=C sort >"$cv/reached"
    awk -F '\t' '$3 != "-" && $4 != "out-of-scope" {print $3}' "$cv/rows" | LC_ALL=C sort >"$cv/named"
    stray=$(LC_ALL=C comm -13 "$cv/all" "$cv/named" | head -1)
    [ -z "$stray" ] || fail "header $stray in coverage.tsv is not in $tree"
    sh "$0" units --recipe "$RECIPE" --owners "$cv/owners" "$tree" "$side" >"$cv/units" || fail "cannot list the $side units of $tree"
    LC_ALL=C awk -F '\t' -v side="$side" '
      function refuse(m) { print "objc-reference-set: " m > "/dev/stderr"; bad = 1 }
      function rest(l, k) { return substr(l, length(k) + 1) }
      BEGIN { kinds["header-exclusion " side " "] = "excluded"; kinds["out-of-scope " side " "] = "out-of-scope" }
      FILENAME == ARGV[1] { status[$1] = $3; if ($3 == "excluded") want[side "\t" $1 "\t-\tunit-excluded\t" $4] = 1; next }
      FILENAME == ARGV[2] { if (NF == 2) owner[$1] = $2; next }
      FILENAME == ARGV[3] {
        for (k in kinds) if (substr($0, 1, length(k)) == k) {
          h = rest($0, k); r = h; sub(/ .*/, "", h); r = substr(r, length(h) + 2)
          if (kinds[k] == "excluded") { hex[h] = 1; want[side "\t" owner[h] "\t" h "\texcluded\t" r] = 1 }
          else want[side "\t-\t" h "\tout-of-scope\t" r] = 1
        }
        next
      }
      $4 == "reached" {
        if (!($3 in owner) || owner[$3] == "-" || ($3 in hex)) refuse("the " side " row " $2 " " $3 " reached names a header units would not have reached")
        else if (owner[$3] != $2) refuse("the " side " row " $2 " " $3 " reached names the wrong unit: units says " owner[$3])
        got[$3] = 1; named[$2] = 1; next
      }
      { if (!($0 in want)) refuse("the " side " row " $2 " " $3 " " $4 " is not what units and the recipe give"); seen[$0] = 1; if ($4 == "excluded") { got[$3] = 1; named[$2] = 1 } }
      END {
        for (w in want) if (!(w in seen)) { split(w, f, "\t"); refuse("the " side " row " f[2] " " f[3] " " f[4] " is missing from coverage.tsv") }
        for (u in status) if (status[u] == "parse" && !(u in named)) refuse("the " side " unit " u " is not in coverage.tsv")
        for (h in owner) if (status[owner[h]] == "parse" && !(h in got)) refuse("the " side " header " h " is not in coverage.tsv")
        exit bad
      }' "$cv/units" "$cv/owners" "$RECIPE" "$cv/rows" || fail "coverage.tsv does not account for the $side SDK tree at $tree"
  else
    block | awk '/^    \]/ {exit} r {gsub(/^ *"|",?$/, ""); print} $0 == "    \"reached_headers\": [" {r = 1}' | LC_ALL=C sort >"$cv/reached"
    block | grep -q '^    "reached_headers": ' || fail "$d/manifest.json lists no $side reached_headers"
    stray=$(LC_ALL=C comm -13 "$cv/all" "$cv/reached" | head -1)
    [ -z "$stray" ] || fail "reached header $stray is not in $tree"
  fi
  LC_ALL=C awk -F '\t' -v reached="$cv/reached" '
    function unit(p) { if (match(p, /.*\.framework\//)) return substr(p, 1, RLENGTH - 1); if (sub(/\/[^\/]*$/, "", p)) return p; return "." }
    BEGIN { while ((getline line < reached) > 0) r[line] = 1 }
    { u = unit($0); if (!(u in total)) miss[u] = "-"; total[u]++
      if ($0 in r) got[u]++; else if (miss[u] == "-") miss[u] = $0 }
    END { for (u in total) print u "\t" total[u] "\t" (got[u] + 0) "\t" miss[u] }' "$cv/all" | LC_ALL=C sort
  rm -rf "$cv"; trap - EXIT
}

physical() {
  ph_p=$1 ph_n=0
  while [ -L "$ph_p" ]; do
    ph_n=$((ph_n + 1)); [ "$ph_n" -le 40 ] || return 1
    ph_t=$(readlink "$ph_p")
    case "$ph_t" in /*) ph_p=$ph_t ;; *) ph_p=$(dirname -- "$ph_p")/$ph_t ;; esac
  done
  if [ -d "$ph_p" ]; then (CDPATH= cd -P -- "$ph_p" && pwd -P)
  elif [ -e "$ph_p" ]; then ph_d=$(CDPATH= cd -P -- "$(dirname -- "$ph_p")" && pwd -P) && printf '%s/%s\n' "$ph_d" "$(basename -- "$ph_p")"
  else return 1; fi
}

units() {
  owners= u_recipe=
  while [ "$#" -gt 2 ]; do
    case "$1" in
      --recipe) [ -z "$u_recipe" ] || usage; u_recipe=1 RECIPE=$2 ;;
      --owners) [ -z "$owners" ] || usage; owners=$2 ;;
      *) usage ;;
    esac
    shift 2
  done
  [ "$#" = 2 ] || usage
  side=$2
  case "$side" in floor|newer) ;; *) usage ;; esac
  recipe_check reference
  sdk=$(CDPATH= cd -P -- "$1" 2>/dev/null && pwd -P) || fail "no SDK tree at $1"
  uw=$(mktemp -d "${TMPDIR:-/tmp}/objc-reference-units.XXXXXX") || fail 'cannot create a temporary'
  trap 'rm -rf "$uw"' EXIT
  : >"$uw/facts"; : >"$uw/links"
  rel() { awk -v p="$sdk/" -v tag="$1" -v u="${2:-}" '
    { if (substr($0, 1, length(p)) == p) print tag (u == "" ? "" : "\t" u) "\t" substr($0, length(p) + 1)
      else print "bad\t" $0 " is outside the SDK " p }'; }
  # spec: scripts/objc-reference-set.sh header -- a framework unit's headers are the files physically below its
  #       current Headers/; a nested framework is reached through NAME.framework/Frameworks, never a non-current
  #       version; a framework that is a symlink is the unit it resolves to, not another.
  (cd "$sdk/System/Library/Frameworks" 2>/dev/null && ls -d -- *.framework 2>/dev/null) |
    sed 's|^|System/Library/Frameworks/|' >"$uw/level"
  while [ -s "$uw/level" ]; do
    : >"$uw/next"
    while IFS= read -r u; do
      hdir=
      if [ -d "$sdk/$u/Headers" ]; then hdir=$sdk/$u/Headers
      elif [ -d "$sdk/$u/Versions/Current/Headers" ]; then hdir=$sdk/$u/Versions/Current/Headers; fi
      if [ -z "$hdir" ]; then printf 'none\t%s\n' "$u" >>"$uw/facts"
      elif [ -L "$sdk/$u" ]; then physical "$sdk/$u" | rel alias "$u" >>"$uw/facts"
      else
        physical "$sdk/$u" | rel fwdir "$u" >>"$uw/facts"
        if hd=$(physical "$hdir"); then
          printf 'unit\t%s\tframework\n' "$u" >>"$uw/facts"
          printf '%s\n' "$hd" | rel hdir "$u" >>"$uw/facts"
          find "$hd" -type f -name '*.h' | rel own "$u" >>"$uw/facts"
          find "$hd" -type l >>"$uw/links"
        else printf 'bad\t%s does not resolve\n' "${hdir#"$sdk/"}" >>"$uw/facts"; fi
      fi
      [ ! -L "$sdk/$u" ] || continue
      if [ -d "$sdk/$u/Frameworks" ]; then
        (cd "$sdk/$u/Frameworks" && ls -d -- *.framework 2>/dev/null) | sed "s|^|$u/Frameworks/|" >>"$uw/next"
      fi
    done <"$uw/level"
    mv "$uw/next" "$uw/level"
  done
  find "$sdk" -type f -name '*.h' | rel all >>"$uw/facts"
  if [ -d "$sdk/usr/include" ]; then
    ui=$(physical "$sdk/usr/include") || fail "$sdk/usr/include does not resolve"
    find "$ui" -type f -name '*.h' | rel inc >>"$uw/facts"
    find "$ui" -type l >>"$uw/links"
  fi
  # spec: scripts/objc-reference-set.sh header -- a symlink contributes nothing of its own: each header it reaches
  #       must be one a unit holds physically (or an excluded one), so nothing it names is counted twice or lost.
  while IFS= read -r l; do
    lr=$(printf '%s\n' "$l" | rel x | cut -f2-)
    if ! t=$(physical "$l"); then printf 'bad\tsymlink %s does not resolve\n' "$lr" >>"$uw/facts"
    elif [ -d "$t" ]; then find "$t" -type f -name '*.h' | rel link "$lr" >>"$uw/facts"
    else case "$l" in *.h) printf '%s\n' "$t" | rel link "$lr" >>"$uw/facts" ;; esac; fi
  done <"$uw/links"
  # spec: scripts/objc-reference-set.sh header -- a unit-include directory is a directory of this SDK, resolved inside it
  #       and not the SDK itself (the producer refuses that too).
  recipe_list unit-include | while read -r ui_s ui_u ui_d; do
    [ "$ui_s" = "$side" ] || continue
    ui_ok=
    if ui_r=$(physical "$sdk/$ui_d") && [ -d "$ui_r" ] && [ "$ui_r" != "$sdk" ]; then case "$ui_r" in "$sdk"/*) ui_ok=1 ;; esac; fi
    [ -n "$ui_ok" ] || printf 'bad\tunit-include %s %s names %s, not a directory of this SDK\n' "$side" "$ui_u" "$ui_d"
  done >>"$uw/facts"
  LC_ALL=C sort -u "$uw/facts" -o "$uw/facts"
  : >"$uw/rows"; : >"$uw/refusals"
  LC_ALL=C awk -v side="$side" -v rows="$uw/rows" -v refs="$uw/refusals" -v owners="$owners" '
    function refuse(m) { print m > refs }
    function hold(h, u) {
      if ((h in owner) && owner[h] != u) refuse("header " h " belongs to both " (owner[h] < u ? owner[h] " and " u : u " and " owner[h]))
      owner[h] = u
    }
    function base(p) { sub(/.*\//, "", p); return p }
    function carried(h) { if (h !~ /^[A-Za-z0-9._+-]+(\/[A-Za-z0-9._+-]+)*$/) refuse("header " h " has a character a header list cannot carry") }
    function fixed(n,   i, w) { w = 0; for (i = 1; i <= n; i++) w += length($i) + 1; return substr($0, w + 1) }
    FILENAME == ARGV[1] {
      split($0, f, "\t")
      if (f[1] == "unit") kind[f[2]] = f[3]
      else if (f[1] == "hdir") hdir[f[2]] = f[3]
      else if (f[1] == "own") { nown[f[2]]++; own[f[2], nown[f[2]]] = f[3] }
      else if (f[1] == "inc") inc[++ninc] = f[2]
      else if (f[1] == "link") { lk[++nl] = f[2]; lt[nl] = f[3] }
      else if (f[1] == "fwdir") dirof[f[3]] = f[2]
      else if (f[1] == "alias") { al[++na] = f[2]; at[na] = f[3] }
      else if (f[1] == "bad") refuse(f[2])
      else if (f[1] == "all") all[++nall] = f[2]
      next
    }
    /^#/ || /^$/ || $2 != side { next }
    $1 == "unit-exclusion" { uex[$3] = fixed(3) }
    $1 == "header-exclusion" { hex[$3] = fixed(3) }
    $1 == "unit-headers" { uh[$3] = fixed(3) }
    $1 == "usr-include-unit" { pfx[$3] = $4 }
    $1 == "unit-include" { incu[$3] = 1 }
    $1 == "unit-context" { nctx++; ctxu[nctx] = $3; ctxh[nctx] = $4 }
    $1 == "out-of-scope" { oos[$3] = 1 }
    END {
      for (i = 1; i <= ninc; i++) { hold(inc[i], "usr/include"); carried(inc[i]) }
      for (u in nown) if (!(u in uex)) for (j = 1; j <= nown[u]; j++) { hold(own[u, j], u); carried(own[u, j]) }
      for (u in nown) if (u in uex) for (j = 1; j <= nown[u]; j++) if (!(own[u, j] in owner)) owner[own[u, j]] = u
      for (i = 1; i <= na; i++) if (!(at[i] in dirof)) refuse("framework " al[i] " is a symlink to " at[i] ", which is no unit")
      for (u in kind) {
        b = base(u)
        if (b in bundle) refuse("units " (bundle[b] < u ? bundle[b] " and " u : u " and " bundle[b]) " share the bundle name " b)
        bundle[b] = u
      }
      for (i = 1; i <= nl; i++) {
        if (!(lk[i] in linkto)) linkto[lk[i]] = lt[i]
        if (!(lt[i] in owner)) refuse("symlink " lk[i] " reaches " lt[i] ", a header no unit holds")
      }
      for (i = 1; i <= ninc; i++) {
        h = inc[i]; best = ""
        for (p in pfx) if ((h == p || substr(h, 1, length(p) + 1) == p "/") && length(p) > length(best)) best = p
        if (best == "") { if (!(h in hex)) refuse("usr/include header " h " matches no usr-include-unit and no header-exclusion"); continue }
        hits[best]++; d = pfx[best]; kind[d] = "dylib"; owner[h] = d
        if (!(h in hex)) list[d] = list[d] (list[d] == "" ? "" : " ") h
      }
      for (p in pfx) if (!hits[p]) refuse("usr-include-unit " side " " p " matches no header")
      for (u in kind) if (kind[u] == "framework") {
        want = base(u); sub(/\.framework$/, ".h", want); m = ""
        for (j = 1; j <= nown[u]; j++) {
          h = own[u, j]
          if (substr(h, 1, length(h) - length(base(h)) - 1) != hdir[u] || tolower(base(h)) != tolower(want) || (h in hex)) continue
          if (m == "" || base(h) == want) m = h
        }
        l = m
        for (j = 1; j <= nown[u]; j++) { h = own[u, j]; if (h != m && !(h in hex)) l = l (l == "" ? "" : " ") h }
        list[u] = l
      }
      for (u in uh) {
        if (!(u in kind)) { refuse("unit-headers " side " " u " names no unit of this SDK"); continue }
        n = split(uh[u], hs, " "); delete once
        for (j = 1; j <= n; j++) {
          if (!(hs[j] in owner)) refuse("unit-headers " side " " u " names " hs[j] ", not a header of this SDK")
          else if (owner[hs[j]] != u) refuse("unit-headers " side " " u " names " hs[j] ", a header of " owner[hs[j]])
          if (hs[j] in hex) refuse("unit-headers " side " " u " names " hs[j] ", which a header-exclusion removes")
          if (hs[j] in once) refuse("unit-headers " side " " u " names " hs[j] " twice")
          once[hs[j]] = 1
        }
        list[u] = uh[u]
      }
      for (u in incu)
        if (!(u in kind)) refuse("unit-include " side " " u " names no unit of this SDK")
        else if (u in uex) refuse("unit-include " side " " u " names the excluded unit")
      for (i = 1; i <= nctx; i++) {
        u = ctxu[i]; h = ctxh[i]; p = "unit-context " side " " u
        if (!(u in kind)) refuse(p " names no unit of this SDK")
        else if (u in uex) refuse(p " names the excluded unit")
        else if (!(h in owner) || owner[h] == "usr/include") refuse(p " names " h ", a header no unit holds")
        else if (owner[h] == u) refuse(p " names " h ", its own header")
        else if (owner[h] in uex) refuse(p " names " h ", a header of the excluded unit " owner[h])
        else if (h in hex) refuse(p " names " h ", which a header-exclusion removes")
      }
      for (u in uex) if (!(u in kind)) refuse("unit-exclusion " side " " u " names no unit of this SDK")
      for (h in hex)
        if (h in linkto) refuse("header-exclusion " side " " h " names a symlink to " linkto[h] ", not a header")
        else if (!(h in owner)) refuse("header-exclusion " side " " h " names no header a unit holds")
        else if (owner[h] in uex) refuse("header-exclusion " side " " h " names a header of the excluded unit " owner[h])
      for (i = 1; i <= nall; i++) {
        h = all[i]; best = ""
        for (p in oos) if ((h == p || substr(h, 1, length(p) + 1) == p "/") && length(p) > length(best)) best = p
        if (h in owner) { if (best != "") { refuse("out-of-scope " side " " best " holds " h ", a header of " owner[h]); over[best] = 1 } }
        else if (best == "") refuse("header " h " is in no unit and under no out-of-scope prefix")
        else { ohits[best]++; oosof[h] = best }
      }
      for (p in oos) if (!ohits[p] && !(p in over)) refuse("out-of-scope " side " " p " matches no header")
      for (u in kind)
        if (u in uex) print u "\t" kind[u] "\texcluded\t" uex[u] > rows
        else if (list[u] == "") refuse("unit " u " has no header to parse")
        else print u "\t" kind[u] "\tparse\t" list[u] > rows
      if (owners != "") {
        for (h in owner) print h "\t" (owner[h] == "usr/include" ? "-" : owner[h]) > owners
        for (h in oosof) print h "\t-\t" oosof[h] > owners
      }
    }' "$uw/facts" "$RECIPE"
  awk -F '\t' '$1 == "none" { print "objc-reference-set: no headers: " $2 }' "$uw/facts" >&2
  if [ -s "$uw/refusals" ]; then
    LC_ALL=C sort -u "$uw/refusals" | sed 's/^/objc-reference-set: /' >&2
    fail "refusing to list the $side units of $sdk"
  fi
  LC_ALL=C sort "$uw/rows"
  rm -rf "$uw"; trap - EXIT
}

diff_sets() {
  [ "$#" = 2 ] || usage
  [ -d "$1" ] || fail "no reference set at $1"
  [ -d "$2" ] || fail "no reference set at $2"
  dw=$(mktemp -d "${TMPDIR:-/tmp}/objc-reference-diff.XXXXXX") || fail 'cannot create a temporary'
  trap 'rm -rf "$dw"' EXIT
  : >"$dw/changes"; : >"$dw/summary"
  for side in "$1" "$2"; do
    echo manifest.json
    [ ! -f "$side/manifest.json" ] || sed -n 's/^    {"name": "\([^"]*\)", .*/\1/p' "$side/manifest.json"
  done | LC_ALL=C sort -u >"$dw/files"
  while IFS= read -r f; do
    case "$f" in
      .*|*/*|*[!A-Za-z0-9._-]*) fail "a manifest lists $f, which is no reference file" ;;
      *.tsv)
        for side in 1 2; do : >"$dw/s$side"; done
        [ ! -f "$1/$f" ] || LC_ALL=C sort -u "$1/$f" >"$dw/s1"
        [ ! -f "$2/$f" ] || LC_ALL=C sort -u "$2/$f" >"$dw/s2"
        LC_ALL=C awk -F '\t' -v OFS='\t' -v file="$f" -v changes="$dw/changes" -v summary="$dw/summary" '
          function spec(kind) {
            if (file ~ /-sdk\.tsv$/) return "1 2 3 4 5 11"
            if (file ~ /-signatures\.tsv$/) return "1 2 3 4 8"
            if (file ~ /^floor-functions/) return "1"
            if (file == "coverage.tsv") return "1 2 3"
            if (kind == "method") return "1 2 3 4 6"
            if (kind == "behavior") return "1 2 3 4 7"
            if (kind == "class" || kind == "image" || kind == "override" || kind == "identity") return "1 2"
            return "1 2 3 4"
          }
          function iskey(sp, i) { return index(" " sp " ", " " i " ") > 0 }
          function colname(i) {
            if (file ~ /-sdk\.tsv$/) { split("kind unit class method-kind name encoding introduced deprecated unavailable source container", nm, " "); return nm[i] }
            if (file == "coverage.tsv") { split("side unit header status reason", nm, " "); return nm[i] }
            return "col" i
          }
          function keyof(row,   f, nf, sp, nk, c, i, k) {
            if (row ~ /^#/) return "#header"
            nf = split(row, f, "\t"); sp = spec(f[1]); nk = split(sp, c, " ")
            k = f[c[1]]
            for (i = 2; i <= nk; i++) k = k " " f[c[i]]
            return k
          }
          function values(row,   f, nf, sp, i, v) {
            if (row ~ /^#/) return row
            nf = split(row, f, "\t"); sp = spec(f[1]); v = ""
            for (i = 1; i <= nf; i++) if (!iskey(sp, i)) v = v (v == "" ? "" : " ") f[i]
            return v
          }
          function detail(a, b,   fa, fb, na, nb, n, i, sp, d) {
            if (a ~ /^#/) return a " -> " b
            na = split(a, fa, "\t"); nb = split(b, fb, "\t"); n = na > nb ? na : nb; sp = spec(fa[1]); d = ""
            for (i = 1; i <= n; i++) if (!iskey(sp, i) && fa[i] != fb[i])
              d = d (d == "" ? "" : "; ") colname(i) " " fa[i] " -> " fb[i]
            return d
          }
          function groupvalues(g,   r, n, i, v) {
            n = split(g, r, "\n"); v = ""
            for (i = 1; i <= n; i++) v = v (v == "" ? "" : " | ") values(r[i])
            return v
          }
          function groupdetail(a, b) { return groupvalues(a) " -> " groupvalues(b) }
          { side = (FILENAME == ARGV[1]) ? 1 : 2 }
          {
            k = keyof($0)
            row[side, k] = ((side, k) in row) ? row[side, k] "\n" $0 : $0
            cnt[side, k]++; keys[k] = 1
          }
          END {
            for (k in keys) {
              if (!((1, k) in row)) { print "ADDED", file, k, groupvalues(row[2, k]) >> changes; add++ }
              else if (!((2, k) in row)) { print "REMOVED", file, k, groupvalues(row[1, k]) >> changes; rem++ }
              else if (row[1, k] != row[2, k]) { print "CHANGED", file, k, (cnt[1, k] > 1 || cnt[2, k] > 1) ? groupdetail(row[1, k], row[2, k]) : detail(row[1, k], row[2, k]) >> changes; chg++ }
            }
            if (add + rem + chg > 0) print file, "+" add + 0, "-" rem + 0, "~" chg + 0 >> summary
          }' "$dw/s1" "$dw/s2"
        ;;
      *.json)
        for side in 1 2; do : >"$dw/s$side"; done
        [ ! -f "$1/$f" ] || json_flatten <"$1/$f" >"$dw/s1"
        [ ! -f "$2/$f" ] || json_flatten <"$2/$f" >"$dw/s2"
        LC_ALL=C awk -F '\t' -v OFS='\t' -v file="$f" -v changes="$dw/changes" -v summary="$dw/summary" '
          { side = (FILENAME == ARGV[1]) ? 1 : 2 }
          $1 == "K" { v[side, $2] = $3; keys[$2] = 1; next }
          $1 == "B" { b[side, $2, $3] = 1; bl[$2 SUBSEP $3] = 1; has[side, $2] = 1; paths[$2] = 1 }
          END {
            for (k in keys) {
              if (!((1, k) in v)) { print "ADDED", file, k, v[2, k] >> changes; add++ }
              else if (!((2, k) in v)) { print "REMOVED", file, k, v[1, k] >> changes; rem++ }
              else if (v[1, k] != v[2, k]) { print "CHANGED", file, k, v[1, k] " -> " v[2, k] >> changes; chg++ }
            }
            for (k in bl) { split(k, p, SUBSEP); if (!((1, p[1], p[2]) in b)) added[p[1]]++; if (!((2, p[1], p[2]) in b)) removed[p[1]]++ }
            for (q in paths) {
              a = added[q] + 0; r = removed[q] + 0
              unit = q ~ /reached_headers$/ ? "headers" : "lines"
              if (!((1, q) in has)) { print "ADDED", file, q, "+" a " " unit >> changes; add++ }
              else if (!((2, q) in has)) { print "REMOVED", file, q, "-" r " " unit >> changes; rem++ }
              else if (a + r > 0) { print "CHANGED", file, q, "+" a " -" r " " unit >> changes; chg++ }
            }
            if (add + rem + chg > 0) print file, "+" add + 0, "-" rem + 0, "~" chg + 0 >> summary
          }' "$dw/s1" "$dw/s2"
        ;;
      *) fail "a manifest lists $f, which diff cannot compare" ;;
    esac
  done <"$dw/files"
  LC_ALL=C sort -t "$(printf '\t')" -k2,2 -k3,3 -k1,1 "$dw/changes"
  LC_ALL=C sort "$dw/summary"
  rm -rf "$dw"; trap - EXIT
}

json_flatten() {
  awk '
    function strip(s) { sub(/^ +/, "", s); sub(/,$/, "", s); return s }
    function keyname(line, indent,   k) { k = line; sub("^" indent "\"", "", k); sub(/".*/, "", k); return k }
    function valueof(line, indent,   r) { r = line; sub("^" indent "\"[^\"]*\": ", "", r); return r }
    /^  "[^"]*": / {
      top = keyname($0, "  "); r = valueof($0, "  "); cur = ""
      if (r ~ /[\[{]$/) cur = top; else print "K\t" top "\t" strip(r)
      next
    }
    /^    "[^"]*": / && top != "" {
      path = top "." keyname($0, "    "); r = valueof($0, "    "); cur = ""
      if (r ~ /[\[{]$/) cur = path; else print "K\t" path "\t" strip(r)
      next
    }
    /^ *[\]}],?$/ { next }
    cur == top && cur != "" && /^ *\{"(name|id)": "/ {
      e = $0; sub(/^ *\{"(name|id)": "/, "", e); sub(/".*/, "", e)
      print "K\t" top " " e "\t" strip($0); next
    }
    cur != "" { print "B\t" cur "\t" strip($0) }'
}

# spec: scripts/objc-reference-set.sh header -- a line of a prelude is an import of a <header> or has nothing in it that
#       could be, join or hide a directive.
prelude_check() {
  [ -f "$1" ] && [ -r "$1" ] || fail "unreadable prelude $1"
  LC_ALL=C awk '
    /^[ \t]*#[ \t]*(import|include)[ \t]*<[A-Za-z0-9_.\/+-]+>[ \t]*$/ { next }
    /#|%:|\?\?|\\|_Pragma|[^\t -~]/ { print "objc-reference-set: prelude line " NR " is neither an import of a <header> nor a declaration: " $0 > "/dev/stderr"; bad = 1 }
    END { exit bad }' "$1" || fail "refusing prelude $1"
}

ov_tmp= ov_mnt= ov_work=
overlay_mounted() { mount | grep -F " on $ov_mnt (" >/dev/null; }
overlay_detach() {
  # platform: a scanner can hold a new volume for a moment; forced, a read-only one loses nothing.
  [ -z "$ov_mnt" ] || hdiutil detach "$ov_mnt" >/dev/null 2>&1 || hdiutil detach -force "$ov_mnt" >/dev/null 2>&1 || ! overlay_mounted ||
    { echo "objc-reference-set: cannot detach $ov_mnt" >&2; return 1; }
  ov_mnt=
}
overlay_cleanup() {
  [ -z "$ov_work" ] || rm -rf "$ov_work"
  [ -n "$ov_tmp" ] || return 0
  if overlay_detach; then rm -rf "$ov_tmp"
  else find "$ov_tmp" -mindepth 1 -maxdepth 1 ! -name mnt -exec rm -rf {} +; fi
}

overlay_payload() {  # unpacks the recipe's packages into $ov_tmp/root; sets ov_url, ov_sha and ov_bytes
  ov_row=$(sh "$ROOT/tests/lib/pinned-input.sh" row "$ov_input") || fail "no pinned input $ov_input"
  ov_url=$(printf '%s\n' "$ov_row" | cut -f2) ov_sha=$(printf '%s\n' "$ov_row" | cut -f3)
  ov_dmg=$(sh "$ROOT/tests/lib/pinned-input.sh" fetch "$ov_input") || fail "cannot fetch $ov_input"
  ov_bytes=$(wc -c <"$ov_dmg" | tr -d ' ')
  mkdir "$ov_tmp/mnt" "$ov_tmp/pkg" "$ov_tmp/root"
  ov_mnt="$ov_tmp/mnt"
  hdiutil attach -nobrowse -readonly -mountpoint "$ov_mnt" "$ov_dmg" >/dev/null || { ov_mnt=; fail "cannot mount $ov_input"; }
  set -- "$ov_mnt"/*.pkg
  [ "$#" = 1 ] && [ -f "$1" ] && [ ! -L "$1" ] || fail "$ov_input does not hold one installer package"
  (cd "$ov_tmp/pkg" && xar -xf "$1") || fail "cannot unpack the installer in $ov_input"
  overlay_detach || exit 4
  recipe_list package >"$ov_tmp/packages"
  while IFS= read -r ov_p; do
    [ -f "$ov_tmp/pkg/$ov_p/Payload" ] && [ ! -L "$ov_tmp/pkg/$ov_p" ] || fail "$ov_input has no package $ov_p with a payload"
    gzip -dc <"$ov_tmp/pkg/$ov_p/Payload" >"$ov_tmp/cpio" || fail "the payload of $ov_p is not gzip"
    (cd "$ov_tmp/root" && cpio -idmu --quiet <"$ov_tmp/cpio") || fail "cannot unpack the payload of $ov_p"
    rm -f "$ov_tmp/cpio"
  done <"$ov_tmp/packages"
  rm -rf "$ov_tmp/pkg"
}

overlay_facts() {  # $ov_tmp/facts: what overlay-facts derives from the recipe's images
  set --
  while IFS= read -r ov_i; do
    # an image at its own path, through no link: a payload's link could lead to this host's files
    [ -f "$ov_tmp/root$ov_i" ] && [ ! -L "$ov_tmp/root$ov_i" ] &&
      [ "$(CDPATH= cd -P -- "$(dirname -- "$ov_tmp/root$ov_i")" && pwd -P)" = "$ov_tmp/root${ov_i%/*}" ] || fail "the payload has no image $ov_i"
    set -- "$@" --image "$ov_tmp/root$ov_i"
  done <"$ov_tmp/images"
  while read -r ov_i ov_h; do set -- "$@" --floor-added "$ov_i"; done <"$ov_tmp/added"
  while IFS= read -r ov_i; do set -- "$@" --weak-absent "$ov_i"; done <"$ov_tmp/absent"
  while IFS= read -r ov_i; do set -- "$@" --root-exception "$ov_i"; done <"$ov_tmp/roots"
  "$DRYDOCK_OBJC" overlay-facts --references "$ov_refs" "$@" --output "$ov_tmp/facts" || fail 'overlay-facts refused the images'
  { sed "s/\$/${TAB}payload/" "$ov_tmp/images"; sed "s/ .*/${TAB}floor-added/" "$ov_tmp/added"; } | LC_ALL=C sort >"$ov_tmp/want"
  cut -f2,6 "$ov_tmp/facts/images.tsv" | LC_ALL=C sort | diff "$ov_tmp/want" - >&2 || fail 'the images are not the ones the recipe names'
}

overlay_headers() {  # $ov_tmp/{public.tsv,signatures.tsv,headers} from the payload's Headers in the pinned parse SDK
  pinned_sdk "$(recipe_get parse-sdk-arch)"
  ov_sdk=$(CDPATH= cd -P -- "$sf_sdk" && pwd -P) || fail 'cannot read the parse SDK'
  recipe_list headers >"$ov_tmp/frameworks"
  : >"$ov_tmp/headers"; : >"$ov_tmp/under"
  while IFS= read -r ov_f; do
    ov_from=$(CDPATH= cd -P -- "$ov_tmp/root/$ov_f/Headers" 2>/dev/null && pwd -P) || fail "the payload has no $ov_f/Headers"
    ov_to=$(CDPATH= cd -P -- "$ov_sdk/$ov_f/Headers" 2>/dev/null && pwd -P) || fail "the parse SDK has no $ov_f/Headers"
    ov_rel=${ov_from#"$ov_tmp/root/"}
    [ "$ov_from" = "$ov_tmp/root/$ov_rel" ] && [ "$ov_to" = "$ov_sdk/$ov_rel" ] ||
      fail "$ov_f/Headers is $ov_from in the payload and $ov_to in the parse SDK"
    [ -z "$(find "$ov_from" ! -type f ! -type d)" ] || fail "$ov_f/Headers holds something that is neither a file nor a directory"
    ov_u=${ov_f##*/}; ov_u="$ov_rel/${ov_u%.framework}.h"
    [ -f "$ov_from/${ov_u##*/}" ] || fail "the payload has no umbrella header $ov_u"
    printf '%s\n' "$ov_u" >>"$ov_tmp/headers"
    printf '%s/\n' "$ov_rel" >>"$ov_tmp/under"
  done <"$ov_tmp/frameworks"
  set -- --clang-prefix "$prefix" --sdk "$ov_tmp/sdk" --target "$ov_target" --signature-output "$ov_tmp/all-signatures"
  [ -z "$ov_prelude" ] || set -- "$@" --header "$ov_prelude"
  if [ -n "$ov_macro" ]; then
    ov_mh=${ov_macro%% *} ov_mm=${ov_macro#* }
    # platform: the 11.3 SDK's API_UNAVAILABLE knows no visionos, which clang does; any other platform it lacks is a
    #           parse error. An SDK gives a compiler it does not know an empty API_UNAVAILABLE, so the last line asks.
    cat >"$ov_tmp/unavailable.h" <<EOF_UNAVAILABLE
#include <os/availability.h>
#ifdef $ov_mm
#error $ov_mm is defined before <$ov_mh>
#endif
#import <$ov_mh>
#ifndef $ov_mm
#error <$ov_mh> does not define $ov_mm
#endif
#undef $ov_mm
#define $ov_mm(...) API_UNAVAILABLE(__VA_ARGS__)
#ifndef __API_UNAVAILABLE_PLATFORM_visionos
#define __API_UNAVAILABLE_PLATFORM_visionos visionos,unavailable
#endif
#define DRYDOCK_TEXT_(...) #__VA_ARGS__
#define DRYDOCK_TEXT(...) DRYDOCK_TEXT_(__VA_ARGS__)
_Static_assert(sizeof DRYDOCK_TEXT($ov_mm(macos)) > 1, "the SDK's API_UNAVAILABLE is empty");
EOF_UNAVAILABLE
    grep -Eq "(^|/)${ov_mh%%/*}\\.framework\$" "$ov_tmp/frameworks" || fail "unavailable-macro: <$ov_mh> is in no headers framework"
    set -- "$@" --header "$ov_tmp/unavailable.h"
  fi
  cp -R "$sf_sdk" "$ov_tmp/sdk" || fail 'cannot copy the parse SDK'
  while IFS= read -r ov_u; do
    ov_rel=${ov_u%/*}
    rm -rf "$ov_tmp/sdk/$ov_rel" && cp -R "$ov_tmp/root/$ov_rel" "$ov_tmp/sdk/$ov_rel" || fail "cannot replace $ov_rel"
    set -- "$@" --header "$ov_tmp/sdk/$ov_u"
  done <"$ov_tmp/headers"
  sh "$HERE/objc-sdk-inventory.sh" "$@" >"$ov_tmp/all-public" 2>"$ov_tmp/log" ||
    { grep -E 'error:|^objc-sdk-inventory: ' "$ov_tmp/log" | head -5 >&2; fail 'the header parse failed'; }
  awk -F '\t' 'NR == FNR { under[$0]; next } { for (u in under) if (index($10, u) == 1) { print; next } }' "$ov_tmp/under" "$ov_tmp/all-public" >"$ov_tmp/public.tsv"
  awk -F '\t' 'NR == FNR { under[$0]; next } FNR == 1 { print; next } { for (u in under) if (index($7, u) == 1) { print; next } }' \
    "$ov_tmp/under" "$ov_tmp/all-signatures" >"$ov_tmp/signatures.tsv"
  [ -s "$ov_tmp/public.tsv" ] && [ "$(rows "$ov_tmp/signatures.tsv")" -gt 0 ] || fail 'the Headers declare nothing'
  ov_tree=$("$DRYDOCK_OBJC" evidence --sdk-digest-only --sdk-root "$ov_tmp/sdk") || fail "cannot digest the parse SDK's header tree"
}

overlay_manifest() {  # $ov_work/manifest.json, from what the steps above left
  ov_package=$(tr -d '[:space:]' <"$ROOT/components/objc-reference-clang/version")
  for v in "$ov_name" "$ov_input" "$ov_url" "$sf_tarball" "$ov_target" "$ov_package"; do plain "$v"; done
  [ -z "$ov_macro" ] || plain "$ov_macro"
  [ -z "$ov_prelude" ] || plain "${ov_prelude##*/}"
  tr '\t' '\n' <"$ov_tmp/facts/images.tsv" | while IFS= read -r v; do plain "$v"; done || exit 4
  tr '\t' ' ' <"$ov_tmp/facts/omitted.tsv" | LC_ALL=C sort -u >"$ov_tmp/omitted"
  for f in packages headers absent roots omitted; do json_list <"$ov_tmp/$f" >"$ov_tmp/$f.json" || exit 4; done
  {
    printf '{\n  "schema": 1,\n  "kind": "objc-overlay",\n  "name": "%s",\n' "$ov_name"
    printf '  "floor_manifest_sha256": "%s",\n' "$(sha "$ov_refs/manifest.json")"
    printf '  "source": {\n    "input": "%s",\n    "url": "%s",\n    "sha256": "%s",\n    "bytes": %s,\n    "packages": [%s]\n  },\n' \
      "$ov_input" "$ov_url" "$ov_sha" "$ov_bytes" "$(cat "$ov_tmp/packages.json")"
    printf '  "images": [\n'
    # images.tsv: ID, install name, UUID, x86_64 SHA-256, the floor image replaced or -, origin
    awk 'NR == FNR { file[$1] = $2; next }
      function kv(k, v) { return sprintf("%c%s%c: %c%s%c", 34, k, 34, 34, v, 34) }
      { split($0, c, "\t")
        printf "%s    {%s, %s, %s, %s, %s, %s%s}", (n++ ? ",\n" : ""), kv("id", c[1]), kv("install_name", c[2]), kv("uuid", c[3]), kv("x86_64_sha256", c[4]),
          (c[5] == "-" ? sprintf("%creplaces%c: null", 34, 34) : kv("replaces", c[5])), kv("origin", c[6]),
          (c[6] == "floor-added" ? ", " kv("file_sha256", file[c[2]]) : "") }
      END { printf "\n" }' "$ov_tmp/added" "$ov_tmp/facts/images.tsv"
    printf '  ],\n  "weak_absent": [%s],\n  "root_exceptions": [%s],\n  "omitted": [%s],\n' \
      "$(cat "$ov_tmp/absent.json")" "$(cat "$ov_tmp/roots.json")" "$(cat "$ov_tmp/omitted.json")"
    printf '  "header_parse": {\n    "sdk_archive": "%s",\n    "sdk_archive_sha256": "%s",\n    "header_tree_sha256": "%s",\n' "$sf_tarball" "$sf_sha" "$ov_tree"
    printf '    "parsed_target": "%s",\n    "producer_sha256": "%s",\n    "wrapper_sha256": "%s",\n    "clang_package": "%s",\n    "headers": [%s],\n' \
      "$ov_target" "$(sha "$ROOT/tools/objc-sdk-inventory.c")" "$(sha "$HERE/objc-sdk-inventory.sh")" "$ov_package" "$(cat "$ov_tmp/headers.json")"
    if [ -n "$ov_prelude" ]; then printf '    "prelude": {"name": "%s", "sha256": "%s"},\n' "${ov_prelude##*/}" "$(sha "$ov_prelude")"
    else printf '    "prelude": null,\n'; fi
    if [ -n "$ov_macro" ]; then printf '    "unavailable_macro": {"header": "%s", "macro": "%s"}\n' "${ov_macro%% *}" "${ov_macro#* }"
    else printf '    "unavailable_macro": null\n'; fi
    printf '  },\n  "witness": "derived",\n  "files": [\n'
    for f in overlay-signatures.tsv public.tsv runtime.tsv; do
      printf '    {"name": "%s", "sha256": "%s", "rows": %s}' "$f" "$(sha "$ov_work/$f")" "$(rows "$ov_work/$f")"
      [ "$f" = runtime.tsv ] || printf ','
      printf '\n'
    done
    printf '  ]\n}\n'
  } >"$ov_work/manifest.json"
}

overlay_make() {  # $1 a new directory, named as the recipe's name
  [ -n "$prefix" ] && [ -n "$ov_refs" ] && [ -n "$ov_recipe" ] && [ -n "$1" ] || usage
  RECIPE=$ov_recipe
  recipe_check overlay
  ov_name=$(recipe_get name) ov_input=$(recipe_get input) ov_target=$(recipe_get parse-target)
  ov_macro=$(recipe_list unavailable-macro) ov_prelude=$(recipe_list prelude)
  [ "$(basename -- "$1")" = "$ov_name" ] || fail "an overlay's directory has its name: $1 is not $ov_name"
  if [ -n "$ov_prelude" ]; then
    ov_prelude="$(dirname -- "$RECIPE")/$ov_prelude"
    prelude_check "$ov_prelude"
  fi
  [ "$(uname -s)" = Darwin ] || fail 'an overlay is made on macOS, whose tools read a disk image and its packages'
  [ -r "$ov_refs/manifest.json" ] || fail "no readable manifest in $ov_refs"
  [ -n "${DRYDOCK_OBJC:-}" ] && [ -x "$DRYDOCK_OBJC" ] || fail 'overlay needs DRYDOCK_OBJC, the built drydock-objc'
  ov_tmp=$(mktemp -d "${TMPDIR:-/tmp}/objc-overlay.XXXXXX") && ov_tmp=$(CDPATH= cd -P -- "$ov_tmp" && pwd -P) || fail 'cannot create a temporary'
  recipe_list image >"$ov_tmp/images"
  recipe_list floor-added >"$ov_tmp/added"
  recipe_list weak-absent | LC_ALL=C sort >"$ov_tmp/absent"
  recipe_list root-exception | LC_ALL=C sort >"$ov_tmp/roots"
  while read -r ov_i ov_h; do
    [ -f "$ov_i" ] && [ -r "$ov_i" ] || fail "this host has no $ov_i"
    [ "$(sha "$ov_i")" = "$ov_h" ] || fail "$ov_i on this host is not the recipe's: its SHA-256 is $(sha "$ov_i"), not $ov_h"
  done <"$ov_tmp/added"
  ov_work=$(new_dir "$1")
  overlay_payload
  overlay_facts
  overlay_headers
  cp "$ov_tmp/facts/runtime.tsv" "$ov_tmp/public.tsv" "$ov_work/" && cp "$ov_tmp/signatures.tsv" "$ov_work/overlay-signatures.tsv" ||
    fail 'cannot write the overlay'
  overlay_manifest
  chmod 755 "$ov_work" && chmod 644 "$ov_work"/* || fail 'cannot make the overlay readable'
  mv "$ov_work" "$1" || fail "cannot move the overlay into $1"
  ov_work=
}

overlay_args() {  # sets prefix, ov_refs, ov_recipe, and ov_out from --output or ov_dir from an operand
  prefix= ov_refs= ov_recipe= ov_out= ov_dir=
  while [ "$#" -gt 0 ]; do
    case "$1" in
      --clang-prefix) [ "$#" -ge 2 ] && [ -z "$prefix" ] || usage; prefix=$2; shift 2 ;;
      --references) [ "$#" -ge 2 ] && [ -z "$ov_refs" ] || usage; ov_refs=$2; shift 2 ;;
      --recipe) [ "$#" -ge 2 ] && [ -z "$ov_recipe" ] || usage; ov_recipe=$2; shift 2 ;;
      --output) [ "$#" -ge 2 ] && [ -z "$ov_out" ] || usage; ov_out=$2; shift 2 ;;
      -*|'') usage ;;
      *) [ -z "$ov_dir" ] || usage; ov_dir=$1; shift ;;
    esac
  done
  trap overlay_cleanup EXIT
  trap 'exit 4' HUP INT TERM
}

overlay() {
  overlay_args "$@"
  [ -z "$ov_dir" ] || usage
  overlay_make "$ov_out"
  echo "objc-reference-set: made $ov_out" >&2
}

overlay_verify() {
  overlay_args "$@"
  [ -z "$ov_out" ] && [ -n "$ov_dir" ] || usage
  [ -d "$ov_dir" ] || fail "no overlay at $ov_dir"
  ov_again=$(mktemp -d "${TMPDIR:-/tmp}/objc-overlay-verify.XXXXXX") || fail 'cannot create a temporary'
  trap 'overlay_cleanup; rm -rf "$ov_again"' EXIT
  overlay_make "$ov_again/$(basename -- "$ov_dir")"
  diff -r "$ov_dir" "$ov_again/$ov_name" || { echo "objc-reference-set: $ov_dir is not what $RECIPE makes" >&2; exit 1; }
  echo "objc-reference-set: $ov_dir is what $RECIPE makes"
}

[ "$#" -ge 1 ] || usage
cmd=$1; shift
case "$cmd" in
  capture) capture "$@" ;;
  dyld-check) [ "$#" = 0 ] || usage; dyld_check ;;
  capture-tool) [ "$#" = 2 ] && [ "$1" = --output ] || usage; capture_tool "$2" ;;
  build) build "$@" ;;
  verify)
    if [ "${1:-}" = --recipe ]; then [ "$#" -ge 2 ] || usage; RECIPE=$2 verify_recipe=1; shift 2; fi
    recipe_load; verify "$@" ;;
  lookup) lookup "$@" ;;
  coverage) coverage "$@" ;;
  units) units "$@" ;;
  diff) diff_sets "$@" ;;
  overlay) overlay "$@" ;;
  overlay-verify) overlay_verify "$@" ;;
  *) usage ;;
esac
